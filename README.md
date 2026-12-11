# deckwm

deckwm is a cool tiling window manager for X11.

![deckwm, sprawl-noir theme](https://raw.githubusercontent.com/pzybak/deckwm/screenshots/sprawl-noir.png)

deckwm is made to be lightweight and nimble, while still including a few quality-of-life features that tiling WM users usually install separately. i3 users will feel at home here, and may enjoy some of the extra features!

cool nerd facts about deckwm:
- written in C11
- includes a bespoke GLES2 compositor

<table>
<tr>
<td><img src="https://raw.githubusercontent.com/pzybak/deckwm/screenshots/phosphor-green.png" alt="phosphor-green"></td>
<td><img src="https://raw.githubusercontent.com/pzybak/deckwm/screenshots/phosphor-amber.png" alt="phosphor-amber"></td>
<td><img src="https://raw.githubusercontent.com/pzybak/deckwm/screenshots/sprawl-noir.png" alt="sprawl-noir"></td>
</tr>
<tr>
<td align="center">phosphor-green</td>
<td align="center">phosphor-amber</td>
<td align="center">sprawl-noir</td>
</tr>
</table>

deckwm comes included with three cool hackerman themes. do you hate them? you can easily make your own

## why deckwm

it seems like so much development in this space nowadays is going towards wayland-based software. unfortunately, wayland sucks and will never be X11! i wanted to take the comfort i've developed with i3 over the years and make a WM that feels fun to navigate and looks cool out of the box, without losing any usability, creating a terrible piece of bloatware, or stapling 40 packages onto the side of i3 and not being able to recreate it on my next computer.

## the grand tour

### the grid

![grid map](https://raw.githubusercontent.com/pzybak/deckwm/screenshots/map-sprawl-noir.png)

what are workspaces? we have NODES, because that's what cool hackers are always using. in deckwm, every node occupies a space on a grid, and each node is named by its grid coordinate.
- you can move to an adjacent node with (super+arrows).
- you can bring an active window with you to an adjacent node with (super+shift+arrows).
- nodes with active windows get assigned the lowest available number, and can also be accessed directly with (super+numbers), in traditional i3 fashion.
- you can also directly assign nodes to numbers, if you really want to, i guess.
- if you want to view the entire grid and see which windows are in each node, you can use (super+g) to open a dropdown map. or, you can use (super+shift+g) to open the map in a window of its own!

### the deck console

![deck console](https://raw.githubusercontent.com/pzybak/deckwm/screenshots/console-sprawl-noir-apps-crop.png)

it's a menu that you can open with (super+d). it should be pretty familiar if you've used that keyboard combination before. you can search application names or active windows. use : to use deckwm-specific commands, or ! to use shell commands.

### notifications and laptop keys

<table>
<tr>
<td><img src="https://raw.githubusercontent.com/pzybak/deckwm/screenshots/notify-sprawl-noir-crop.png" alt="notifications"></td>
<td><img src="https://raw.githubusercontent.com/pzybak/deckwm/screenshots/osd-phosphor-green-boost-crop.png" alt="volume readout"></td>
</tr>
</table>

deckwm has a built-in statusbar with a configurable notification daemon. volume, brightness, wifi, and display keys should work out of the box if you have a thinkpad, but are currently untested on other laptops.

### locking

![lock screen](https://raw.githubusercontent.com/pzybak/deckwm/screenshots/lock-sprawl-noir-prompt.png)

deckwm uses xsecurelock, and has a simple lockscreen that matches your theme.

### effects

<table>
<tr>
<td><img src="https://raw.githubusercontent.com/pzybak/deckwm/screenshots/sprawl-noir-fx-off-crop.png" alt="effects off"></td>
<td><img src="https://raw.githubusercontent.com/pzybak/deckwm/screenshots/sprawl-noir-fx-1x-crop.png" alt="effects on"></td>
</tr>
<tr><td align="center">effects off</td><td align="center">effects on</td></tr>
</table>

there are some cool visual effects included -- simulated scanlines and phosphor glow for a cozy CRT effect. if you hate them, you can either turn them off in the config or keep your battery under 20% at all times (effects are automatically disabled when your battery is low). if they are temporarily distracting, disable them with (super+x).

### setup

![deckwm-setup](https://raw.githubusercontent.com/pzybak/deckwm/screenshots/setup-look-preview.png)

deckwm includes a config setup wizard. it will run automatically the first time you start deckwm, or if you start it without a config file in the expected location. you can also run it whenever you want to make a new config!

## installation

arch linux:

```sh
git clone https://github.com/pzybak/deckwm.git
cd deckwm/packaging/arch
makepkg -si
```

other distributions:

```sh
git clone https://github.com/pzybak/deckwm.git
cd deckwm
meson setup build --prefix=/usr -Dintegration_tests=false
meson compile -C build
sudo meson install -C build
```

dependencies: meson; libx11; libxcb (composite, damage, xfixes, shm, shape, randr, res, xkb; screensaver for idle locking); xcb-util-wm; libxkbcommon-x11; EGL and GLES 2 (Mesa); libpulse; libsystemd; freetype; harfbuzz; fontconfig; ncursesw; xsecurelock.

optional: xrandr (display key), rfkill (wi-fi key), brightnessctl

## starting deckwm

if you use a display manager, select deckwm on your login screen. if you don't use a display manager:

- add `exec deckwm` to the end of `~/.xinitrc` (if you have an existing exec command for another WM, remove that line as well)
- run `startx`

## quick reference

there are man pages with more info:
- `man deckwm`
- `man 5 deckwm`
- `man deckwm-msg`
- `man deckwm-setup`

| key | function |
|---|---|
| `super+return` | terminal |
| `super+d` | deck console |
| `super+g` | grid map |
| `super+arrows` | move to adjacent node |
| `super+shift+arrows` | bring focused window to adjacent node |
| `super+h/j/k/l` | focus inside the node |
| `super+grave` | drop-down terminal |
| `super+escape` | lock |
| `super+x` | effects off/on |
| `super+shift+c` | reload config |

## status

deckwm is fully functional, without any major bugs so far, and its current release is version 1.1.0. as issues are found, or i discover improvements to be made, updates will happen. i make no guarantee that this software will work for you, but i will try to make it work if it doesn't!

## contributing

i'm not looking for any programming help at the moment, but would massively appreciate your usage and feedback. if you have any issues, please create a github issue with a description of the issue and the output of ```deckwm-msg get_diag```.

## license

deckwm is released under an MIT license, and is bundled with fonts that are released under the SIL Open Font License. 

shoutout terry davis