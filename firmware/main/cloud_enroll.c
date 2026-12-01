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

static void erase_all(const cloud_cert_store_t *s) {
    for (int i = 0; i < CLOUD_CERT_SLOTS; i++) s->write(s->ctx, CLOUD_CERT_SLOT[i], "");
}

cloud_certs_result_t cloud_store_certs(const cloud_cert_store_t *s,
                                       const char *ca, const char *cert, const char *key) {
    const char *fresh[CLOUD_CERT_SLOTS] = { ca, cert, key };
    char *old[CLOUD_CERT_SLOTS] = { NULL };
    for (int i = 0; i < CLOUD_CERT_SLOTS; i++) {
        if (s->read(s->ctx, CLOUD_CERT_SLOT[i], &old[i]) == CERT_READ_FAILED) {
            for (int k = 0; k < CLOUD_CERT_SLOTS; k++) free(old[k]);
            return CLOUD_CERTS_UNREAD;   /* sans copie, on n'efface rien */
        }
    }

    erase_all(s);   /* la place d'abord : une NVS presque pleine ne porte pas l'ancien ET le neuf */
    bool written = true;
    for (int i = 0; i < CLOUD_CERT_SLOTS && written; i++)
        written = s->write(s->ctx, CLOUD_CERT_SLOT[i], fresh[i]) == 0;

    cloud_certs_result_t r = CLOUD_CERTS_SAVED;
    if (!written) {
        erase_all(s);   /* un neuf a moitie ecrit ne doit pas rester a cote d'un ancien */
        r = CLOUD_CERTS_REFUSED;
        for (int i = 0; i < CLOUD_CERT_SLOTS; i++)
            if (old[i] && s->write(s->ctx, CLOUD_CERT_SLOT[i], old[i]) != 0) r = CLOUD_CERTS_LOST;
    }
    for (int i = 0; i < CLOUD_CERT_SLOTS; i++) free(old[i]);
    return r;
}
