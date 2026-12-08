# deckwm

A tiling X11 window manager for laptops, with its own compositor, styled
after the console decks of 80s cyberpunk. Every stylized element shows
real information: frames carry each window's process, CPU and memory; the
bar shows battery, Wi-Fi, volume and the clock; readouts show what the
system reports after you press a key.

![phosphor-green](https://raw.githubusercontent.com/pzybak/deckwm/screenshots/phosphor-green.png)

- **A grid of nodes.** Windows live on nodes laid out on a grid that grows
  as you move into empty space. Arrows jack in to the next node; number
  keys jump; the grid map (`Super+g`) shows the whole grid. Inside a node,
  windows tile like i3: splits, tabs, stacks.
- **Built-in compositor** (OpenGL ES 2): frames, bar, effects (scanlines,
  glow, vignette, slides) that switch off on low battery, and the console,
  map, notifications and key readout.
- **Deck console** (`Super+d`): launch apps, jump to windows, run `:`
  commands and `!` shell commands; works as dmenu for scripts.
- **Laptop keys** with readouts: volume up to 150%, mic mute, brightness,
  Wi-Fi radio, a display-layout picker.
- **Notifications**, **lock screen** (xsecurelock with deckwm's own
  screens; locks before sleep), **startup profile** (`:snapshot` saves
  your layout and apps for the next login), a **boot panel** that shows
  what came up and what failed, and `:diag`.
- **deckwm-setup**: a terminal wizard with a live preview; it runs at the
  first login without a config.
- Three themes: phosphor-green, phosphor-amber, sprawl-noir.

## Install

Arch Linux:

```sh
git clone https://github.com/pzybak/deckwm.git
cd deckwm/packaging/arch
makepkg -si
```

Other distributions: install meson, libxcb (with xcb-composite, damage,
xfixes, shm, shape, randr, res, xkb, screensaver and dpms), xcb-util-wm,
libxkbcommon-x11, EGL and GLES 2 (Mesa), libpulse, libsystemd, freetype,
harfbuzz, fontconfig, ncursesw and xsecurelock, then:

```sh
meson setup build --prefix=/usr -Dintegration_tests=false
meson compile -C build
sudo meson install -C build
```

Optional: xrandr (display key), brightnessctl (brightness keys, only
without logind; with it deckwm asks logind), a
terminal (kitty, alacritty, wezterm, foot, st, urxvt or xterm).

## Start

Pick **deckwm** in your display manager, or put this at the end of
`~/.xinitrc` and run `startx`:

```sh
exec deckwm
```

At the first login without a config, deckwm opens `deckwm-setup`: use the
default config or go through the settings. Run `deckwm-setup` any time to
change them, or edit `~/.config/deckwm/config` and press `Super+Shift+c`.

`Super+Return` opens a terminal, `Super+d` the console, `Super+Escape`
locks. All keys and settings: `man deckwm`, `man 5 deckwm`; scripting:
`man deckwm-msg`.

## Develop

```sh
meson setup build -Dwerror=true
meson compile -C build
meson test -C build
```

`werror` defaults to false so that a warning from a newer compiler can't
fail a distro or AUR build. Turn it on while developing, as above;
`tools/check.sh` turns it on in both of its build directories, existing
ones included.

The sanitizer build and every test suite: `sh tools/check.sh`.
Integration tests run deckwm inside a private Xvfb; set
`DECKWM_TEST_XEPHYR=1` to watch them in a window. `tools/make-shots.sh`
regenerates the screenshots in `docs/screenshots` (ignored here; they live on the `screenshots` branch), and
`tools/t490-check.sh` checks a real laptop session (GPU path, frame
times, locking, keys) and writes a report.

## License

MIT; see [LICENSE](LICENSE). The bundled fonts (VT323, Share Tech Mono)
are under the SIL Open Font License 1.1.
