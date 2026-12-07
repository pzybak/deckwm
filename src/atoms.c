#include "atoms.h"

#include <stdlib.h>
#include <string.h>

struct atoms atoms;

static const char *const atom_names[] = {
#define DECKWM_ATOM_NAME(name) #name,
    DECKWM_ATOMS(DECKWM_ATOM_NAME)
#undef DECKWM_ATOM_NAME
};

#define NATOMS (sizeof atom_names / sizeof atom_names[0])

int atoms_init(xcb_connection_t *conn)
{
    xcb_intern_atom_cookie_t cookies[NATOMS];
    xcb_atom_t *out = (xcb_atom_t *)&atoms;
    int err = 0;

    for (size_t i = 0; i < NATOMS; i++)
        cookies[i] = xcb_intern_atom(conn, 0, (uint16_t)strlen(atom_names[i]),
                                     atom_names[i]);
    for (size_t i = 0; i < NATOMS; i++) {
        xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(conn, cookies[i], NULL);
        if (!r) {
            err = -1;
            continue;
        }
        out[i] = r->atom;
        free(r);
    }
    return err;
}
