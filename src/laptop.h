/* Laptop keys: volume, mic, brightness, Wi-Fi radio and the display
 * key, each with an on-screen readout of what the system reports
 * afterwards. Volume goes through the sound server connection
 * (volume.c), brightness through logind (brightnessctl without it), the
 * radio through rfkill, display layouts through xrandr.
 */
#ifndef DECKWM_LAPTOP_H
#define DECKWM_LAPTOP_H

#include "deco.h"

#include <stdbool.h>

struct font;
struct json_writer;
struct volume_state;

void laptop_init(void);
void laptop_fini(void);

/* Commands. False with *err (static) when it can't be done at all. */
bool laptop_volume(const char *what, int step, const char **err);   /* up down mute mic-mute */
bool laptop_brightness(int delta, const char **err);
/* What sets the brightness: "logind", "brightnessctl" or NULL (nothing). */
const char *laptop_brightness_via(void);
bool laptop_wifi_toggle(const char **err);
bool laptop_display(const char **err);
/* Show a readout without changing anything (volume mic brightness wifi). */
bool laptop_show(const char *what, const char **err);

/* The sound server reported a change; a new output shows the readout. */
void laptop_volume_changed(const struct volume_state *s);

/* For the compositor: the readout, or NULL. */
const struct deco *laptop_osd_ops(struct font **font);
bool laptop_osd_visible(void);
/* Show a short message in the readout (e.g. `:snapshot` saved). */
void laptop_osd_message(const char *tag, const char *line1, const char *line2,
                        const char *badge);

void laptop_dump(struct json_writer *w);

#endif
