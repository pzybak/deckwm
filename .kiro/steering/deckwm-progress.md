# deckwm: project state and working agreements

deckwm is a C11 X11 window manager with a built-in GLES2 compositor, styled
after Neuromancer-era cyberpunk. Target: ThinkPad T490 (Intel UHD 620,
1920x1080 at 14", 157 dpi), Arch Linux. Built with meson; xcb, EGL/GLES2.

## Working agreements with the user
- Every stylized element must carry real information or do a job.
- Everything must work; no compatibility problems. Laptop first.
- Present every visual or behavioral decision for approval, with
  screenshots or mockups. Stop at each task checkpoint for approval.
- No unrequested features. Answers to open questions are recorded below.

## Build and test (from PowerShell on the Windows host, via WSL Ubuntu)
- Full check (normal + ASan/UBSan builds, all suites):
  `wsl --cd /mnt/c/Users/pazybakn/Documents/deckwm -e sh -c 'sh tools/check.sh > build/check.log 2>&1; rc=$?; grep -E "FAIL|Ok:|Fail:" build/check.log; exit $rc'`
  Always keep the real exit code; grepping alone once hid failures.
- Never run an edit and a build at the same time.
- Theme screenshots: `wsl ... -e sh tools/make-shots.sh` (docs/screenshots).
  Effect screenshots + frame times: `sh tools/make-shots.sh fx`.
- Integration tests run under Xvfb (tests/integ/run.sh, -dpi 157). Tests that
  check exact pixel colors must turn effects off (`effects no` / `effects off`).
- Test hooks: DECKWM_SYSROOT (fake /sys,/proc), DECKWM_THEME_DIR,
  DECKWM_PULSE_SERVER, DECKWM_TEST_ANIM_HOLD (freeze slides),
  DECKWM_FRAME_TIMING=1 (frame times include GPU work).
- Xvfb has no DRI3: only the shm copy path, llvmpipe. The pixmap path,
  nl80211 SSID, real tray apps and real frame times are untested until the
  T490 (Task 24).

## Status (as of commit 4bd5f31)
Tasks 1-23 done, approved and committed; 45 test suites pass in both builds.
- Task 23 approved: deckwm-setup (src/setup.c, ncursesw; core cfgedit.c
  edits lines in place, distro.c reads os-release for install commands).
  Steps: start (first run only) / checks / keys / look / bar / laptop /
  review. Only changed lines rewritten, config.bak kept, new keys appended
  under "# Added by deckwm-setup", `set` lines after other sets. Live
  preview through the new `preview FILE|off` command (wm_reload_from, no
  exec_always). At a login with no user config (and no -c, no
  DECKWM_NO_SETUP) deckwm runs `deckwm-terminal -e deckwm-setup
  --first-run`; default/quit/terminal closed all write the default config.
  run.sh sets DECKWM_NO_SETUP=1; tests/integ/setup.sh drives it in xterm.
  Shots: `make-shots.sh setup`.
- Task 22 approved: startup profile (core profile.c parse/write; WM
  startup.c), `:snapshot`, boot panel + `:diag` (core bootui.c; WM boot.c),
  log ring in log.c (log_count/log_recent).
  - Profile syntax: `app NAME [class C] exec CMD`, `node X,Y [name N]
    h[ a 60% v[ b c ] ]` (h v t s), `float X,Y APP X,Y WxH`,
    `scratch APP X,Y WxH`, `focus X,Y`, `profile timeout 30`. Restores all
    windows (tiled, floating, scratchpad); ICE panels left out.
  - :snapshot writes ~/.config/deckwm/profile (+ profile.bak), read after
    the config; its lines replace the config's profile lines. Commands from
    .desktop (StartupWMClass or binary) else /proc cmdline. Readout "SNAP".
  - Slots: placeholder cons with con->match; filled by launched pid, then
    class; dialogs never; removed after timeout (warning logged). Restart
    never re-runs the profile and drops waiting slots.
  - Boot panel: first login since boot (boot_id vs
    ~/.local/state/deckwm/last-boot; unreadable id = not first), hides 3 s
    after the last line; any FAIL shows it on every login and it stays
    (takes keyboard/pointer) until a non-modifier key or click. WARN
    doesn't force it. `boot no` turns it off. No default key for `diag`.
  - Tests: run.sh sets XDG_CONFIG_HOME/XDG_STATE_HOME under $TMPDIR and
    pre-stamps the boot id; a test whose config has errors must dismiss
    the panel (see keys.sh). Shots: `make-shots.sh boot`.
  - From PowerShell, long `wsl ... -e sh -c '...'` commands with nested
    quotes hang; put the commands in a script (build/*.sh) and run it with
    control_pwsh_process, then read its log.
- Task 21 approved: lock screen.
- Task 21 details: xsecurelock locks; deckwm helpers
  auth_deckwm / saver_deckwm (libexecdir/deckwm, or DECKWM_LIBEXEC_DIR)
  draw it on the CPU (core lockui.c + raster.c, WM lock.c, lockhelper.c).
  Super+Escape; `lock idle 10` (0 = never), `lock dpms 60`. Header shows
  username (no "ICE" label). 8 cells light a random 2-6 pattern per key and
  never reveal the count. Failed tries persist in
  $XDG_RUNTIME_DIR/deckwm/lock-state. logind via sd-bus (delay inhibitor as
  XSS_SLEEP_LOCK_FD, Session.Lock, SetLockedHint); ScreenSaver
  Inhibit/UnInhibit. No idle lock under focused fullscreen or an inhibitor.
  Idle lock needs xcb-screensaver (optional at build; missing in WSL, so
  untested). Test tools: tools/fake-logind.c, notify-test --inhibit,
  DECKWM_LOCK_DEBUG, XSECURELOCK_AUTHPROTO. run.sh unsets WAYLAND_DISPLAY.
  Use `pgrep -x` in tests (`-f` matches the sh -c line).
- Task 20 approved: notifications (sd-bus, core notify.c + notifyd.c),
  top-right, 3 cards, `notify position` / `notify timeout`, no images,
  Super+n / Super+Shift+n / Super+Ctrl+n, DND, `:notifications` history.
- Task 18: grid map overview (Super+g, gridmap.c + core map.c) and a
  tileable `map window` (Super+Shift+g), drawings not thumbnails.
- Task 19: laptop keys (laptop.c + core osd.c): volume via libpulse up to
  150%, brightnessctl, rfkill, xrandr display picker; `osd position`,
  `osd timeout` config. Readout shows on output (speaker/headphone) switch.
- Task 17 (deck console, src/deck.c + core console.c/desktop.c) approved:
  Super+d, `console width 50%` / `console rows 8`, windows mixed with apps,
  `deckwm-msg console dmenu`. No console without the compositor (accepted).
  Integration tests that scan $PATH must drop WSL's /mnt/ entries (slow).
- Tasks 17-24 follow the console's pattern: mockup and questions first,
  then build, then screenshots for review.
- Task 16 approved as shown: theme effect strengths (1x), 150 ms slides,
  `Super+x` effects toggle, `effects_battery 20`.
- Bar decisions: no fallback bar when the compositor is off; date shown by
  default (side bar stacks weekday over day); separators OK; Wi-Fi signal
  is a 4-bar meter.

## Remaining tasks (each a checkpoint with screenshots)
17. Deck console: rofi-style drop-down (drun launching, APP/WIN rows,
    `:` command and `!` shell modes), works almost exactly like dmenu/rofi.
18. Grid map (big overview of the node grid).
19. Laptop keys: on-screen readout; brightnessctl, wpctl and logind do the work.
20. Notification daemon (sd-bus).
21. Lock screen: xsecurelock locks, deckwm draws the themed password
    screen (deckwm-auth, deckwm-saver).
22. Startup profile in config + `:snapshot` + boot sequence at every
    login + `:diag`. Placeholder cons exist (`con->restore_win`, `con->match`).
23. `deckwm-setup` ncurses wizard.
24. PKGBUILD, man pages, compat pass and frame-time check (<4 ms at
    1080p with effects) on the T490.

## Code map
- X-free core (libdeckwm-core, unit tested): bar, buf, config, console,
  deco, desktop, fx, grid, ipc_proto, json, lockui, log, loop, map, notify,
  bootui, cfgedit, distro, osd, procstat, profile, raster, status, text,
  theme, tree, words. Tools: deckwm-msg (msg.c), deckwm-setup (setup.c).
- WM: atoms, boot, client, commands, comp, deck, floating (scratchpad, ICE),
  gridmap, ipc, keys, laptop, lock, main, notifyd, output, query, restart,
  spawn, startup, tray, volume, wifi, wm. Lock helpers: lockhelper, auth_deckwm,
  saver_deckwm.
- Data: data/config (embedded default config), data/themes/*.theme,
  data/fonts (VT323, Share Tech Mono + OFL texts).
