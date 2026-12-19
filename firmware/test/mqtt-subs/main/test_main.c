/* Banc de mqtt_subs.c (abonnements regroupes en paquets SUBSCRIBE), sur PC. Voir README.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mqtt_subs.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ECHEC %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Decoupe toute la liste comme le firmware (subscribe_all) et verifie : chaque sujet une fois, dans l'ordre, avec
 * son prefixe ; chaque paquet sous MQTT_SUB_PACKET_MAX octets et MQTT_SUB_BATCH_MAX sujets ; rend le nombre de
 * paquets, -1 si un sujet ne tient pas. */
static int split(const char *prefix, const char *const *t, int n, int cap) {
    char *buf = malloc((size_t)cap);
    const char *out[MQTT_SUB_BATCH_MAX];
    int packets = 0, seen = 0;
    for (int i = 0; i < n;) {
        int k = -7, next = mqtt_sub_pack(prefix, t, n, i, buf, (size_t)cap, out, MQTT_SUB_BATCH_MAX, &k);
        if (next < 0) { free(buf); return -1; }
        CHECK(k >= 1 && k <= MQTT_SUB_BATCH_MAX && next == i + k, "paquet %d : %d sujet(s), suivant %d", packets, k, next);
        size_t wire = 0;
        for (int j = 0; j < k; j++) {
            char want[MQTT_SUB_PACKET_MAX + 8];
            snprintf(want, sizeof(want), "%s%s", prefix, t[i + j]);
            CHECK(!strcmp(out[j], want), "sujet %d : %.40s au lieu de %.40s", i + j, out[j], want);
            CHECK(out[j] >= buf && out[j] + strlen(out[j]) < buf + cap, "sujet %d hors du tampon", i + j);
            wire += MQTT_SUB_WIRE(strlen(out[j]));
        }
        CHECK(wire <= MQTT_SUB_PACKET_MAX, "paquet %d : %zu octets", packets, wire);
        seen += k; packets++; i = next;
    }
    CHECK(seen == n, "%d sujets vus sur %d", seen, n);
    free(buf);
    return packets;
}

int main(void) {
    /* Les abonnements reels d'une connexion cloud (le prefixe le plus long : 28 o), ceux du local. */
    static const char *const cloud[] = { "status", "cover/+/set", "cover/+/set_position", "cover/+/pulse", "cover/+/config", "listen/#",
        "ota/pull", "update/install", "ota/rollback", "remote/+/set", "remote/+/config", "ignored/+/set", "sched/set",
        "sched/presence/set", "sched/program/+/set", "backup/get", "cloud/forget", "cloud/name" };
    const int nc = (int)(sizeof(cloud) / sizeof(cloud[0]));
    /* T1 : tout est abonne, en peu de paquets (18 sujets : 18 paquets avant) */
    int p = split("openprofalux/opf-760b8bb67e/", cloud, nc, MQTT_SUB_PACKET_MAX);
    CHECK(p >= 2 && p <= 4, "cloud : %d paquets", p);
    p = split("openprofalux/", cloud, nc, MQTT_SUB_PACKET_MAX);
    CHECK(p >= 1 && p <= 3, "local : %d paquets", p);
    printf("T1 regroupement : ok\n");

    /* T2 : un paquet ne depasse jamais la borne, quelle que soit la longueur des sujets (1 a 300 o) */
    static char names[40][301];
    const char *t[40];
    for (int len = 1; len <= 300; len += 7) {
        for (int i = 0; i < 40; i++) { memset(names[i], 'a' + i % 26, (size_t)len); names[i][len] = 0; t[i] = names[i]; }
        int r = split("x/", t, 40, MQTT_SUB_PACKET_MAX);
        if (MQTT_SUB_WIRE((size_t)len + 2) <= MQTT_SUB_PACKET_MAX) CHECK(r > 0, "longueur %d : refuse", len);
        else CHECK(r == -1, "longueur %d : un sujet plus long que le paquet doit etre refuse", len);
    }
    printf("T2 borne du paquet : ok\n");

    /* T3 : tampon plus petit que le paquet : la borne du tampon tient aussi, jamais d'ecriture au-dela */
    p = split("openprofalux/opf-760b8bb67e/", cloud, nc, 64);
    CHECK(p >= nc / 2, "tampon de 64 o : %d paquets", p);
    CHECK(split("openprofalux/opf-760b8bb67e/", cloud, nc, 16) == -1, "tampon de 16 o : un sujet ne tient pas, refuse");
    printf("T3 borne du tampon : ok\n");

    /* T4 : au plus MQTT_SUB_BATCH_MAX sujets par paquet, meme tres courts */
    static const char *const shorts[] = { "a","b","c","d","e","f","g","h","i","j","k","l","m","n","o","p","q","r","s","t" };
    p = split("", shorts, 20, MQTT_SUB_PACKET_MAX);
    CHECK(p == (20 + MQTT_SUB_BATCH_MAX - 1) / MQTT_SUB_BATCH_MAX, "20 sujets courts : %d paquets", p);
    /* liste vide, debut hors bornes */
    int k = -1; char b[8]; const char *o[2];
    CHECK(mqtt_sub_pack("", shorts, 0, 0, b, sizeof(b), o, 2, &k) == 0 && k == 0, "liste vide");
    CHECK(mqtt_sub_pack("", shorts, 3, 5, b, sizeof(b), o, 2, &k) == 3 && k == 0, "debut hors bornes");
    printf("T4 nombre de sujets : ok\n");

    printf(fails ? "mqtt_subs : %d echec(s)\n" : "mqtt_subs : tout est vert\n", fails);
    return fails ? 1 : 0;
}
