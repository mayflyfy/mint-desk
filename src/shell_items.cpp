#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include "shell_items.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <commoncontrols.h>
#include <commctrl.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace desk {
namespace {

// Older MinGW uuid import libraries omit IID_IImageList.
constexpr GUID kImageListInterfaceId = {
    0x46eb5926, 0x582e, 0x4017, {0x9f, 0xdf, 0xe8, 0x99, 0x8d, 0xaa, 0x09, 0x50}
};

class ComApartment {
public:
    ComApartment()
        : result_(CoInitializeEx(nullptr,
              COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~ComApartment() {
        if (SUCCEEDED(result_)) CoUninitialize();
    }
    bool usable() const {
        // An existing apartment belongs to the caller; do not uninitialize it.
        return SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE;
    }
private:
    HRESULT result_;
};

template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ~ComPtr() { if (ptr_) ptr_->Release(); }
    T** put() { return &ptr_; }
    T* get() const { return ptr_; }
    T* operator->() const { return ptr_; }
private:
    T* ptr_ = nullptr;
};

class OwnedIcon {
public:
    explicit OwnedIcon(HICON value = nullptr) : value_(value) {}
    ~OwnedIcon() { if (value_) DestroyIcon(value_); }
    OwnedIcon(const OwnedIcon&) = delete;
    OwnedIcon& operator=(const OwnedIcon&) = delete;
    HICON get() const { return value_; }
    HICON release() { HICON value = value_; value_ = nullptr; return value; }
    void reset(HICON value) {
        if (value_) DestroyIcon(value_);
        value_ = value;
    }
private:
    HICON value_;
};

bool IsSeparator(wchar_t c) {
    return c == L'\\' || c == L'/';
}

bool HasSuffix(const std::wstring& value, const wchar_t* suffix) {
    const std::size_t length = wcslen(suffix);
    if (value.size() < length) return false;
    return _wcsicmp(value.c_str() + value.size() - length, suffix) == 0;
}

std::wstring DisplayLabel(const std::wstring& path) {
    std::size_t end = path.size();
    while (end > 3 && IsSeparator(path[end - 1])) --end;
    const std::size_t slash = path.find_last_of(L"\\/", end - 1);
    std::wstring label = path.substr(slash == std::wstring::npos ? 0 : slash + 1,
                                     end - (slash == std::wstring::npos ? 0 : slash + 1));
    if (label.empty()) label = path.substr(0, end);
    if (HasSuffix(label, L".lnk") || HasSuffix(label, L".url")) {
        label.resize(label.size() - 4);
    }
    return label;
}

HICON OwnedSizedIcon(HICON original, int pixels) {
    if (!original) return nullptr;
    return static_cast<HICON>(CopyImage(original, IMAGE_ICON, pixels, pixels, 0));
}

bool Execute(HWND owner, const std::wstring& path, const wchar_t* verb,
             ULONG extraFlags = 0) {
    if (!IsSupportedPath(path)) return false;
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    // Calls run on a dedicated worker without a message pump. Complete the
    // shell/DDE handoff before returning instead of leaving STA work queued.
    execute.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC | extraFlags;
    execute.hwnd = owner;
    execute.lpVerb = verb;
    execute.lpFile = path.c_str();
    execute.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&execute) != FALSE;
}

} // namespace

ShellItemStatus InspectShellItem(const std::wstring& path) {
    ShellItemStatus status;
    auto inspect = [&](const std::wstring& candidate) {
        if (!IsSupportedPath(candidate) || candidate.size() < 3 || candidate[1] != L':') return false;
        const std::wstring root = candidate.substr(0, 2) + L"\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) return false;
        const DWORD attributes = GetFileAttributesW(candidate.c_str());
        const DWORD error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
        // Watch a surviving ancestor too, in case an uninstaller removes the
        // whole installation directory rather than just the executable.
        std::wstring parent = candidate;
        while (parent.size() > 3) {
            const auto slash = parent.find_last_of(L"\\/");
            if (slash == std::wstring::npos) break;
            parent.resize((std::max<size_t>)(3, slash));
            if (GetFileAttributesW(parent.c_str()) != INVALID_FILE_ATTRIBUTES) {
                status.watchDirectories.push_back(parent);
                break;
            }
        }
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    };
    status.missing = inspect(path);
    if (status.missing || status.watchDirectories.empty() || !HasSuffix(path, L".lnk")) return status;
    ComApartment apartment;
    if (!apartment.usable()) return status;
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
            IID_IShellLinkW, reinterpret_cast<void**>(link.put())))) return status;
    ComPtr<IPersistFile> file;
    if (FAILED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(file.put()))) ||
        FAILED(file->Load(path.c_str(), STGM_READ))) return status;
    wchar_t target[32768]{};
    if (FAILED(link->GetPath(target, ARRAYSIZE(target), nullptr, SLGP_RAWPATH)) || !target[0]) return status;
    wchar_t expanded[32768]{};
    const DWORD length = ExpandEnvironmentStringsW(target, expanded, ARRAYSIZE(expanded));
    if (length && length <= ARRAYSIZE(expanded)) status.missing = inspect(expanded);
    return status;
}

ShellChangeWatch::~ShellChangeWatch() { Clear(); }
void ShellChangeWatch::Clear() {
    for (const auto& entry : registrations_) SHChangeNotifyDeregister(entry.id);
    registrations_.clear();
}
void ShellChangeWatch::Update(HWND window, UINT message, std::vector<std::wstring> directories) {
    const auto less = [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; };
    std::sort(directories.begin(), directories.end(), less);
    directories.erase(std::unique(directories.begin(), directories.end(),
        [](const std::wstring& a, const std::wstring& b) { return !_wcsicmp(a.c_str(), b.c_str()); }), directories.end());
    for (auto it = registrations_.begin(); it != registrations_.end();) {
        if (!std::binary_search(directories.begin(), directories.end(), it->directory, less)) {
            SHChangeNotifyDeregister(it->id);
            it = registrations_.erase(it);
        } else ++it;
    }
    for (const auto& directory : directories) {
        if (std::any_of(registrations_.begin(), registrations_.end(), [&](const Registration& entry) {
                return !_wcsicmp(directory.c_str(), entry.directory.c_str()); })) continue;
        PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(directory.c_str());
        if (!pidl) continue;
        SHChangeNotifyEntry entry{pidl, FALSE};
        const ULONG id = SHChangeNotifyRegister(window,
            SHCNRF_InterruptLevel | SHCNRF_ShellLevel | SHCNRF_NewDelivery,
            SHCNE_DELETE | SHCNE_RMDIR | SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER |
                SHCNE_UPDATEDIR | SHCNE_UPDATEITEM | SHCNE_CREATE | SHCNE_MKDIR,
            message, 1, &entry);
        CoTaskMemFree(pidl);
        if (id) {
            try { registrations_.push_back({directory, id}); }
            catch (...) { SHChangeNotifyDeregister(id); throw; }
        }
    }
}

bool IsSupportedPath(const std::wstring& path) {
    // Reject commands, URLs, control characters and malformed shell arguments.
    // Actual file existence is deliberately left to the requested shell action.
    if (path.empty() || path.size() > 32767) return false;
    for (wchar_t c : path) {
        if (c < 32 || c == L'"' || c == L'<' || c == L'>' ||
            c == L'|' || c == L'*' || c == L'?') return false;
    }

    const bool drivePath = path.size() >= 3 &&
        ((path[0] >= L'A' && path[0] <= L'Z') ||
         (path[0] >= L'a' && path[0] <= L'z')) &&
        path[1] == L':' && IsSeparator(path[2]);
    if (drivePath) return path.find(L':', 2) == std::wstring::npos;

    // UNC paths need both a server and a share. Device namespaces are excluded.
    if (path.size() < 5 || !IsSeparator(path[0]) || !IsSeparator(path[1]) ||
        IsSeparator(path[2]) || path[2] == L'.' || path[2] == L'?' ||
        path.find(L':') != std::wstring::npos) return false;
    const std::size_t serverEnd = path.find_first_of(L"\\/", 2);
    return serverEnd != std::wstring::npos && serverEnd + 1 < path.size() &&
        !IsSeparator(path[serverEnd + 1]);
}

ShellVisual LoadShellVisual(const std::wstring& path, int pixelSize) {
    ShellVisual visual;
    visual.label = DisplayLabel(path);
    if (!IsSupportedPath(path)) return visual;

    const int pixels = (std::max)(16, (std::min)(pixelSize, 256));
    const bool networkPath = IsSeparator(path[0]) && IsSeparator(path[1]);
    ComApartment apartment;
    SHFILEINFOW info{};
    const UINT iconSize = pixels <= GetSystemMetrics(SM_CXSMICON)
        ? SHGFI_SMALLICON : SHGFI_LARGEICON;
    // Merely displaying a network reference must never connect to its server.
    // Keep its lexical label and use a locally resolved file-type icon below.
    const DWORD_PTR result = networkPath ? 0 : SHGetFileInfoW(path.c_str(), 0,
        &info, sizeof(info), SHGFI_ICON | SHGFI_DISPLAYNAME | SHGFI_SYSICONINDEX | iconSize);
    OwnedIcon original(info.hIcon), selected;
    if (result && info.szDisplayName[0]) {
        visual.label = info.szDisplayName;
        if (HasSuffix(visual.label, L".lnk") || HasSuffix(visual.label, L".url")) {
            visual.label.resize(visual.label.size() - 4);
        }
    }
    if (result && pixels > GetSystemMetrics(SM_CXICON) && apartment.usable()) {
        ComPtr<IImageList> imageList;
        const int listSize = pixels > 96 ? SHIL_JUMBO : SHIL_EXTRALARGE;
        if (SUCCEEDED(SHGetImageList(listSize, kImageListInterfaceId,
                reinterpret_cast<void**>(imageList.put())))) {
            HICON rawLarger = nullptr;
            const HRESULT extracted = imageList->GetIcon(info.iIcon, ILD_TRANSPARENT, &rawLarger);
            OwnedIcon larger(rawLarger);
            if (SUCCEEDED(extracted) && larger.get()) {
                selected.reset(OwnedSizedIcon(larger.get(), pixels));
                if (!selected.get()) selected.reset(larger.release());
            }
        }
    }
    if (original.get() && !selected.get()) {
        selected.reset(OwnedSizedIcon(original.get(), pixels));
        if (!selected.get()) selected.reset(original.release());
    }
    if (!selected.get()) {
        // A removed or unavailable item still gets a stable, locally resolved icon.
        SHFILEINFOW fallback{};
        const wchar_t* genericPath = path.c_str();
        DWORD attributes = FILE_ATTRIBUTE_NORMAL;
        if (networkPath) {
            // Do not even pass a UNC prefix to the shell, despite the attribute
            // flag already prohibiting access to the named file.
            genericPath += path.find_last_of(L"\\/") + 1;
            if (!*genericPath) {
                genericPath = L"folder";
                attributes = FILE_ATTRIBUTE_DIRECTORY;
            }
        }
        const DWORD_PTR fallbackResult = SHGetFileInfoW(genericPath, attributes,
            &fallback, sizeof(fallback), SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | iconSize);
        OwnedIcon generic(fallback.hIcon);
        if (fallbackResult && generic.get()) {
            selected.reset(OwnedSizedIcon(generic.get(), pixels));
            if (!selected.get()) selected.reset(generic.release());
        }
        if (!selected.get()) {
            selected.reset(OwnedSizedIcon(LoadIconW(nullptr, MAKEINTRESOURCEW(32512)), pixels));
        }
    }
    visual.icon = selected.release();
    return visual;
}

bool OpenItem(HWND owner, const std::wstring& path) {
    return Execute(owner, path, L"open");
}

bool ShowItemProperties(HWND owner, const std::wstring& path) {
    return Execute(owner, path, L"properties", SEE_MASK_INVOKEIDLIST);
}

namespace {
struct MenuMessages {
    IContextMenu2* second=nullptr;
    IContextMenu3* third=nullptr;
    ~MenuMessages(){if(third)third->Release();if(second)second->Release();}
};
LRESULT CALLBACK ShellMenuProc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR context) {
    auto& handler=*reinterpret_cast<MenuMessages*>(context);
    if(message==WM_INITMENUPOPUP || message==WM_MENUCHAR ||
        ((message==WM_DRAWITEM || message==WM_MEASUREITEM) && wp==0)) {
        LRESULT result=0;
        if(handler.third && handler.third->HandleMenuMsg2(message,wp,lp,&result)==S_OK)return result;
        if(handler.second && message!=WM_MENUCHAR && handler.second->HandleMenuMsg(message,wp,lp)==S_OK)return 0;
    }
    return DefSubclassProc(window,message,wp,lp);
}

IContextMenu* FolderMenu(HWND owner, IShellFolder* folder, std::vector<PCUITEMID_CHILD>& children) {
    IContextMenu* menu = nullptr;
    if (FAILED(folder->GetUIObjectOf(owner, static_cast<UINT>(children.size()), children.data(),
            IID_IContextMenu, nullptr, reinterpret_cast<void**>(&menu)))) return nullptr;
    return menu;
}

// For a selection spanning folders, let the Shell give each item an ID in
// one temporary results folder. Never pass absolute PIDLs as child IDs.
IContextMenu* MixedFolderMenu(HWND owner, const std::vector<PIDLIST_ABSOLUTE>& items) {
    ComPtr<IExplorerBrowser> browser;
    if (FAILED(CoCreateInstance(CLSID_ExplorerBrowser, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(browser.put())))) return nullptr;
    RECT empty{};
    browser->SetOptions(static_cast<EXPLORER_BROWSER_OPTIONS>(
        EBO_NAVIGATEONCE | EBO_NOPERSISTVIEWSTATE | EBO_NOTRAVELLOG));
    if (FAILED(browser->Initialize(owner, &empty, nullptr))) return nullptr;
    struct ViewScope {
        IExplorerBrowser* browser;
        std::vector<PITEMID_CHILD> ids;
        ~ViewScope() {
            for (auto id : ids) CoTaskMemFree(id);
            browser->Destroy();
        }
    } scope{browser.get(), {}};
    ComPtr<IFolderView> view;
    ComPtr<IResultsFolder> results;
    ComPtr<IShellFolder> folder;
    if (FAILED(browser->FillFromObject(nullptr, EBF_NODROPTARGET)) ||
        FAILED(browser->GetCurrentView(IID_PPV_ARGS(view.put()))) ||
        FAILED(view->GetFolder(IID_PPV_ARGS(results.put()))) ||
        FAILED(results->QueryInterface(IID_PPV_ARGS(folder.put())))) return nullptr;
    scope.ids.resize(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        if (FAILED(results->AddIDList(items[i], &scope.ids[i])) || !scope.ids[i]) return nullptr;
    }
    std::vector<PCUITEMID_CHILD> children(scope.ids.begin(), scope.ids.end());
    return FolderMenu(owner, folder.get(), children);
}
}
IContextMenu* testing::CreateFileContextMenu(HWND owner,const std::vector<std::wstring>& paths) {
    if(paths.empty() || paths.size()>4096)return nullptr;
    struct IdLists {
        std::vector<PIDLIST_ABSOLUTE> items;
        ~IdLists(){for(auto item:items)CoTaskMemFree(item);}
    } lists;
    for(const auto& path:paths) {
        if(!IsSupportedPath(path))return nullptr;
        PIDLIST_ABSOLUTE item=nullptr;
        if(FAILED(SHParseDisplayName(path.c_str(),nullptr,&item,0,nullptr)) || !item)return nullptr;
        try{lists.items.push_back(item);}catch(...){CoTaskMemFree(item);throw;}
    }
    const auto first = lists.items.front();
    if (lists.items.size() > 1) {
        PIDLIST_ABSOLUTE parent = ILCloneFull(first);
        if (!parent) return nullptr;
        const bool sameFolder = ILRemoveLastID(parent) &&
            std::all_of(lists.items.begin() + 1, lists.items.end(),
                [parent](PCIDLIST_ABSOLUTE item) { return ILIsParent(parent, item, TRUE); });
        CoTaskMemFree(parent);
        if (!sameFolder) return MixedFolderMenu(owner, lists.items);
    }
    // The parent provides the actual file-type verbs. A desktop menu can
    // report that Open succeeded without ever launching the selected file.
    ComPtr<IShellFolder> folder;
    if (FAILED(SHBindToParent(first, IID_PPV_ARGS(folder.put()), nullptr))) return nullptr;
    std::vector<PCUITEMID_CHILD> children;
    for (auto item : lists.items) children.push_back(ILFindLastID(item));
    return FolderMenu(owner, folder.get(), children);
}
ContextMenuResult ShowFileContextMenu(HWND owner,const std::vector<std::wstring>& paths,POINT point,
    bool (*beforeInvoke)(void*),void* context) {
    ComPtr<IContextMenu> shell;
    *shell.put()=testing::CreateFileContextMenu(owner,paths);
    if(!shell.get())return ContextMenuResult::Unavailable;
    constexpr UINT first=0x1000,last=0x6fff,remove=0x7000;
    HMENU menu=CreatePopupMenu();
    if(!menu)return ContextMenuResult::Unavailable;
    const UINT flags=CMF_NORMAL | (paths.size()==1?CMF_CANRENAME:0) |
        ((GetKeyState(VK_SHIFT)&0x8000)?CMF_EXTENDEDVERBS:0);
    if(FAILED(shell->QueryContextMenu(menu,0,first,last,flags))) {DestroyMenu(menu);return ContextMenuResult::Unavailable;}
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,remove,L"从卡片移除引用（保留原文件）");
    MenuMessages messages;
    shell->QueryInterface(IID_IContextMenu3,reinterpret_cast<void**>(&messages.third));
    if(!messages.third)shell->QueryInterface(IID_IContextMenu2,reinterpret_cast<void**>(&messages.second));
    const UINT_PTR subclass=reinterpret_cast<UINT_PTR>(&messages);
    if(!SetWindowSubclass(owner,ShellMenuProc,subclass,reinterpret_cast<DWORD_PTR>(&messages))) {
        DestroyMenu(menu);return ContextMenuResult::Unavailable;
    }
    SetForegroundWindow(owner);
    const UINT command=TrackPopupMenuEx(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,point.x,point.y,owner,nullptr);
    RemoveWindowSubclass(owner,ShellMenuProc,subclass);DestroyMenu(menu);PostMessageW(owner,WM_NULL,0,0);
    if(command==remove)return ContextMenuResult::RemoveReference;
    if(command<first || command>last)return ContextMenuResult::Cancelled;
    wchar_t verb[128]{};
    shell->GetCommandString(command-first,GCS_VERBW,nullptr,reinterpret_cast<LPSTR>(verb),ARRAYSIZE(verb));
    if(!_wcsicmp(verb,L"rename"))return ContextMenuResult::Rename;
    if(beforeInvoke && !beforeInvoke(context))return ContextMenuResult::Cancelled;
    CMINVOKECOMMANDINFOEX invoke{};
    invoke.cbSize=sizeof(invoke);invoke.fMask=CMIC_MASK_UNICODE|CMIC_MASK_PTINVOKE;
    invoke.hwnd=owner;invoke.lpVerb=MAKEINTRESOURCEA(command-first);invoke.lpVerbW=MAKEINTRESOURCEW(command-first);
    invoke.nShow=SW_SHOWNORMAL;invoke.ptInvoke=point;
    if(GetKeyState(VK_CONTROL)&0x8000)invoke.fMask|=CMIC_MASK_CONTROL_DOWN;
    if(GetKeyState(VK_SHIFT)&0x8000)invoke.fMask|=CMIC_MASK_SHIFT_DOWN;
    return SUCCEEDED(shell->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&invoke)))
        ?ContextMenuResult::Invoked:ContextMenuResult::Cancelled;
}

namespace {
struct NamePrompt { std::wstring name; };
INT_PTR CALLBACK NamePromptProc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
    auto* prompt=reinterpret_cast<NamePrompt*>(GetWindowLongPtrW(window,DWLP_USER));
    if(message==WM_INITDIALOG) {
        prompt=reinterpret_cast<NamePrompt*>(lp);SetWindowLongPtrW(window,DWLP_USER,lp);
        SetDlgItemTextW(window,1001,prompt->name.c_str());SendDlgItemMessageW(window,1001,EM_SETLIMITTEXT,255,0);
        const auto dot=prompt->name.find_last_of(L'.');
        SendDlgItemMessageW(window,1001,EM_SETSEL,0,dot==std::wstring::npos?static_cast<LPARAM>(-1):static_cast<LPARAM>(dot));
        return TRUE;
    }
    if(message==WM_COMMAND && LOWORD(wp)==IDOK && prompt) {
        wchar_t value[256]{};GetDlgItemTextW(window,1001,value,ARRAYSIZE(value));
        std::wstring name=value;
        if(name.empty() || name==L"." || name==L".." || name.find_first_of(L"\\/:*?\"<>|")!=std::wstring::npos ||
            name.back()==L'.' || name.back()==L' ') {
            MessageBoxW(window,L"请输入有效的文件名。",L"重命名",MB_OK|MB_ICONINFORMATION);return TRUE;
        }
        prompt->name=std::move(name);EndDialog(window,IDOK);return TRUE;
    }
    if(message==WM_COMMAND && LOWORD(wp)==IDCANCEL){EndDialog(window,IDCANCEL);return TRUE;}
    return FALSE;
}
}
std::wstring PromptFileName(HWND owner,const std::wstring& currentName) {
    std::vector<WORD> data;
    auto word=[&](WORD value){data.push_back(value);};
    auto dword=[&](DWORD value){word(static_cast<WORD>(value));word(static_cast<WORD>(value>>16));};
    auto text=[&](const wchar_t* value){while(*value)word(*value++);word(0);};
    dword(WS_POPUP|WS_CAPTION|WS_SYSMENU|DS_MODALFRAME|DS_SETFONT|DS_CENTER);dword(0);
    word(3);word(0);word(0);word(280);word(70);word(0);word(0);text(L"重命名文件");word(9);text(L"Microsoft YaHei UI");
    auto control=[&](DWORD style,WORD x,WORD y,WORD width,WORD height,WORD id,WORD kind,const wchar_t* label) {
        if(data.size()%2)word(0);
        dword(style|WS_CHILD|WS_VISIBLE|WS_TABSTOP);dword(0);word(x);word(y);word(width);word(height);word(id);
        word(0xffff);word(kind);text(label);word(0);
    };
    control(WS_BORDER|ES_AUTOHSCROLL,8,10,264,16,1001,0x81,L"");
    control(BS_DEFPUSHBUTTON,164,43,50,16,IDOK,0x80,L"确定");
    control(BS_PUSHBUTTON,222,43,50,16,IDCANCEL,0x80,L"取消");
    NamePrompt prompt{currentName};
    return DialogBoxIndirectParamW(GetModuleHandleW(nullptr),reinterpret_cast<DLGTEMPLATE*>(data.data()),owner,
        NamePromptProc,reinterpret_cast<LPARAM>(&prompt))==IDOK?prompt.name:std::wstring{};
}
bool RenameFileItem(HWND owner,const std::wstring& path,const std::wstring& newName) {
    if(!IsSupportedPath(path) || newName.empty() || newName==L"." || newName==L".." ||
        newName.find_first_of(L"\\/:*?\"<>|")!=std::wstring::npos)return false;
    ComPtr<IFileOperation> operation;ComPtr<IShellItem> item;
    if(FAILED(CoCreateInstance(CLSID_FileOperation,nullptr,CLSCTX_INPROC_SERVER,IID_IFileOperation,
        reinterpret_cast<void**>(operation.put()))) ||
        FAILED(SHCreateItemFromParsingName(path.c_str(),nullptr,IID_IShellItem,reinterpret_cast<void**>(item.put()))))return false;
    operation->SetOwnerWindow(owner);operation->SetOperationFlags(FOF_ALLOWUNDO|FOF_NOCONFIRMMKDIR);
    BOOL aborted=TRUE;
    return SUCCEEDED(operation->RenameItem(item.get(),newName.c_str(),nullptr)) &&
        SUCCEEDED(operation->PerformOperations()) && SUCCEEDED(operation->GetAnyOperationsAborted(&aborted)) && !aborted;
}

bool RevealItem(HWND, const std::wstring& path) {
    if (!IsSupportedPath(path)) return false;
    ComApartment apartment;
    if (!apartment.usable()) return false;
    PIDLIST_ABSOLUTE item = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr)) || !item) {
        return false;
    }
    PIDLIST_ABSOLUTE parent = ILCloneFull(item);
    HRESULT result = E_OUTOFMEMORY;
    if (parent) {
        PCUITEMID_CHILD child = ILFindLastID(item);
        if (ILRemoveLastID(parent)) {
            result = SHOpenFolderAndSelectItems(parent, 1, &child, 0);
        } else {
            result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        }
        CoTaskMemFree(parent);
    }
    CoTaskMemFree(item);
    return SUCCEEDED(result);
}

std::vector<std::wstring> PickItems(HWND owner, bool folders) {
    std::vector<std::wstring> paths;
    ComApartment apartment;
    if (!apartment.usable()) return paths;
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                               IID_IFileOpenDialog,
                               reinterpret_cast<void**>(dialog.put())))) return paths;
    FILEOPENDIALOGOPTIONS options = 0;
    if (FAILED(dialog->GetOptions(&options))) return paths;
    options |= FOS_FORCEFILESYSTEM | FOS_ALLOWMULTISELECT | FOS_NOCHANGEDIR |
        FOS_DONTADDTORECENT | FOS_PATHMUSTEXIST;
    options |= folders ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST;
    if (FAILED(dialog->SetOptions(options)) || FAILED(dialog->Show(owner))) return paths;
    ComPtr<IShellItemArray> items;
    if (FAILED(dialog->GetResults(items.put()))) return paths;
    DWORD count = 0;
    if (FAILED(items->GetCount(&count))) return paths;
    for (DWORD index = 0; index < count; ++index) {
        ComPtr<IShellItem> item;
        if (FAILED(items->GetItemAt(index, item.put()))) continue;
        PWSTR rawPath = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) && rawPath) {
            std::wstring path(rawPath);
            CoTaskMemFree(rawPath);
            if (IsSupportedPath(path)) paths.push_back(std::move(path));
        }
    }
    return paths;
}

std::vector<std::wstring> PathsFromDrop(HDROP drop) {
    std::vector<std::wstring> paths;
    if (!drop) return paths;
    const UINT count = DragQueryFileW(drop, (std::numeric_limits<UINT>::max)(), nullptr, 0);
    paths.reserve((std::min)(count, 4096u));
    for (UINT index = 0; index < count; ++index) {
        const UINT length = DragQueryFileW(drop, index, nullptr, 0);
        if (!length || length > 32767) continue;
        std::wstring path(length + 1, L'\0');
        const UINT copied = DragQueryFileW(drop, index, &path[0], length + 1);
        if (copied != length) continue;
        path.resize(length);
        if (IsSupportedPath(path)) paths.push_back(std::move(path));
    }
    // The owner of HDROP is responsible for DragFinish (or ReleaseStgMedium).
    return paths;
}

} // namespace desk
