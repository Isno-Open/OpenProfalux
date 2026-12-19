/* L'appui long : la decision, sans la puce. Voir button_hold.h. */
#include "button_hold.h"

#include <stddef.h>

void button_hold_init(button_hold_t *h)
{
    *h = (button_hold_t){ 0 };
}

void button_hold_abort(button_hold_t *h)
{
    h->phase = BUTTON_PHASE_DONE;
}

/* Note effacee : rien ne redemarre tant que le doigt est sur le bouton (broche d'amorcage). */
static button_hold_state_t release_step(button_hold_t *h, bool low, uint32_t now_ms)
{
    if (low) {
        h->highs = 0;
        if (!h->stuck_told && (uint32_t)(now_ms - h->erased_ms) >= BUTTON_HOLD_STUCK_MS) {
            h->stuck_told = true;
            return BUTTON_HOLD_STUCK;
        }
        return BUTTON_HOLD_WAIT_RELEASE;
    }
    if (h->highs == 0) {
        h->up_ms = now_ms;          /* le relachement se compte depuis la premiere lecture haute */
    }
    if (h->highs < BUTTON_HOLD_DEBOUNCE) {
        h->highs++;
    }
    if (h->highs < BUTTON_HOLD_DEBOUNCE) {
        return BUTTON_HOLD_WAIT_RELEASE;   /* un rebond n'est pas un relachement */
    }
    if ((uint32_t)(now_ms - h->up_ms) < BUTTON_HOLD_SETTLE_MS) {
        return BUTTON_HOLD_WAIT_RELEASE;
    }
    h->phase = BUTTON_PHASE_DONE;
    return BUTTON_HOLD_RESTART;
}

button_hold_state_t button_hold_step(button_hold_t *h, bool low, uint32_t now_ms)
{
    if (h->phase == BUTTON_PHASE_DONE) {
        return BUTTON_HOLD_IDLE;
    }
    if (h->phase == BUTTON_PHASE_RELEASE) {
        return release_step(h, low, now_ms);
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
        h->phase = BUTTON_PHASE_RELEASE;
        h->erased_ms = now_ms;
        h->highs = 0;
        return BUTTON_HOLD_RETURN;
    }
    return BUTTON_HOLD_HOLDING;
}
