/* enrol_tx : voir enrol_tx.h. Pur, teste sur PC (firmware/test/enrol-tx). */
#include "enrol_tx.h"

static int8_t forced(uint8_t override) {
    return override == TXOVR_ON ? 1 : override == TXOVR_OFF ? 0 : -1;
}

void enrol_tx_clear(enrol_tx_t *s) {
    *s = (enrol_tx_t){ .freq_khz = 0, .te_us = 0, .rpt = TXOVR_INHERIT, .rmt = TXOVR_INHERIT };
}
/* La radio ignorerait un TE hors plage et emettrait avec le precedent : la session ne le retient pas. */
static enrol_tx_t accepted(const enrol_tx_t *request) {
    enrol_tx_t r = *request;
    if (!tx_te_accepted(r.te_us)) r.te_us = 0;
    return r;
}
void enrol_tx_capture(enrol_tx_t *s, const enrol_tx_t *request) { *s = accepted(request); }
void enrol_tx_learn(enrol_tx_t *s, const enrol_tx_t *request, bool given) { if (given) *s = accepted(request); }

tx_params_t enrol_tx_params(const enrol_tx_t *s) {
    return (tx_params_t){ .freq_khz = s->freq_khz, .te_us = s->te_us, .rpt = forced(s->rpt), .rmt = forced(s->rmt) };
}
uint32_t enrol_tx_emitted_te(const tx_params_t *p, uint32_t radio_te) {
    return p && tx_te_accepted(p->te_us) ? p->te_us : radio_te;
}
uint32_t enrol_tx_listen_khz(const enrol_tx_t *s) {
    return s ? s->freq_khz : 0;
}
