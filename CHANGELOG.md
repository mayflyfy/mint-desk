# Changelog

## 0.10.1 — 2026-12-12

- Fix Open on the native menu for batch files, including hidden desktop scripts. Use the actual parent folder so file-specific commands such as Edit and Run as administrator appear when registered.
- Use a temporary Shell results folder for selections spanning different directories. Each menu command targets the selected files.
- Verify that Open executes isolated BAT and CMD fixtures and preserves their visibility attributes.

## 0.10.0 — 2026-12-03

- Identify physical displays independently of changing DISPLAYn names and preserve separate single/multiple-monitor placements.
- Keep temporary disconnected-display and lock-screen window positions out of saved layouts; restore after reconnect, unlock and resume.
- Migrate v1/v2 layouts to bounded v3 display profiles without changing card contents.
- Add left-button rectangle selection, Ctrl/Shift selection, Ctrl+A, ordered group dragging/copying and batch reference removal.
- Show native Shell file context menus, including installed extensions and native file rename, with a separate remove-reference command.
- Keep multi-selection intact across icon refreshes, DPI changes and stale-entry cleanup; allow focused native test suites.

## 0.9.1 — 2026-11-08

- Restore the icon that follows card-to-card drags by accepting the Shell helper's private stream context as well as its image bits.
- Preserve bitmap ownership and transparent masks, and provide a drag icon while the item's icon is still loading.
- Remove stale card references after local files, shortcuts, or shortcut targets disappear, using filesystem notifications and background inspection.
- Save cleaned layouts, retain unavailable remote/removable references, and defer cleanup while a drag or menu is active.

## 0.9.0 — 2026-11-01

- Add a per-user EXE installer with directory selection, optional desktop shortcut and autostart, and a disabled-by-default reserved automatic-update preference.
- Preserve installer opt-outs on normal launches and existing portable layouts/recovery records without relocating user data.
- Request normal shutdown, wait for the application and helpers, and require desktop restoration before upgrading or uninstalling; never force-terminate them.
- Keep AppData on uninstall and remove only owned integrations. Require existing installed versions to upgrade in place to avoid stale uninstallers.
- Keep the standalone portable executable, and add isolated installer lifecycle and blocked-restoration tests.

## 0.8.2 — 2026-10-31

- Repair card and blur-window order after structural window changes, including events that leave foreground focus unchanged.
- Use the actual bottom as the safe fallback during Explorer host transitions; include same-process foreground changes and coalesce repairs without a periodic timer.
- Keep repair operations idempotent so blur synchronization cannot cause a continuous reorder loop.
- Refresh existing enabled autostart and desktop-menu paths after moving the executable; preserve manually disabled integrations.
- Document in-place updates and the desktop shortcut's dependency on the original executable.

## 0.8.1 — 2026-10-25

- Clear item selection when clicking another card or leaving the application.
- Anchor move/resize gestures to cumulative pointer displacement so snapped cards can move away normally.
- Show temporary, click-through alignment guides; retain exact keyboard positioning and the Alt override.
- Preserve custom near-edge positions at startup and on display reflow.
- Reuse per-user layout and recovery data across upgrades, with regression coverage for saved cards and file order.
- Create a native desktop shortcut on normal launch; refresh its target after an executable move without duplicates or overwriting unrelated shortcuts.
- Wait for recovery-journal completion before cleaning up watcher test fixtures.

## 0.8.0 — 2026-10-24

Initial public release.

- Native Windows x64 desktop cards in a single portable executable.
- Compact list and grid layouts, drag sorting, and card-to-card transfers.
- Resizing, locking, collapsing, and snapping to screen and card edges.
- Translucent background with optional native blur; opaque icons and text.
- Per-monitor layout persistence and DPI-aware positioning.
- In-place visibility management with two recovery journals and an independent recovery watcher.
- Restricted helper for protected desktop entries; normal-integrity UI drag and drop.
- First-run autostart and desktop context-menu setup, with persistent manual opt-outs.
- MIT license, Copyright (c) 2026 MCC.
