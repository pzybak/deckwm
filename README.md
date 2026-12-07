# deckwm

A lightweight X11 window manager for laptops, styled after 80s console
decks and cold cyberspace. Every stylized element shows real information.

Status: early development (Task 1 of 24: skeleton and test harness).

## Build

```sh
meson setup build
meson compile -C build
meson test -C build
```

Debug build with AddressSanitizer and UndefinedBehaviorSanitizer:

```sh
meson setup build-asan -Db_sanitize=address,undefined -Dbuildtype=debug
meson test -C build-asan
```

Integration tests run deckwm inside a private Xvfb. To watch them in a
window instead, set `DECKWM_TEST_XEPHYR=1`.
