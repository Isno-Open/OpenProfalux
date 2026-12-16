/* Banc de test de sched (programmation horaire, simulation de presence), sur PC.
 * Voir README.md. Rend 0 si tout passe, 1 sinon. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "sched.h"
#include "sched_text.h"
#include "mqtt_rx.h"

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

static sched_prog_t prog(uint8_t days, int h, int m, uint8_t action, bool vary) {
    sched_prog_t p; memset(&p, 0, sizeof(p));
    p.on = true; p.days = days; p.minute = (uint16_t)(h * 60 + m); p.action = action; p.vary = vary;
    strcpy(p.target, "Volet bureau");
    return p;
}

/* Un enregistrement binaire abime a un ou deux octets (at2 < 0 : un seul) est-il refuse, sans rien rendre ? */
static bool unpack_refuses(const uint8_t *src, size_t len, int at1, uint8_t v1, int at2, uint8_t v2) {
    uint8_t copy[SCHED_PACK_MAX];
    sched_prog_t out[SCHED_MAX]; int n = -7; sched_opts_t o = { false, 0 };
    memcpy(copy, src, len);
    copy[at1] = v1;
    if (at2 >= 0) copy[at2] = v2;
    return sched_unpack(copy, len, out, &n, &o) != 0 && n == -7 && o.jitter == 0;
}

/* SipHash-2-4, cle 00 01 ... 0f, message 00 01 ... (n - 1) pour n = 0 a 63 : les vecteurs de reference de
 * l'algorithme, engendres par OpenSSL (openssl mac -macopt hexkey:000102030405060708090a0b0c0d0e0f -macopt size:8
 * SIPHASH), une mise en oeuvre independante. Resultat lu poids faible d'abord. */
static const uint64_t SIPHASH_REF[64] = {
    0x726fdb47dd0e0e31ull, 0x74f839c593dc67fdull, 0x0d6c8009d9a94f5aull,
    0x85676696d7fb7e2dull, 0xcf2794e0277187b7ull, 0x18765564cd99a68dull,
    0xcbc9466e58fee3ceull, 0xab0200f58b01d137ull, 0x93f5f5799a932462ull,
    0x9e0082df0ba9e4b0ull, 0x7a5dbbc594ddb9f3ull, 0xf4b32f46226bada7ull,
    0x751e8fbc860ee5fbull, 0x14ea5627c0843d90ull, 0xf723ca908e7af2eeull,
    0xa129ca6149be45e5ull, 0x3f2acc7f57c29bdbull, 0x699ae9f52cbe4794ull,
    0x4bc1b3f0968dd39cull, 0xbb6dc91da77961bdull, 0xbed65cf21aa2ee98ull,
    0xd0f2cbb02e3b67c7ull, 0x93536795e3a33e88ull, 0xa80c038ccd5ccec8ull,
    0xb8ad50c6f649af94ull, 0xbce192de8a85b8eaull, 0x17d835b85bbb15f3ull,
    0x2f2e6163076bcfadull, 0xde4daaaca71dc9a5ull, 0xa6a2506687956571ull,
    0xad87a3535c49ef28ull, 0x32d892fad841c342ull, 0x7127512f72f27cceull,
    0xa7f32346f95978e3ull, 0x12e0b01abb051238ull, 0x15e034d40fa197aeull,
    0x314dffbe0815a3b4ull, 0x027990f029623981ull, 0xcadcd4e59ef40c4dull,
    0x9abfd8766a33735cull, 0x0e3ea96b5304a7d0ull, 0xad0c42d6fc585992ull,
    0x187306c89bc215a9ull, 0xd4a60abcf3792b95ull, 0xf935451de4f21df2ull,
    0xa9538f0419755787ull, 0xdb9acddff56ca510ull, 0xd06c98cd5c0975ebull,
    0xe612a3cb9ecba951ull, 0xc766e62cfcadaf96ull, 0xee64435a9752fe72ull,
    0xa192d576b245165aull, 0x0a8787bf8ecb74b2ull, 0x81b3e73d20b49b6full,
    0x7fa8220ba3b2eceaull, 0x245731c13ca42499ull, 0xb78dbfaf3a8d83bdull,
    0xea1ad565322a1a0bull, 0x60e61c23a3795013ull, 0x6606d7e446282b93ull,
    0x6ca4ecb15c5f91e1ull, 0x9f626da15c9625f3ull, 0xe51b38608ef25f57ull,
    0x958a324ceb064572ull,
};

#define WEEKDAYS 0x1F
#define MONDAY   0x01
#define SUNDAY   0x40

int main(void) {
    const sched_opts_t home = { false, SCHED_JITTER_DEF };   /* sans simulation de presence */
    const sched_opts_t away = { true, SCHED_JITTER_DEF };    /* simulation de presence active */
    const uint32_t J = 20746;   /* mardi 2026-10-20 */
    /* Graines de test : seed_a est la cle des vecteurs de reference de SipHash (00 01 ... 0f), seed_b n'en differe
     * que d'un bit. */
    sched_seed_t seed_a, seed_b;
    for (int k = 0; k < SCHED_SEED_LEN; k++) seed_a.bytes[k] = (uint8_t)k;
    seed_b = seed_a;
    seed_b.bytes[SCHED_SEED_LEN - 1] ^= 0x80;
    printf("Banc sched\n");

    /* T0 : numero du jour civil, et jour de la semaine qui en decoule. */
    check(sched_day(1970, 1, 1) == 0 && sched_day(2026, 10, 20) == J && sched_day(2000, 2, 29) == 11016
          && sched_day(2026, 3, 29) == 20541, "T0 numero du jour civil (1970, 2026, 29 fevrier, heure d'ete)");

    /* T1 : heure exacte, jours coches. */
    sched_prog_t p = prog(WEEKDAYS, 7, 30, SCHED_DOWN, false);
    check(sched_due(&p, 0, J, 1, 450, &home, &seed_a, SCHED_NEVER), "T1 mardi 07:30 : part");
    check(!sched_due(&p, 0, J, 5, 450, &home, &seed_a, SCHED_NEVER) && !sched_due(&p, 0, J, 6, 450, &home, &seed_a, SCHED_NEVER),
          "T1 samedi et dimanche non coches : ne part pas");
    check(!sched_due(&p, 0, J, 1, 449, &home, &seed_a, SCHED_NEVER), "T1 07:29 : pas encore");

    /* T2 : rattrapage de SCHED_CATCHUP minutes, jamais plus. */
    check(sched_due(&p, 0, J, 1, 451, &home, &seed_a, SCHED_NEVER) && sched_due(&p, 0, J, 1, 452, &home, &seed_a, SCHED_NEVER)
          && !sched_due(&p, 0, J, 1, 453, &home, &seed_a, SCHED_NEVER), "T2 rattrapage : 07:31 et 07:32 oui, 07:33 non");

    /* T3 : une seule fois par jour ; le lendemain, de nouveau. */
    check(!sched_due(&p, 0, J, 1, 450, &home, &seed_a, J) && sched_due(&p, 0, J + 1, 2, 450, &home, &seed_a, J),
          "T3 deja execute aujourd'hui : non ; demain : oui");

    /* T4 : heure repetee du passage a l'heure d'hiver (02:30 vu deux fois le 25/10). */
    sched_prog_t n = prog(SUNDAY, 2, 30, SCHED_UP, false);
    bool first = sched_due(&n, 1, 20751, 6, 150, &home, &seed_a, SCHED_NEVER);
    check(first && !sched_due(&n, 1, 20751, 6, 150, &home, &seed_a, 20751), "T4 02:30 repete : une seule execution");

    /* T5 : inactif : jamais. */
    sched_prog_t off = p; off.on = false;
    check(!sched_due(&off, 0, J, 1, 450, &home, &seed_a, SCHED_NEVER), "T5 programme inactif : jamais");

    /* T6 : decalage de presence borne, stable, et des deux cotes. */
    bool bounded = true, stable = true, neg = false, pos = false;
    for (uint32_t d = J; d < J + 400; d++)
        for (int i = 0; i < SCHED_MAX; i++) {
            int o = sched_offset(&seed_a, d, i, 20);
            if (o < -20 || o > 20) bounded = false;
            if (o != sched_offset(&seed_a, d, i, 20)) stable = false;
            if (o < 0) neg = true;
            if (o > 0) pos = true;
        }
    check(bounded && stable && neg && pos && sched_offset(&seed_a, J, 0, 0) == 0,
          "T6 decalage dans [-20, +20], stable, des deux cotes ; ecart 0 = aucun");
    check(sched_offset(&seed_a, J, 0, 20) != sched_offset(&seed_a, J + 1, 0, 20)
          || sched_offset(&seed_a, J, 0, 20) != sched_offset(&seed_a, J + 2, 0, 20),
          "T6 le decalage change d'un jour a l'autre");

    /* T7 : seulement en absence, et pour les programmes « varier ». */
    sched_prog_t v = prog(WEEKDAYS, 7, 30, SCHED_UP, true);
    int today_at = 450 + sched_offset(&seed_a, J, 3, SCHED_JITTER_DEF);
    check(sched_minute_for(&v, 3, J, &away, &seed_a) == today_at && sched_minute_for(&v, 3, J, &home, &seed_a) == 450
          && sched_minute_for(&p, 3, J, &away, &seed_a) == 450, "T7 decale en absence et si « varier », sinon heure fixe");
    check(sched_due(&v, 3, J, 1, today_at, &away, &seed_a, SCHED_NEVER), "T7 part a l'heure decalee du jour");

    /* T8 : pas de passage a la veille ni au lendemain. */
    sched_prog_t early = prog(SCHED_ALL_DAYS, 0, 5, SCHED_UP, true), late = prog(SCHED_ALL_DAYS, 23, 55, SCHED_DOWN, true);
    bool in_day = true;
    for (uint32_t d = J; d < J + 400; d++) {
        int a = sched_minute_for(&early, 0, d, &away, &seed_a), b = sched_minute_for(&late, 1, d, &away, &seed_a);
        if (a < 0 || a >= SCHED_DAY_MINUTES || b < 0 || b >= SCHED_DAY_MINUTES) in_day = false;
    }
    check(in_day, "T8 00:05 et 23:55 decales : toujours dans la journee");

    /* T9 : prochain declenchement. */
    sched_prog_t list[3] = { prog(WEEKDAYS, 7, 30, SCHED_UP, false), prog(WEEKDAYS, 21, 0, SCHED_DOWN, false),
                            prog(MONDAY, 12, 0, SCHED_POS, false) };
    int dd = -1, at = -1;
    int i = sched_next(list, 3, J, 1, 600, &home, &seed_a, NULL, &dd, &at);
    check(i == 1 && dd == 0 && at == 1260, "T9 mardi 10:00 : prochain = 21:00 aujourd'hui");
    i = sched_next(list, 3, J, 1, 1300, &home, &seed_a, NULL, &dd, &at);
    check(i == 0 && dd == 1 && at == 450, "T9 mardi 21:40 : prochain = mercredi 07:30");
    uint32_t last[3] = { SCHED_NEVER, J, SCHED_NEVER };
    i = sched_next(list, 3, J, 1, 1260, &home, &seed_a, last, &dd, &at);
    check(i == 0 && dd == 1, "T9 21:00 deja execute : on passe au lendemain");
    sched_prog_t monday_only = prog(MONDAY, 8, 0, SCHED_UP, false);
    i = sched_next(&monday_only, 1, J + 5, 6, 900, &home, &seed_a, NULL, &dd, &at);
    check(i == 0 && dd == 1 && at == 480, "T9 dimanche : prochain = lundi (changement de semaine)");
    sched_prog_t none = monday_only; none.on = false;
    check(sched_next(&none, 1, J, 1, 0, &home, &seed_a, NULL, &dd, &at) == -1, "T9 aucun programme actif : -1");

    /* T10 : controle des saisies. */
    sched_prog_t c = prog(WEEKDAYS, 7, 30, SCHED_POS, false); c.value = 30;
    check(!sched_check(&c, SCHED_TARGET_SHUTTER) && sched_check(&c, SCHED_TARGET_CENTRAL) && sched_check(&c, SCHED_TARGET_ZONE)
          && sched_check(&c, SCHED_TARGET_NONE),
          "T10 position : permise vers un volet, refusee vers une centrale, une zone, une cible introuvable");
    sched_prog_t up = prog(WEEKDAYS, 7, 30, SCHED_UP, false);
    check(!sched_check(&up, SCHED_TARGET_CENTRAL) && !sched_check(&up, SCHED_TARGET_ZONE), "T10 ouvrir vers une centrale ou une zone : permis");
    sched_prog_t bad = up; bad.days = 0;
    sched_prog_t bad2 = up; bad2.minute = 1440;
    sched_prog_t bad3 = c; bad3.value = 101;
    sched_prog_t bad4 = up; bad4.target[0] = 0;
    check(sched_check(&bad, SCHED_TARGET_SHUTTER) && sched_check(&bad2, SCHED_TARGET_SHUTTER)
          && sched_check(&bad3, SCHED_TARGET_SHUTTER) && sched_check(&bad4, SCHED_TARGET_SHUTTER),
          "T10 aucun jour, heure 24:00, position 101 %, cible vide : refuses");

    /* T11 : pas de portail dans un horaire, ni d'une centrale qui en contient un, quelle que soit l'action. */
    sched_prog_t stop = prog(WEEKDAYS, 7, 30, SCHED_STOP, false);
    check(sched_check(&up, SCHED_TARGET_NOT_SHUTTER) && sched_check(&stop, SCHED_TARGET_NOT_SHUTTER)
          && sched_check(&c, SCHED_TARGET_NOT_SHUTTER),
          "T11 portail : refuse (ouvrir, stop, position)");
    check(sched_check(&up, SCHED_TARGET_CENTRAL_MIXED) && sched_check(&stop, SCHED_TARGET_CENTRAL_MIXED)
          && strstr(sched_check(&up, SCHED_TARGET_CENTRAL_MIXED), "portail"),
          "T11 centrale qui contient un portail : refusee, avec la raison");

    /* T12 : un nombre du JSON en entier, borne AVANT la conversion (une conversion hors bornes est un
     * comportement indefini), sans rien ramener en silence dans les bornes. */
    int out = -7;
    check(sched_int_in(0, 0, SCHED_POS_MAX, &out) && out == 0 && sched_int_in(100, 0, SCHED_POS_MAX, &out) && out == 100
          && sched_int_in(SCHED_JITTER_MIN, SCHED_JITTER_MIN, SCHED_JITTER_MAX, &out) && out == SCHED_JITTER_MIN,
          "T12 bornes comprises : 0 et 100 % ; ecart minimal");
    out = -7;
    check(!sched_int_in(101, 0, SCHED_POS_MAX, &out) && !sched_int_in(-1, 0, SCHED_POS_MAX, &out)
          && !sched_int_in(4, SCHED_JITTER_MIN, SCHED_JITTER_MAX, &out) && !sched_int_in(61, SCHED_JITTER_MIN, SCHED_JITTER_MAX, &out)
          && out == -7, "T12 hors bornes (101 %, -1 %, ecart 4 et 61) : refuses, sortie intacte");
    double nan = 0.0 / 0.0;
    check(!sched_int_in(nan, 0, SCHED_POS_MAX, &out) && !sched_int_in(1e300, 0, SCHED_ALL_DAYS, &out)
          && !sched_int_in(-1e300, 0, SCHED_ALL_DAYS, &out) && !sched_int_in(4294967296.0, 0, SCHED_ALL_DAYS, &out)
          && out == -7, "T12 NaN, 1e300, -1e300, 2^32 : refuses sans conversion");
    check(!sched_int_in(20.5, SCHED_JITTER_MIN, SCHED_JITTER_MAX, &out) && !sched_int_in(31.25, 0, SCHED_ALL_DAYS, &out)
          && out == -7, "T12 valeurs non entieres (20.5, 31.25) : refusees");
    check(!sched_int_in(SCHED_ALL_DAYS + 1, 0, SCHED_ALL_DAYS, &out) && sched_int_in(SCHED_ALL_DAYS, 0, SCHED_ALL_DAYS, &out)
          && out == SCHED_ALL_DAYS, "T12 jours : 0x7F accepte, 0x80 refuse (plus de masque silencieux)");

    /* T13 : reenregistrer ne relance pas un programme deja execute (revues Codex de #167 sur bc717e8 et 6ce6163). */
    sched_prog_t a = prog(WEEKDAYS, 7, 30, SCHED_DOWN, false), b = prog(WEEKDAYS, 20, 0, SCHED_UP, false);
    sched_prog_t olds[2] = { a, b };
    uint32_t old_last[2] = { J, SCHED_NEVER }, got[SCHED_MAX];   /* a a tourne aujourd'hui a 07:30, b pas encore */
    sched_carry_last(olds, 2, olds, old_last, 2, true, J, 450, &home, &seed_a, got);
    check(got[0] == J && got[1] == SCHED_NEVER, "T13 liste inchangee enregistree a 07:30 : le programme de 07:30 garde « fait » (pas de second ordre)");
    sched_prog_t b2 = prog(WEEKDAYS, 21, 0, SCHED_UP, false), news[2] = { a, b2 };
    sched_carry_last(news, 2, olds, old_last, 2, true, J, 450, &home, &seed_a, got);
    check(got[0] == J && got[1] == SCHED_NEVER, "T13 un autre programme modifie : celui de 07:30 garde « fait », le modifie partira a son heure");
    sched_prog_t moved[1] = { a };
    sched_carry_last(moved, 1, (sched_prog_t[]){ b, a }, (uint32_t[]){ SCHED_NEVER, J }, 2, true, J, 450, &home, &seed_a, got);
    check(got[0] == J, "T13 retrouve a une autre place (un programme supprime avant lui) : garde « fait »");
    sched_prog_t a_later = prog(WEEKDAYS, 7, 45, SCHED_DOWN, false), a_other = a, a_off = a;
    strcpy(a_other.target, "Volet salon"); a_off.on = false;
    sched_prog_t changed[3] = { a_later, a_other, a_off };
    sched_carry_last(changed, 3, olds, old_last, 2, true, J, 450, &home, &seed_a, got);
    check(got[0] == SCHED_NEVER && got[1] == SCHED_NEVER && got[2] == SCHED_NEVER,
          "T13 heure, cible ou etat change : c'est un autre programme, il ne reprend pas « fait »");
    sched_carry_last((sched_prog_t[]){ a_later }, 1, olds, old_last, 2, true, J, 470, &home, &seed_a, got);
    uint32_t passed = got[0];
    sched_carry_last((sched_prog_t[]){ a_later }, 1, olds, old_last, 2, false, J, 470, &home, &seed_a, got);
    check(passed == J && got[0] == SCHED_NEVER, "T13 nouveau programme dont l'heure est passee : « fait » ; sans heure synchronisee : jamais");
    /* Le cas de Codex : meme ordre a 07:30, l'un fixe (deja execute), l'autre a heure variable (prevu plus tard
     * aujourd'hui) ; reenregistres a 07:35, chacun garde SON jour. */
    sched_prog_t fixed = prog(WEEKDAYS, 7, 30, SCHED_DOWN, false), varied = prog(WEEKDAYS, 7, 30, SCHED_DOWN, true), pair[2] = { fixed, varied };
    uint32_t pair_last[2] = { J, SCHED_NEVER };
    sched_carry_last(pair, 2, pair, pair_last, 2, true, J, 455, &away, &seed_a, got);
    check(got[0] == J && got[1] == SCHED_NEVER, "T13 meme ordre, l'un fixe execute, l'autre a heure variable pas encore : chacun garde le sien");
    sched_prog_t reordered[2] = { varied, fixed };
    sched_carry_last(reordered, 2, pair, pair_last, 2, true, J, 455, &away, &seed_a, got);
    check(got[0] == SCHED_NEVER && got[1] == J, "T13 le meme cas, programmes intervertis : chacun retrouve SON ancien (pas celui de la meme place)");
    sched_prog_t dup[2] = { a, a };
    sched_carry_last(dup, 2, (sched_prog_t[]){ a }, (uint32_t[]){ J }, 1, true, J, 450, &home, &seed_a, got);
    check(got[0] == J && got[1] == SCHED_NEVER, "T13 programme duplique : la copie ne reprend pas « fait » de l'original");
    sched_prog_t twins[2] = { a, a };
    sched_carry_last(twins, 2, twins, (uint32_t[]){ J, SCHED_NEVER }, 2, true, J, 450, &home, &seed_a, got);
    uint32_t t0 = got[0], t1 = got[1];
    sched_carry_last((sched_prog_t[]){ a }, 1, twins, (uint32_t[]){ SCHED_NEVER, J }, 2, true, J, 450, &home, &seed_a, got);
    check(t0 == J && t1 == SCHED_NEVER && got[0] == SCHED_NEVER, "T13 deux programmes identiques : un ancien ne sert qu'une fois, a la meme place d'abord");
    check(sched_same_program(&a, &a) && !sched_same_program(&fixed, &varied) && !sched_same_program(&a, &a_off) && !sched_same_program(&a, &a_other),
          "T13 programmes identiques en tout seulement (heure variable, etat et cible compris)");

    /* T14 : la nature d'une cible suit l'ordre partout ou il va (revue Codex de #167 : un portail a suiveurs
     * etait classe zone, et une centrale qui le contenait passait). */
    const sched_device_t devs[] = {
        { "Salon", false, true, NULL },
        { "Cuisine", false, true, "" },
        { "Portail", false, false, NULL },
        { "Portail zone", false, false, "Salon" },              /* un portail qui a des suiveurs */
        { "Zone portail", false, true, "Cuisine, Portail" },    /* une zone qui fait suivre un portail */
        { "Zone volets", false, true, "Cuisine" },
        { "Tous", true, true, "Salon,Zone volets" },
        { "Avec portail zone", true, true, "Salon,Portail zone" },
        { "Avec zone portail", true, true, "Salon,Zone portail" },
        { "Avec portail", true, true, "Portail" },
        { "Centrale de centrales", true, true, "Avec portail,Salon" },   /* une centrale ne diffuse pas a une autre */
    };
    const int nd = (int)(sizeof(devs) / sizeof(devs[0]));
    check(sched_target_kind(devs, nd, "Salon") == SCHED_TARGET_SHUTTER && sched_target_kind(devs, nd, "Cuisine") == SCHED_TARGET_SHUTTER
          && sched_target_kind(devs, nd, "Zone volets") == SCHED_TARGET_ZONE && sched_target_kind(devs, nd, "Tous") == SCHED_TARGET_CENTRAL
          && sched_target_kind(devs, nd, "Inconnu") == SCHED_TARGET_NONE && sched_target_kind(devs, nd, "") == SCHED_TARGET_NONE,
          "T14 volet, zone de volets, centrale de volets, introuvable : classes");
    check(sched_target_kind(devs, nd, "Portail") == SCHED_TARGET_NOT_SHUTTER && sched_target_kind(devs, nd, "Portail zone") == SCHED_TARGET_NOT_SHUTTER,
          "T14 un portail, meme avec des suiveurs : portail (le type passe d'abord)");
    check(sched_target_kind(devs, nd, "Zone portail") == SCHED_TARGET_ZONE_MIXED
          && strstr(sched_check(&p, SCHED_TARGET_ZONE_MIXED), "portail"),
          "T14 une zone qui fait suivre un portail : refusee, avec la raison");
    check(sched_target_kind(devs, nd, "Avec portail") == SCHED_TARGET_CENTRAL_MIXED
          && sched_target_kind(devs, nd, "Avec portail zone") == SCHED_TARGET_CENTRAL_MIXED
          && sched_target_kind(devs, nd, "Avec zone portail") == SCHED_TARGET_CENTRAL_MIXED,
          "T14 une centrale qui atteint un portail (membre, portail a suiveurs, suiveur d'une zone membre) : refusee");
    check(sched_target_kind(devs, nd, "Centrale de centrales") == SCHED_TARGET_CENTRAL,
          "T14 une centrale membre d'une centrale n'est pas parcourue (shutters_cmd ne diffuse pas a une centrale)");

    /* T15 : enregistrement binaire en NVS (relecture de Shad107 sur b785e4f : la chaine JSON de 16 programmes
     * devait tenir dans une seule page de la NVS). */
    sched_prog_t full[SCHED_MAX], back[SCHED_MAX];
    for (int i = 0; i < SCHED_MAX; i++) {
        full[i] = prog((uint8_t)(1 + i % 0x7F), i % 24, (i * 7) % 60, (uint8_t)(i % SCHED_ACTION_COUNT), i % 2);
        full[i].value = (uint8_t)(i * 6); full[i].on = i % 3 != 0;
        memset(full[i].target, 0, sizeof(full[i].target));
        snprintf(full[i].target, sizeof(full[i].target), "Volet chambre parent%03d", i);   /* 23 caracteres */
    }
    const sched_opts_t away30 = { true, 30 };
    uint8_t buf[SCHED_PACK_MAX + 8];
    size_t len = sched_pack(full, SCHED_MAX, &away30, buf, sizeof(buf));
    int nb = -1; sched_opts_t ob = { false, 0 };
    bool same = len == SCHED_PACK_MAX && sched_unpack(buf, len, back, &nb, &ob) == 0 && nb == SCHED_MAX && ob.presence && ob.jitter == 30;
    for (int i = 0; same && i < SCHED_MAX; i++)
        same = back[i].on == full[i].on && back[i].days == full[i].days && back[i].minute == full[i].minute
               && back[i].action == full[i].action && back[i].value == full[i].value && back[i].vary == full[i].vary
               && !strcmp(back[i].target, full[i].target);
    check(same && SCHED_PACK_MAX <= 512, "T15 16 programmes aux cibles de 23 caracteres : 500 o, relus a l'identique");
    nb = -1; check(sched_pack(full, 0, &home, buf, sizeof(buf)) == SCHED_PACK_HEADER && sched_unpack(buf, SCHED_PACK_HEADER, back, &nb, &ob) == 0
                   && nb == 0 && sched_pack(full, SCHED_MAX, &home, buf, SCHED_PACK_MAX - 1) == 0 && sched_pack(full, SCHED_MAX + 1, &home, buf, sizeof(buf)) == 0,
                   "T15 liste vide ; tampon trop petit ou trop de programmes : rien d'ecrit");
    len = sched_pack(full, 2, &home, buf, sizeof(buf));
    const int H = SCHED_PACK_HEADER;
    check(unpack_refuses(buf, len, 0, SCHED_PACK_FORMAT + 1, -1, 0) && unpack_refuses(buf, len, 1, SCHED_MAX + 1, -1, 0)
          && unpack_refuses(buf, len, 2, 2, -1, 0) && unpack_refuses(buf, len, 3, SCHED_JITTER_MAX + 1, -1, 0)
          && unpack_refuses(buf, len, 3, SCHED_JITTER_MIN - 1, -1, 0),
          "T15 en-tete abime (format inconnu, trop de programmes, presence 2, ecart 61 ou 4) : refuse");
    check(unpack_refuses(buf, len, H + 2, 0xA0, H + 3, 0x05) && unpack_refuses(buf, len, H + 1, 0x80, -1, 0)
          && unpack_refuses(buf, len, H + 1, 0, -1, 0) && unpack_refuses(buf, len, H + 4, SCHED_ACTION_COUNT, -1, 0)
          && unpack_refuses(buf, len, H + 4, SCHED_POS, H + 5, 101) && unpack_refuses(buf, len, H + 0, 2, -1, 0)
          && unpack_refuses(buf, len, H + 7 + SCHED_TARGET_LEN - 1, 'x', -1, 0) && unpack_refuses(buf, len, H + 7, 0, -1, 0),
          "T15 programme abime (heure 24:00, jour 0x80, aucun jour, action inconnue, position 101, actif 2, cible sans zero final ou vide) : refuse");
    nb = -7;
    check(sched_unpack(buf, len - 1, back, &nb, &ob) != 0 && sched_unpack(buf, len + 1, back, &nb, &ob) != 0
          && sched_unpack(NULL, 0, back, &nb, &ob) != 0 && nb == -7, "T15 taille fausse (tronque, en trop, vide) : refuse");

    /* T16 libelles pour HA et le portail (sched_text.c) */
    char lb[SCHED_LABEL_LEN];
    check(sched_days_text(SCHED_ALL_DAYS, lb, sizeof(lb)) > 0 && !strcmp(lb, "tous les jours"), "T16 tous les jours");
    check(sched_days_text(WEEKDAYS, lb, sizeof(lb)) > 0 && !strcmp(lb, "lun.-ven."), "T16 lun.-ven. (intervalle)");
    check(sched_days_text(0x60, lb, sizeof(lb)) > 0 && !strcmp(lb, "sam., dim."), "T16 deux jours : liste, pas intervalle");
    check(sched_days_text(0x15, lb, sizeof(lb)) > 0 && !strcmp(lb, "lun., mer., ven."), "T16 jours epars");
    check(sched_days_text(0x47, lb, sizeof(lb)) > 0 && !strcmp(lb, "lun.-mer., dim."), "T16 intervalle puis jour seul");
    check(sched_days_text(0, lb, sizeof(lb)) > 0 && !strcmp(lb, "aucun jour"), "T16 aucun jour");
    check(sched_days_text(WEEKDAYS, lb, 5) == -1, "T16 tampon trop petit : -1");
    sched_prog_t lp = prog(WEEKDAYS, 7, 30, SCHED_UP, false);
    strcpy(lp.target, "Chambre Parents");
    check(sched_label(&lp, lb, sizeof(lb)) > 0 && !strcmp(lb, "lun.-ven. 07:30 ouvrir Chambre Parents"), "T16 libelle ouvrir");
    lp = prog(SCHED_ALL_DAYS, 21, 0, SCHED_POS, false); lp.value = 30; strcpy(lp.target, "Salon");
    check(sched_label(&lp, lb, sizeof(lb)) > 0 && !strcmp(lb, "tous les jours 21:00 position 30 % Salon"), "T16 libelle position");
    check(sched_label(&lp, lb, 10) == -1, "T16 libelle trop long pour le tampon : -1, rien de tronque");
    lp.action = SCHED_ACTION_COUNT;
    check(sched_label(&lp, lb, sizeof(lb)) == -1, "T16 action inconnue : -1");
    memset(lp.target, 'x', sizeof(lp.target)); lp.action = SCHED_DOWN; lp.days = SCHED_ALL_DAYS;
    check(sched_label(&lp, lb, sizeof(lb)) > 0 && strlen(lb) < sizeof(lb), "T16 cible sans zero final : bornee, pas de debordement");

    /* T17 commandes ciblees (HA, portail) */
    check(sched_switch_payload("ON", 2) == 1 && sched_switch_payload("OFF", 3) == 0, "T17 ON / OFF");
    check(sched_switch_payload("on", 2) == -1 && sched_switch_payload("ONN", 3) == -1 && sched_switch_payload("1", 1) == -1
          && sched_switch_payload("", 0) == -1 && sched_switch_payload(NULL, 2) == -1 && sched_switch_payload("ON", 1) == -1,
          "T17 tout le reste refuse (casse, longueur, 1, vide)");
    check(sched_program_from_topic("1/set") == 0 && sched_program_from_topic("16/set") == SCHED_MAX - 1, "T17 programme 1 et 16");
    check(sched_program_from_topic("0/set") == -1 && sched_program_from_topic("17/set") == -1 && sched_program_from_topic("01/set") == -1
          && sched_program_from_topic("-1/set") == -1 && sched_program_from_topic("1/state") == -1 && sched_program_from_topic("1") == -1
          && sched_program_from_topic("1/set/x") == -1 && sched_program_from_topic("99999999999/set") == -1 && sched_program_from_topic(NULL) == -1,
          "T17 index hors bornes, zero en tete, signe, autre suffixe : refuse");

    /* T18 reassemblage d'un message MQTT en morceaux (mqtt_rx.c) */
    mqtt_rx_t rx; memset(&rx, 0, sizeof(rx));
    const char *T = "openprofalux/sched/set";
    int tl = (int)strlen(T);
    check(mqtt_rx_feed(&rx, T, tl, "abc", 3, 0, 3, 64) == MQTT_RX_PASS && !rx.buf, "T18 un seul morceau : passe tel quel");
    check(mqtt_rx_feed(&rx, T, tl, "abc", 3, 0, 7, 64) == MQTT_RX_WAIT && mqtt_rx_feed(&rx, NULL, 0, "de", 2, 3, 7, 64) == MQTT_RX_WAIT
          && mqtt_rx_feed(&rx, NULL, 0, "fg", 2, 5, 7, 64) == MQTT_RX_DONE && !strcmp(rx.buf, "abcdefg") && rx.total == 7
          && !strcmp(rx.topic, T), "T18 trois morceaux : message complet, topic du premier");
    mqtt_rx_release(&rx);
    check(!rx.buf && rx.total == 0, "T18 libere");
    check(mqtt_rx_feed(&rx, T, tl, "abc", 3, 0, 100, 64) == MQTT_RX_DROP && mqtt_rx_feed(&rx, NULL, 0, "de", 2, 3, 100, 64) == MQTT_RX_DROP
          && !rx.buf, "T18 trop grand : tous ses morceaux ignores");
    check(mqtt_rx_feed(&rx, NULL, 0, "de", 2, 3, 7, 64) == MQTT_RX_DROP && !rx.buf, "T18 morceau orphelin (sans debut) : ignore");
    check(mqtt_rx_feed(&rx, T, tl, "abc", 3, 0, 7, 64) == MQTT_RX_WAIT && mqtt_rx_feed(&rx, NULL, 0, "fg", 2, 5, 7, 64) == MQTT_RX_DROP
          && !rx.buf, "T18 morceau hors ordre : message abandonne, rien d'invente");
    check(mqtt_rx_feed(&rx, T, tl, "abc", 3, 0, 7, 64) == MQTT_RX_WAIT && mqtt_rx_feed(&rx, NULL, 0, "defgh", 5, 3, 7, 64) == MQTT_RX_DROP
          && !rx.buf, "T18 morceau qui deborde du total : abandonne");
    check(mqtt_rx_feed(&rx, T, tl, "ab", 2, 0, 5, 64) == MQTT_RX_WAIT && mqtt_rx_feed(&rx, T, tl, "xyz", 3, 0, 3, 64) == MQTT_RX_PASS
          && !rx.buf, "T18 un nouveau message entier remplace un reassemblage inacheve");


    /* T19 nouvel essai d'une publication des horaires perdue (sched_text.c) */
    sched_retry_t r = { 0 };
    const uint32_t r0 = 1000;
    check(!sched_retry_due(&r, r0) && !sched_retry_due(&r, UINT32_MAX), "T19 rien d'arme : jamais d'essai");
    sched_retry_failed(&r, r0);
    check(!sched_retry_due(&r, r0 + SCHED_RETRY_FIRST_MS - 1) && sched_retry_due(&r, r0 + SCHED_RETRY_FIRST_MS)
          && !sched_retry_due(&r, r0 + SCHED_RETRY_FIRST_MS + 1), "T19 premier echec : un essai, une fois, SCHED_RETRY_FIRST_MS apres");
    uint32_t r_at = r0 + SCHED_RETRY_FIRST_MS, delay = SCHED_RETRY_FIRST_MS;
    bool doubles = true;
    for (int k = 0; k < 8; k++) {   /* l'essai echoue encore : le delai double, borne */
        sched_retry_failed(&r, r_at);
        delay = delay * 2 > SCHED_RETRY_MAX_MS ? SCHED_RETRY_MAX_MS : delay * 2;
        doubles = doubles && !sched_retry_due(&r, r_at + delay - 1) && sched_retry_due(&r, r_at + delay);
        r_at += delay;
    }
    check(doubles && delay == SCHED_RETRY_MAX_MS, "T19 echecs suivants : delai double jusqu'a SCHED_RETRY_MAX_MS, pas au-dela");
    sched_retry_failed(&r, r_at);
    sched_retry_failed(&r, r_at + 1);   /* un second echec avant l'essai ne le recule pas */
    check(sched_retry_due(&r, r_at + SCHED_RETRY_MAX_MS) , "T19 deux echecs avant l'essai : une seule echeance, la premiere");
    sched_retry_failed(&r, r_at);
    sched_retry_done(&r);
    check(!sched_retry_due(&r, UINT32_MAX - 1), "T19 publication complete : plus rien a retenter");
    sched_retry_failed(&r, r_at);
    check(!sched_retry_due(&r, r_at + SCHED_RETRY_FIRST_MS - 1) && sched_retry_due(&r, r_at + SCHED_RETRY_FIRST_MS),
          "T19 apres une reussite, le delai repart du premier");
    sched_retry_failed(&r, UINT32_MAX - 1000);   /* l'horloge boucle pendant l'attente */
    check(!sched_retry_due(&r, UINT32_MAX) && sched_retry_due(&r, SCHED_RETRY_MAX_MS),
          "T19 horloge qui boucle : l'echeance reste juste");

    /* T20 : graine propre au boitier (issue #176). Le hachage est SipHash-2-4 a l'octet pres ; le decalage depend de
     * la valeur de la graine et de rien d'autre : la meme (une copie) redonne les memes heures, une autre (un seul
     * bit de difference) en donne d'autres. Retirer la graine du hachage fait echouer ce test (temoin de la CI). */
    uint8_t msg[64];
    bool vectors = true;
    for (int k = 0; k < 64; k++) msg[k] = (uint8_t)k;
    for (int k = 0; k < 64; k++)
        if (sched_siphash24(&seed_a, msg, (size_t)k) != SIPHASH_REF[k]) vectors = false;
    check(vectors, "T20 SipHash-2-4 : les 64 vecteurs de reference (messages de 0 a 63 octets)");
    sched_seed_t copy_a = seed_a, zero = { { 0 } };
    int same_a = 0, differ_b = 0, differ_zero = 0, total = 0, seen[2 * 20 + 1] = { 0 };
    for (uint32_t d = J; d < J + 400; d++)
        for (int k = 0; k < SCHED_MAX; k++) {
            int o = sched_offset(&seed_a, d, k, 20);
            same_a += o == sched_offset(&copy_a, d, k, 20);
            differ_b += o != sched_offset(&seed_b, d, k, 20);
            differ_zero += o != sched_offset(&zero, d, k, 20);
            seen[o + 20]++;
            total++;
        }
    check(same_a == total, "T20 meme graine (une copie) : memes decalages sur 400 jours et 16 programmes");
    /* Deux graines independantes tombent sur le meme decalage une fois sur 41 (ecart 20) : plus de 90 % de
     * differences attendus, et la graine nulle n'a rien de particulier. */
    check(differ_b * 10 > total * 9 && differ_zero * 10 > total * 9,
          "T20 graine differente d'un seul bit, ou nulle : decalages differents (plus de 90 % des jours et programmes)");
    bool every = true;
    for (int k = 0; k <= 2 * 20; k++)
        if (seen[k] < total / (2 * 20 + 1) / 2) every = false;   /* environ 156 chacune attendues, la moitie au moins */
    check(every, "T20 toutes les valeurs de -20 a +20 sortent, sans en negliger aucune");
    int differ_idx = 0;
    for (uint32_t d = J; d < J + 400; d++) differ_idx += sched_offset(&seed_a, d, 0, 20) != sched_offset(&seed_a, d, 1, 20);
    check(differ_idx * 10 > 400 * 9, "T20 deux programmes le meme jour : decalages differents (plus de 90 % des jours)");
    sched_prog_t v20 = prog(SCHED_ALL_DAYS, 7, 30, SCHED_UP, true);
    int moved_b = 0;
    for (uint32_t d = J; d < J + 30; d++)
        moved_b += sched_minute_for(&v20, 0, d, &away, &seed_a) != sched_minute_for(&v20, 0, d, &away, &seed_b);
    check(moved_b > 20, "T20 l'heure du jour d'un programme « varier » change avec la graine (plus de 20 jours sur 30)");

    printf(g_fail ? "\n%d test(s) en echec\n" : "\nTout passe\n", g_fail);
    return g_fail ? 1 : 0;
}
