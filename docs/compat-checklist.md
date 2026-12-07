# Compatibility checklist

Each line is a behavior real applications rely on. "Auto" means an
integration test in `tests/integ/` checks it on every build; "Manual" means
`tools/smoke.sh` walks you through it with real apps.

## ICCCM

| Behavior | Check |
|---|---|
| Windows mapped before deckwm starts are adopted (also Iconic ones) | Auto: manage.sh |
| `WM_STATE` Normal for shown, Iconic for hidden (tabs, other nodes), Withdrawn on unmanage | Auto: tiling.sh |
| Tiled windows get a synthetic `ConfigureNotify` when they ask to resize (4.1.5) | Auto: manage.sh |
| Frame moves send a synthetic `ConfigureNotify` with root coordinates (4.2.3) | Code: client_place |
| Client withdrawal via unmap and via synthetic `UnmapNotify` (4.1.4) | Auto: manage.sh |
| `WM_DELETE_WINDOW` for polite close, `KillClient` as fallback | Auto: keys.sh, compat.sh |
| Input models: `WM_HINTS.input` and `WM_TAKE_FOCUS` (4.1.7) | Code: wm_focus |
| `WM_NORMAL_HINTS` min/max sizes; fixed-size windows float | Auto: compat.sh |
| `WM_TRANSIENT_FOR` dialogs float centered over the parent; focus returns on close | Auto: compat.sh |
| Urgency hint shows; focusing clears it | Auto: compat.sh |
| Save-set: windows survive a deckwm crash | Auto: compat.sh |

## EWMH

| Behavior | Check |
|---|---|
| `_NET_SUPPORTING_WM_CHECK`, `_NET_SUPPORTED`, `_NET_WM_NAME` = deckwm | Auto: manage.sh |
| `_NET_CLIENT_LIST`, `_NET_CLIENT_LIST_STACKING` | Auto: manage.sh |
| `_NET_ACTIVE_WINDOW` property and requests (pagers focus; apps mark urgent if off-screen) | Auto: compat.sh |
| `_NET_CLOSE_WINDOW` | Auto: compat.sh |
| `_NET_WM_STATE` fullscreen (initial and requested), demands-attention, focused, hidden, sticky | Auto: compat.sh, tiling.sh |
| `_NET_FRAME_EXTENTS` and `_NET_REQUEST_FRAME_EXTENTS` | Auto: manage.sh |
| `_NET_WM_WINDOW_TYPE`: dialog, utility, toolbar, splash, menu, notification float; dock and desktop unframed | Auto: compat.sh |
| Docks reserve space with `_NET_WM_STRUT(_PARTIAL)`; `_NET_WORKAREA` follows | Auto: compat.sh |
| `_NET_WM_PID`, with the X Resource extension as the primary source | Auto: compat.sh |
| `_MOTIF_WM_HINTS` "no decorations" on floating windows | Code: client.c |
| Desktops (`_NET_NUMBER_OF_DESKTOPS` etc.) for nodes | Task 7 |
| `_NET_WM_BYPASS_COMPOSITOR`, `_NET_WM_CM_S0` | Task 11 |
| System tray (`_NET_SYSTEM_TRAY_S0`, XEMBED) | Task 15 |

## Real applications (Manual: tools/smoke.sh)

| App | What to look for |
|---|---|
| Firefox | Opens tiled; File > Open dialog floats over it; video fullscreen (F) covers the screen and Esc restores |
| GTK file chooser (`zenity --file-selection`) | Floats centered, keyboard focus in the dialog |
| Electron app (e.g. VS Code) | Tiles; menus and tooltips appear in place; closing with `$mod+Shift+q` asks to save |
| Java Swing (`jconsole` or any Swing app) | Window content isn't grey; focus works on click. deckwm reparents, so Java's usual grey-window workaround shouldn't be needed; a failure here is a deckwm bug to fix in Task 24 |
| mpv | `mpv --fs file` is fullscreen at once; `f` toggles |
| xterm / kitty | Resizing a tile updates rows and columns (`stty size`) |
