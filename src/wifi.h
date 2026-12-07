#ifndef DECKWM_WIFI_H
#define DECKWM_WIFI_H

#include <stdbool.h>
#include <stddef.h>

/* The network name iface is connected to. False if unknown. */
bool wifi_ssid(const char *iface, char *out, size_t len);
void wifi_fini(void);

#endif
