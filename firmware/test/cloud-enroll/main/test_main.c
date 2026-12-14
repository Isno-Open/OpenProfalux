/* Banc de test des décisions du cloud (cloud_enroll.c) : validation du bundle d'appairage
 * (handler /api/cloud/pair) et gate d'activation (boot + /api/cloud/toggle). Sur PC. Voir README. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cloud_enroll.h"

/* Fausse NVS : une capacite en entrees de 32 octets, et la regle qui a cause le defaut : une valeur
 * remplacee s'ecrit AVANT que l'ancienne soit liberee (il faut donc la place des deux a la fois). */
#define ENTRY 32
typedef struct { int capacity, used; char *slot[CLOUD_CERT_SLOTS]; int fail_after; int writes; int unreadable; bool erase_breaks; } fake_nvs_t;
static int entries(const char *pem) { return pem ? (int)(strlen(pem) + 1 + ENTRY - 1) / ENTRY + 1 : 0; }
static int slot_index(const char *name) {
    for (int i = 0; i < CLOUD_CERT_SLOTS; i++) if (!strcmp(name, CLOUD_CERT_SLOT[i])) return i;
    return -1;
}
static cert_read_t fake_read(void *ctx, const char *name, char **pem) {
    fake_nvs_t *n = ctx; int i = slot_index(name); const char *v = n->slot[i];
    *pem = NULL;
    if (n->unreadable == i + 1) return CERT_READ_FAILED;   /* tas plein a la lecture (T16) */
    if (!v) return CERT_READ_ABSENT;
    *pem = strdup(v);
    return CERT_READ_OK;
}
static int fake_write(void *ctx, const char *name, const char *pem) {
    fake_nvs_t *n = ctx; int i = slot_index(name);
    if (!pem[0] && n->erase_breaks && n->writes > 0) return -1;   /* l'effacement de nettoyage lache (T18) */
    if (!pem[0]) { n->used -= entries(n->slot[i]); free(n->slot[i]); n->slot[i] = NULL; return 0; }
    if (n->fail_after >= 0 && n->writes++ >= n->fail_after) return -1;   /* panne voulue (T14) */
    if (n->used + entries(pem) > n->capacity) return -1;                 /* l'ancien est encore la */
    n->used += entries(pem) - entries(n->slot[i]);
    free(n->slot[i]); n->slot[i] = strdup(pem);
    return 0;
}
static fake_nvs_t nvs_with(int capacity, const char *ca, const char *cert, const char *key) {
    fake_nvs_t n = { .capacity = capacity, .fail_after = -1 };
    const char *v[CLOUD_CERT_SLOTS] = { ca, cert, key };
    for (int i = 0; i < CLOUD_CERT_SLOTS; i++) if (v[i]) { n.slot[i] = strdup(v[i]); n.used += entries(v[i]); }
    return n;
}
static bool holds(const fake_nvs_t *n, const char *ca, const char *cert, const char *key) {
    const char *v[CLOUD_CERT_SLOTS] = { ca, cert, key };
    for (int i = 0; i < CLOUD_CERT_SLOTS; i++) {
        if (!v[i] != !n->slot[i]) return false;
        if (v[i] && strcmp(v[i], n->slot[i])) return false;
    }
    return true;
}
static void release(fake_nvs_t *n) { for (int i = 0; i < CLOUD_CERT_SLOTS; i++) { free(n->slot[i]); n->slot[i] = NULL; } }
static char *pem(char c, int len) { char *s = malloc(len + 1); memset(s, c, len); s[len] = 0; return s; }

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

int main(void) {
    printf("Banc cloud_enroll\n");
    const char *dev = "opf-a1b2c3d4e5", *uri = "mqtts://mqtt.example.com:8883";
    const char *ca = "-----BEGIN CERTIFICATE-----...", *cert = ca, *key = "-----BEGIN PRIVATE KEY-----...";

    /* Bundle d'appairage : complet => accepté ; un champ manquant ou vide => refusé. */
    check(cloud_bundle_ok(dev, uri, ca, cert, key), "T0 bundle complet : accepté");
    check(!cloud_bundle_ok(NULL, uri, ca, cert, key), "T1 device_id manquant : refusé");
    check(!cloud_bundle_ok(dev, uri, ca, cert, NULL), "T2 clé manquante : refusée");
    check(!cloud_bundle_ok(dev, "", ca, cert, key), "T3 broker_url vide : refusé");
    check(!cloud_bundle_ok(dev, uri, "", cert, key), "T4 CA vide : refusé");

    /* Gate d'activation : il faut Wi-Fi + URL + interrupteur. */
    check(cloud_want(true, uri, true), "T5 wifi+uri+on : actif");
    check(!cloud_want(false, uri, true), "T6 wifi down : inactif");
    check(!cloud_want(true, "", true), "T7 pas d'URL (non appairé) : inactif");
    check(!cloud_want(true, uri, false), "T8 interrupteur coupé : inactif");
    check(!cloud_want(true, NULL, true), "T9 URL nulle : inactif");

    /* Enregistrement des certificats : tout ou rien, l'identite d'avant survit a un echec. Tailles
     * reelles d'un paquet du portail : CA 1180 o, certificat 1150 o, cle RSA 2048 1704 o. */
    char *nca = pem('A', 1180), *ncert = pem('B', 1150), *nkey = pem('C', 1704);
    char *oca = pem('a', 1180), *ocert = pem('b', 1150), *okey = pem('c', 1704);
    int set = entries(nca) + entries(ncert) + entries(nkey);
    fake_nvs_t n;
    cloud_cert_store_t st = { .ctx = &n, .read = fake_read, .write = fake_write };

    n = nvs_with(1000, NULL, NULL, NULL);
    check(cloud_store_certs(&st, nca, ncert, nkey) == CLOUD_CERTS_SAVED && holds(&n, nca, ncert, nkey),
          "T10 boitier neuf, place libre : certificats ecrits");

    /* Le cas de l'ATOM : un jeu ancien en place, et seulement 31 entrees libres en plus. */
    release(&n); n = nvs_with(set + 31, oca, ocert, okey);
    check(cloud_store_certs(&st, nca, ncert, nkey) == CLOUD_CERTS_SAVED && holds(&n, nca, ncert, nkey),
          "T11 memoire presque pleine, anciens en place : la place des anciens sert aux neufs");

    release(&n); n = nvs_with(set - 10, oca, ocert, NULL);   /* moins qu'un jeu complet, meme une fois vide */
    check(cloud_store_certs(&st, nca, ncert, nkey) == CLOUD_CERTS_REFUSED && holds(&n, oca, ocert, NULL),
          "T12 pas la place : refuse, les anciens sont remis tels quels");

    release(&n); n = nvs_with(set - 10, NULL, NULL, NULL);
    check(cloud_store_certs(&st, nca, ncert, nkey) == CLOUD_CERTS_REFUSED && holds(&n, NULL, NULL, NULL),
          "T13 boitier neuf sans la place : refuse, aucun certificat a moitie ecrit");

    release(&n); n = nvs_with(1000, oca, ocert, okey); n.fail_after = 2;   /* CA et certificat passent, plus rien ensuite */
    check(cloud_store_certs(&st, nca, ncert, nkey) == CLOUD_CERTS_LOST && holds(&n, NULL, NULL, NULL),
          "T14 la memoire lache pendant la remise : perte annoncee, rien de melange");

    check(!strcmp(cloud_certs_word(CLOUD_CERTS_REFUSED), CLOUD_WORD_NO_ROOM), "T15 mot du fil du refus");

    /* Revue Codex #165 : une cle ancienne illisible (tas plein) ne doit rien faire effacer. */
    release(&n); n = nvs_with(set - 10, oca, ocert, okey); n.unreadable = 3;
    check(cloud_store_certs(&st, nca, ncert, nkey) == CLOUD_CERTS_UNREAD && holds(&n, oca, ocert, okey),
          "T16 ancien certificat illisible : rien n'est efface ni ecrit");

    /* MQTT local, mesure du 2026-12-01 : CA de 1 759 o en place, 11 entrees libres, nouvelle CA de
     * 1 123 o. L'ancien emplacement doit servir au neuf. */
    char *bigca = pem('x', 1758), *smallca = pem('y', 1122);
    const char *const local_slot[] = { CLOUD_CERT_SLOT[0] };
    release(&n); n = nvs_with(entries(bigca) + 11, bigca, NULL, NULL);
    check(certs_replace(&st, local_slot, (const char *const[]){ smallca }, 1) == CLOUD_CERTS_SAVED
          && holds(&n, smallca, NULL, NULL), "T17 une CA remplace l'autre dans une memoire presque pleine");
    free(bigca); free(smallca);

    /* Revue Codex #165 : un neuf ecrit qu'on ne peut plus effacer n'est pas un « anciens remis ». */
    release(&n); n = nvs_with(1000, NULL, NULL, NULL); n.fail_after = 1; n.erase_breaks = true;
    check(cloud_store_certs(&st, nca, ncert, nkey) == CLOUD_CERTS_LOST,
          "T18 nettoyage impossible apres un echec : perte annoncee, pas un refus propre");
    release(&n);
    free(nca); free(ncert); free(nkey); free(oca); free(ocert); free(okey);

    printf(g_fail ? "\n%d test(s) en echec\n" : "\nTous les tests cloud_enroll passent\n", g_fail);
    return g_fail ? 1 : 0;
}
