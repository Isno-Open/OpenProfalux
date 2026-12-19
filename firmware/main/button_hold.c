/* L'appui long : la decision, sans la puce. Voir button_hold.h. */
#include "button_hold.h"

#include <stddef.h>

void button_hold_init(button_hold_t *h)
{
    *h = (button_hold_t){ 0 };
}

button_hold_state_t button_hold_step(button_hold_t *h, bool low, uint32_t now_ms)
{
    if (h->fired) {
        return BUTTON_HOLD_IDLE;   /* une seule demande de retour */
    }
    if (!low) {
        h->armed = true;           /* vue haute : un appui pourra compter */
        h->lows = 0;
        return BUTTON_HOLD_IDLE;
    }
    if (!h->armed) {
        return BUTTON_HOLD_IDLE;   /* basse sans avoir ete vue haute : bouton bloque, ignore */
    }
    if (h->lows == 0) {
        h->down_ms = now_ms;       /* la duree se compte depuis le debut de l'appui */
    }
    if (h->lows < BUTTON_HOLD_DEBOUNCE) {
        h->lows++;
    }
    if (h->lows < BUTTON_HOLD_DEBOUNCE) {
        return BUTTON_HOLD_IDLE;   /* pas encore un appui franc */
    }
    if ((uint32_t)(now_ms - h->down_ms) >= BUTTON_HOLD_RETURN_MS) {
        h->fired = true;
        return BUTTON_HOLD_RETURN;
    }
    return BUTTON_HOLD_HOLDING;
}
