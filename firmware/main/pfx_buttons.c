/* pfx_buttons.c : voir pfx_buttons.h. */
#include "pfx_buttons.h"
#include <string.h>

const pfx_move_t PFX_MOVES[PFX_MOVE_COUNT] = {
    { "up",   PFX_BTN_UP },
    { "stop", PFX_BTN_STOP },
    { "down", PFX_BTN_DOWN },
};

uint8_t pfx_move_button(const char *action) {
    if (!action) return 0;
    for (int i = 0; i < PFX_MOVE_COUNT; i++) if (!strcmp(PFX_MOVES[i].action, action)) return PFX_MOVES[i].button;
    return 0;
}
