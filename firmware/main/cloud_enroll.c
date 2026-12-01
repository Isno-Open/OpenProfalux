/* Décisions du cloud (bundle d'enrôlement, activation). Unités PURES : voir cloud_enroll.h. */
#include "cloud_enroll.h"
#include <stdlib.h>

static bool present(const char *s) { return s && s[0]; }

bool cloud_bundle_ok(const char *device_id, const char *broker_url,
                     const char *ca, const char *cert, const char *key) {
    return present(device_id) && present(broker_url) && present(ca) && present(cert) && present(key);
}

bool cloud_want(bool wifi_up, const char *cloud_uri, bool cloud_on) {
    return wifi_up && present(cloud_uri) && cloud_on;
}

const char *const CLOUD_CERT_SLOT[CLOUD_CERT_SLOTS] = { "cloud_ca", "cloud_cert", "cloud_key" };

static const char *const CERTS_WORD[] = {
    [CLOUD_CERTS_SAVED] = CLOUD_WORD_SAVED, [CLOUD_CERTS_REFUSED] = CLOUD_WORD_NO_ROOM,
    [CLOUD_CERTS_LOST] = CLOUD_WORD_LOST, [CLOUD_CERTS_UNREAD] = CLOUD_WORD_UNREAD,
};
const char *cloud_certs_word(cloud_certs_result_t r) { return CERTS_WORD[r]; }

#define CERTS_MAX 3

static void erase_all(const cloud_cert_store_t *s, const char *const *slots, int n) {
    for (int i = 0; i < n; i++) s->write(s->ctx, slots[i], "");
}

cloud_certs_result_t certs_replace(const cloud_cert_store_t *s, const char *const *slots,
                                   const char *const *fresh, int n) {
    if (n < 1 || n > CERTS_MAX) return CLOUD_CERTS_REFUSED;
    char *old[CERTS_MAX] = { NULL };
    for (int i = 0; i < n; i++) {
        if (s->read(s->ctx, slots[i], &old[i]) == CERT_READ_FAILED) {
            for (int k = 0; k < n; k++) free(old[k]);
            return CLOUD_CERTS_UNREAD;   /* sans copie, on n'efface rien */
        }
    }

    erase_all(s, slots, n);   /* la place d'abord : une NVS presque pleine ne porte pas l'ancien ET le neuf */
    bool written = true;
    for (int i = 0; i < n && written; i++)
        written = s->write(s->ctx, slots[i], fresh[i]) == 0;

    cloud_certs_result_t r = CLOUD_CERTS_SAVED;
    if (!written) {
        erase_all(s, slots, n);   /* un neuf a moitie ecrit ne doit pas rester a cote d'un ancien */
        r = CLOUD_CERTS_REFUSED;
        for (int i = 0; i < n; i++)
            if (old[i] && s->write(s->ctx, slots[i], old[i]) != 0) r = CLOUD_CERTS_LOST;
    }
    for (int i = 0; i < n; i++) free(old[i]);
    return r;
}

cloud_certs_result_t cloud_store_certs(const cloud_cert_store_t *s,
                                       const char *ca, const char *cert, const char *key) {
    const char *const fresh[CLOUD_CERT_SLOTS] = { ca, cert, key };
    return certs_replace(s, CLOUD_CERT_SLOT, fresh, CLOUD_CERT_SLOTS);
}
