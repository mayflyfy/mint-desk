#include "../src/shell_items.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
int failures = 0;

void Check(bool condition, const char* label) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        ++failures;
    }
}

void CheckIcon(desk::ShellVisual visual, int expectedPixels, const char* label) {
    Check(visual.icon != nullptr, label);
    if (!visual.icon) return;
    ICONINFO info{};
    Check(GetIconInfo(visual.icon, &info) != FALSE, "icon can be inspected");
    if (info.hbmColor) {
        BITMAP bitmap{};
        Check(GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap) != 0 &&
            bitmap.bmWidth == expectedPixels && bitmap.bmHeight == expectedPixels,
            "icon uses requested physical size");
        DeleteObject(info.hbmColor);
    }
    if (info.hbmMask) DeleteObject(info.hbmMask);
    Check(DestroyIcon(visual.icon) != FALSE, "caller owns the returned icon");
}

void CheckDrop() {
    const std::vector<std::wstring> expected = {
        L"D:\\\u9879\u76ee\\\u5de5\u5177 \U0001F4BB.lnk",
        L"\\\\mintdesk-never-connect.invalid\\share\\\u6587\u4ef6.txt"
    };
    std::vector<wchar_t> names;
    for (const auto& path : expected) {
        names.insert(names.end(), path.begin(), path.end());
        names.push_back(L'\0');
    }
    const wchar_t rejected[] = L"relative.txt\0https://example.invalid\0";
    names.insert(names.end(), rejected, rejected + sizeof(rejected) / sizeof(wchar_t));
    // The final string literal terminator supplies the second terminating NUL.
    const SIZE_T bytes = sizeof(DROPFILES) + names.size() * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GHND, bytes);
    Check(memory != nullptr, "allocate synthetic Unicode file drop");
    if (!memory) return;
    char* raw = static_cast<char*>(GlobalLock(memory));
    Check(raw != nullptr, "lock synthetic Unicode file drop");
    if (!raw) { GlobalFree(memory); return; }
    auto* header = reinterpret_cast<DROPFILES*>(raw);
    header->pFiles = sizeof(DROPFILES);
    header->fWide = TRUE;
    std::memcpy(raw + sizeof(DROPFILES), names.data(), names.size() * sizeof(wchar_t));
    GlobalUnlock(memory);
    HDROP drop = reinterpret_cast<HDROP>(memory);
    Check(desk::PathsFromDrop(drop) == expected,
        "Unicode file drop preserves order and filters unsupported references");
    DragFinish(drop);
    Check(desk::PathsFromDrop(nullptr).empty(), "empty file drop");
}

bool SaveLink(const std::wstring& path,const std::wstring& target) {
    IShellLinkW* link=nullptr;IPersistFile* file=nullptr;
    bool okay=SUCCEEDED(CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,
        IID_IShellLinkW,reinterpret_cast<void**>(&link)));
    if(okay)okay=SUCCEEDED(link->SetPath(target.c_str()))&&
        SUCCEEDED(link->QueryInterface(IID_IPersistFile,reinterpret_cast<void**>(&file)))&&
        SUCCEEDED(file->Save(path.c_str(),TRUE));
    if(file)file->Release();
    if(link)link->Release();
    return okay;
}

// Invoke a real Shell command on an isolated script. A nonempty menu and a
// successful HRESULT alone did not catch the desktop-folder binding bug.
void CheckBatchMenu(HWND owner, const std::wstring& directory, const wchar_t* name, DWORD attributes) {
    const auto script = directory + L"\\" + name;
    const auto marker = script + L".opened";
    HANDLE file = CreateFileW(script.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, attributes, nullptr);
    Check(file != INVALID_HANDLE_VALUE, "create a private batch menu fixture");
    if (file == INVALID_HANDLE_VALUE) return;
    constexpr char body[] = "@echo opened>\"%~f0.opened\"\r\n";
    DWORD written = 0;
    const bool ready = WriteFile(file, body, sizeof(body) - 1, &written, nullptr) && written == sizeof(body) - 1;
    CloseHandle(file);
    Check(ready, "write the marker-only batch script");
    const DWORD original = GetFileAttributesW(script.c_str());
    IContextMenu* native = ready ? desk::testing::CreateFileContextMenu(owner, {script}) : nullptr;
    HMENU menu = CreatePopupMenu();
    constexpr UINT first = 0x1000, last = 0x6fff;
    UINT open = 0;
    if (native && menu && SUCCEEDED(native->QueryContextMenu(menu, 0, first, last, CMF_CANRENAME))) {
        for (int i = 0; i < GetMenuItemCount(menu); ++i) {
            const UINT id = GetMenuItemID(menu, i);
            if (id < first || id > last) continue;
            wchar_t verb[128]{};
            if (SUCCEEDED(native->GetCommandString(id - first, GCS_VERBW, nullptr,
                    reinterpret_cast<LPSTR>(verb), ARRAYSIZE(verb))) && !_wcsicmp(verb, L"open")) {
                open = id;
                break;
            }
        }
    }
    if (menu) DestroyMenu(menu);
    Check(open != 0, "batch file has a native Open command");
    if (open) {
        CMINVOKECOMMANDINFOEX invoke{};
        invoke.cbSize = sizeof(invoke);
        invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        invoke.hwnd = owner;
        invoke.lpVerb = MAKEINTRESOURCEA(open - first);
        invoke.lpVerbW = MAKEINTRESOURCEW(open - first);
        invoke.nShow = SW_HIDE;
        Check(SUCCEEDED(native->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&invoke))),
              "invoke batch file using its native menu offset");
        const auto deadline = GetTickCount64() + 5000;
        HANDLE output = INVALID_HANDLE_VALUE;
        do {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            output = CreateFileW(marker.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (output != INVALID_HANDLE_VALUE) break;
            Sleep(15);
        } while (GetTickCount64() < deadline);
        char data[16]{};
        DWORD length = 0;
        Check(output != INVALID_HANDLE_VALUE && ReadFile(output, data, sizeof(data), &length, nullptr) &&
            length == 8 && !std::memcmp(data, "opened\r\n", 8), "Open launched the selected script");
        if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
    }
    if (native) native->Release();
    Check(GetFileAttributesW(script.c_str()) == original, "menu launch preserves hidden and system attributes");
    DeleteFileW(marker.c_str());
    DeleteFileW(script.c_str());
}

void CheckAvailability() {
    wchar_t temp[MAX_PATH]{};GetTempPathW(MAX_PATH,temp);
    const auto directory=std::wstring(temp)+L"MintDesk-shell-"+std::to_wstring(GetCurrentProcessId());
    if (!CreateDirectoryW(directory.c_str(),nullptr)) { Check(false,"create availability fixtures"); return; }
    const auto target=directory+L"\\fictional-app.exe",shortcut=directory+L"\\application.lnk";
    HANDLE file=CreateFileW(target.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    Check(file!=INVALID_HANDLE_VALUE,"create fictional uninstall target");
    if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);
    Check(SaveLink(shortcut,target),"create real local shortcut without launching it");
    auto status=desk::InspectShellItem(shortcut);
    Check(!status.missing&&!status.watchDirectories.empty(),"existing shortcut watches local changes");
    HWND owner=CreateWindowExW(0,L"STATIC",L"isolated native file menu",WS_POPUP,0,0,200,100,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CheckBatchMenu(owner, directory, L"\u6d4b\u8bd5 hidden.bat", FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    CheckBatchMenu(owner, directory, L"ordinary script.cmd", FILE_ATTRIBUTE_NORMAL);
    IContextMenu* native=desk::testing::CreateFileContextMenu(owner,{shortcut,target});
    Check(native!=nullptr,"real Shell context menu binds multiple local file references");
    if(native) {
        HMENU menu=CreatePopupMenu();
        Check(SUCCEEDED(native->QueryContextMenu(menu,0,0x1000,0x6fff,CMF_NORMAL))&&GetMenuItemCount(menu)>0,
            "native context menu supplies actual file actions");
        DestroyMenu(menu);native->Release();
    }
    const auto nested=directory+L"\\nested";CreateDirectoryW(nested.c_str(),nullptr);
    const auto other=nested+L"\\other.txt";
    HANDLE nestedFile=CreateFileW(other.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(nestedFile!=INVALID_HANDLE_VALUE)CloseHandle(nestedFile);
    native=desk::testing::CreateFileContextMenu(owner,{shortcut,other});
    Check(native!=nullptr,"native context menu supports card selections from different directories");
    if(native) {
        HMENU menu=CreatePopupMenu();
        Check(SUCCEEDED(native->QueryContextMenu(menu,0,0x1000,0x6fff,CMF_NORMAL))&&GetMenuItemCount(menu)>0,
            "mixed-folder selection populates real shared native menu commands");
        DestroyMenu(menu);native->Release();
    }
    DeleteFileW(other.c_str());RemoveDirectoryW(nested.c_str());
    Check(!desk::testing::CreateFileContextMenu(owner,{L"relative.txt"}),"invalid paths cannot create a native file context menu");
    Check(desk::RenameFileItem(owner,target,L"renamed-app.exe"),"native file operation renames an isolated fixture");
    Check(GetFileAttributesW(target.c_str())==INVALID_FILE_ATTRIBUTES&&
        desk::RenameFileItem(owner,directory+L"\\renamed-app.exe",L"fictional-app.exe"),"native rename changes the actual path and can be reversed");
    DestroyWindow(owner);
    Check(!desk::InspectShellItem(directory).missing,"existing folder retained");
    Check(DeleteFileW(target.c_str())!=FALSE,"simulate software uninstallation");
    Check(desk::InspectShellItem(shortcut).missing,"shortcut to uninstalled local software is stale");
    Check(GetFileAttributesW(shortcut.c_str())!=INVALID_FILE_ATTRIBUTES,"inspection preserves the original shortcut");
    Check(desk::InspectShellItem(target).missing,"deleted local reference is stale");
    Check(SaveLink(shortcut,L"\\\\mintdesk-never-connect.invalid\\share\\app.exe"),"create offline shortcut fixture");
    Check(!desk::InspectShellItem(shortcut).missing,"offline shortcut target retained without network access");
    DeleteFileW(shortcut.c_str());
    Check(desk::InspectShellItem(shortcut).missing,"deleted shortcut itself is stale");
    Check(!desk::InspectShellItem(L"\\\\mintdesk-never-connect.invalid\\share\\app.exe").missing,
        "remote reference is never mistaken for an uninstalled app");
    Check(!desk::InspectShellItem(L"relative.txt").missing,"invalid path is not evidence of deletion");
    RemoveDirectoryW(directory.c_str());
}
} // namespace

int main() {
    const HRESULT com=OleInitialize(nullptr);
    using desk::IsSupportedPath;
    Check(IsSupportedPath(L"C:\\Windows\\explorer.exe"), "absolute drive path");
    Check(IsSupportedPath(L"D:/folder/file.lnk"), "forward slash drive path");
    Check(IsSupportedPath(L"D:\\\u6587\u4ef6\\\u5de5\u5177 \U0001F4BB.lnk"), "Unicode path");
    Check(IsSupportedPath(L"\\\\mintdesk-never-connect.invalid\\share\\file.txt"), "UNC path is lexical");
    Check(IsSupportedPath(L"//mintdesk-never-connect.invalid/share/file.txt"), "forward slash UNC path");
    Check(!IsSupportedPath(L"relative.txt"), "reject relative path");
    Check(!IsSupportedPath(L"C:relative.txt"), "reject drive-relative path");
    Check(!IsSupportedPath(L"https://example.invalid"), "reject URL command");
    Check(!IsSupportedPath(L"C:\\file.txt:stream"), "reject alternate data stream");
    Check(!IsSupportedPath(L"\\\\.\\C:"), "reject device namespace");
    Check(!IsSupportedPath(std::wstring(L"C:\\bad\0hidden", 13)), "reject embedded NUL");
    Check(!IsSupportedPath(L"C:\\bad\nname"), "reject control character");
    Check(!IsSupportedPath(L"C:\\bad*name"), "reject wildcard");
    Check(!IsSupportedPath(L"\\\\server"), "reject missing UNC share");
    Check(!IsSupportedPath(L"\\\\server\\"), "reject empty UNC share");
    CheckDrop();
    CheckAvailability();

    // None of these checks launches an item, opens UI, creates a file, or asks
    // the network server to resolve a file. UNC visuals only use generic icons.
    const auto remote = desk::LoadShellVisual(
        L"\\\\mintdesk-never-connect.invalid\\share\\\u5de5\u5177.LNK", 48);
    Check(remote.label == L"\u5de5\u5177", "UNC shortcut keeps lexical display label");
    CheckIcon(remote, 48, "generic UNC icon");
    const auto forwardRemote = desk::LoadShellVisual(
        L"//mintdesk-never-connect.invalid/share/Example.URL", 20);
    Check(forwardRemote.label == L"Example", "forward slash UNC label");
    CheckIcon(forwardRemote, 20, "generic forward slash UNC icon");
    const auto remoteFolder = desk::LoadShellVisual(
        L"\\\\mintdesk-never-connect.invalid\\share\\folder\\", 16);
    Check(remoteFolder.label == L"folder", "trailing slash UNC folder label");
    CheckIcon(remoteFolder, 16, "generic UNC folder icon");

    wchar_t windows[MAX_PATH]{};
    Check(GetWindowsDirectoryW(windows, MAX_PATH) != 0, "locate Windows directory");
    const auto local = desk::LoadShellVisual(std::wstring(windows) + L"\\explorer.exe", 48);
    Check(!local.label.empty(), "real local item gets display label");
    CheckIcon(local, 48, "real local item icon");
    const auto missing = desk::LoadShellVisual(std::wstring(windows) +
        L"\\MintDesk-nonexistent-shell-test-" + std::to_wstring(GetCurrentProcessId()) + L".txt", 20);
    Check(!missing.label.empty(), "missing local item keeps display label");
    CheckIcon(missing, 20, "missing local item gets generic icon");
    const auto invalid = desk::LoadShellVisual(L"https://example.invalid", 48);
    Check(!invalid.icon, "invalid reference never invokes shell icon lookup");

    if (!failures) std::puts("Shell item tests passed.");
    if(SUCCEEDED(com))OleUninitialize();
    return failures ? 1 : 0;
}
