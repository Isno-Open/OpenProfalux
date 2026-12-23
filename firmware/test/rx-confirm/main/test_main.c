/* Banc de test de rx_confirm (confirmation d'une trame par une seconde identique), sur PC.
 * Voir README.md. Rend 0 si tout passe, 1 sinon. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "rx_confirm.h"

/* Trame de reference : 64 bits (code tournant + serial + bouton), puis VLOW et Repeat. */
#define BASE "1010100010111010011110011001010011110100010100110010101000000001"

static int g_fail = 0;

static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

/* Copie de BASE avec le bit i inverse. */
static const char *flip(int i) {
    static char b[67];
    strcpy(b, BASE "00");
    b[i] = b[i] == '1' ? '0' : '1';
    return b;
}

/* Appui suivant de la meme telecommande : code tournant chiffre, ici 16 bits sur 32 changes. */
static const char *next_hop(void) {
    static char b[67];
    strcpy(b, BASE "00");
    for (int i = 0; i < 32; i += 2) b[i] = b[i] == '1' ? '0' : '1';
    return b;
}

int main(void) {
    rx_confirm_t c;
    printf("Banc rx_confirm\n");

    /* T0 : une trame seule ne suffit pas, la seconde identique confirme. */
    rx_confirm_reset(&c);
    check(!rx_confirm_push(&c, BASE "00", 66, 0), "T0 1re trame : non confirmee");
    check(rx_confirm_push(&c, BASE "01", 66, 125000), "T0 2e trame (Repeat a 1) : confirmee");
    check(strcmp(c.full, BASE "01") == 0, "T0 trame complete de 66 bits disponible");
    check(rx_confirm_push(&c, BASE "01", 66, 250000), "T0 3e trame : confirmee aussi");

    /* T1 : un bit faux dans les 64 premiers -> pas de confirmation (fantome). */
    rx_confirm_reset(&c);
    rx_confirm_push(&c, BASE "00", 66, 0);
    check(!rx_confirm_push(&c, flip(40), 66, 125000), "T1 bit faux dans le serial : refusee");
    check(!rx_confirm_push(&c, BASE "01", 66, 250000), "T1 la trame suivante ne confirme pas le fantome");
    check(rx_confirm_push(&c, BASE "01", 66, 375000), "T1 puis deux bonnes trames : confirmee");

    /* T2 : VLOW et Repeat (bits 64, 65) ignores. */
    rx_confirm_reset(&c);
    rx_confirm_push(&c, BASE "10", 66, 0);
    check(rx_confirm_push(&c, BASE "01", 66, 125000), "T2 VLOW et Repeat differents : confirmee");

    /* T3 : fenetre ADAPTATIVE. Reception dense = confirmation rapide (weak=false). Reception
     * clairsemee = confirmation lente jusqu'a RXC_WINDOW_MAX_US (weak=true). Au-dela, nouvel appui. */
    rx_confirm_reset(&c);
    rx_confirm_push(&c, BASE "00", 66, 0);
    check(rx_confirm_push(&c, BASE "01", 66, 125000), "T3 repeat rapide : confirmee");
    check(!c.weak, "T3 repeat rapide : mode normal (weak faux)");

    rx_confirm_reset(&c);
    rx_confirm_push(&c, BASE "00", 66, 0);
    check(rx_confirm_push(&c, BASE "01", 66, RXC_WINDOW_US + 1), "T3 repeat lent : confirmee (reception faible)");
    check(c.weak, "T3 repeat lent : mode reception faible (weak vrai)");

    rx_confirm_reset(&c);
    rx_confirm_push(&c, BASE "00", 66, 0);
    check(!rx_confirm_push(&c, BASE "01", 66, RXC_WINDOW_MAX_US + 1), "T3 au-dela du plafond : nouvel appui, non confirmee");

    /* T3bis : la securite de #39 tient avec la fenetre longue. Une trame isolee, puis une trame
     * DIFFERENTE une seconde plus tard, ne confirment jamais : pas de fantome, pas d'apprentissage
     * corrompu. Il faut toujours DEUX trames identiques. */
    rx_confirm_reset(&c);
    check(!rx_confirm_push(&c, BASE "00", 66, 0), "T3bis trame isolee : non confirmee");
    check(!rx_confirm_push(&c, flip(40), 66, 1000000), "T3bis trame differente 1 s apres : non confirmee");
    check(!c.weak, "T3bis non confirmee : weak faux");

    /* T4 : trames coupees. Moins de 64 bits : ignoree. 64 bits : confirme, mais pas de
     * trame complete tant qu'aucune des deux n'a 66 bits. */
    rx_confirm_reset(&c);
    check(!rx_confirm_push(&c, BASE, 60, 0), "T4 60 bits : ignoree");
    check(c.last[0] == 0, "T4 60 bits : etat inchange");
    rx_confirm_push(&c, BASE, 64, 0);
    check(rx_confirm_push(&c, BASE, 64, 125000), "T4 deux trames de 64 bits : confirmee");
    check(c.full[0] == 0, "T4 aucune trame de 66 bits : full vide");
    check(rx_confirm_push(&c, BASE "01", 66, 250000) && strcmp(c.full, BASE "01") == 0,
          "T4 une 3e trame complete remplit full");

    /* T5 : la 1re trame est complete, la 2e coupee : full garde la 1re. */
    rx_confirm_reset(&c);
    rx_confirm_push(&c, BASE "00", 66, 0);
    check(rx_confirm_push(&c, BASE, 64, 125000) && strcmp(c.full, BASE "00") == 0,
          "T5 1re complete, 2e coupee : full = la 1re");

    /* T6 : un autre bouton (autre code tournant) remet la serie a zero. */
    rx_confirm_reset(&c);
    rx_confirm_push(&c, BASE "00", 66, 0);
    rx_confirm_push(&c, BASE "01", 66, 125000);
    check(!rx_confirm_push(&c, flip(3), 66, 250000), "T6 autre code tournant : non confirmee");
    check(c.full[0] == 0, "T6 full remis a zero");

    {   /* Code fixe (CAME, 12 bits) : deux appuis a 1 s d'ecart sont deux series avec la fenetre courte,
         * une seule avec la fenetre des codes tournants (revue Codex de la PR #200). */
        const char *code = "100111100110";
        rx_confirm_t a; rx_confirm_reset(&a);
        rx_confirm_push_window(&a, code, 12, 12, 12, RXC_WINDOW_US, 100000);
        bool c1 = rx_confirm_push_window(&a, code, 12, 12, 12, RXC_WINDOW_US, 130000);
        uint32_t s1 = a.series;
        rx_confirm_push_window(&a, code, 12, 12, 12, RXC_WINDOW_US, 1100000);
        bool c2 = rx_confirm_push_window(&a, code, 12, 12, 12, RXC_WINDOW_US, 1130000);
        bool sep = c1 && c2 && a.series == s1 + 1;
        rx_confirm_t b; rx_confirm_reset(&b);
        rx_confirm_push_window(&b, code, 12, 12, 12, RXC_WINDOW_MAX_US, 100000);
        rx_confirm_push_window(&b, code, 12, 12, 12, RXC_WINDOW_MAX_US, 130000);
        uint32_t t1 = b.series;
        rx_confirm_push_window(&b, code, 12, 12, 12, RXC_WINDOW_MAX_US, 1100000);
        bool same = b.series == t1;   /* temoin : la fenetre longue les confond */
        printf(sep && same ? "  ok   code fixe : deux appuis a 1 s font deux series (fenetre courte), une seule en fenetre longue\n"
                           : "  FAIL code fixe : appuis a 1 s mal separes\n");
        if (!(sep && same)) g_fail++;
    }
    printf(g_fail ? "\n%d test(s) en echec\n" : "\nTout passe\n", g_fail);
    /* T7 : regle de la trame isolee (murales Eveno, #195). */
    char two[67], none[67], odd[67];
    strcpy(two, BASE "00");  two[61] = '1';                     /* deux bits de bouton */
    strcpy(none, BASE "00"); none[63] = '0';                    /* aucun bit de bouton */
    strcpy(odd, BASE "00");  odd[62] = 'x';                     /* caractere hors '0'/'1' */
    check(rx_confirm_single(BASE "00", 66, true), "T7 66 bits, connue, bouton simple : acceptee");
    check(!rx_confirm_single(BASE "00", 66, false), "T7 telecommande inconnue : refusee");
    check(!rx_confirm_single(BASE, 64, true), "T7 64 bits seulement : refusee");
    check(!rx_confirm_single(two, 66, true), "T7 deux bits de bouton : refusee");
    check(!rx_confirm_single(none, 66, true), "T7 aucun bit de bouton : refusee");
    check(!rx_confirm_single(odd, 66, true), "T7 caractere invalide dans le bouton : refusee");
    check(!rx_confirm_single(NULL, 66, true), "T7 NULL : refusee");

    /* T8 : decision de la tache d'ecoute (rx_accept), appelee a chaque fenetre. */
    rx_lone_t lone;
    char out[RXC_FULL_BITS + 1];
    int8_t out_rssi = 0;
    unsigned v;

    /* T8a : murale Eveno, une trame, rien ensuite : livree apres RXC_LONE_HOLD_US, une fois. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    v = rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    check(v == RXA_NONE, "T8a trame isolee connue : en attente, pas livree tout de suite");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_LONE_HOLD_US - 1, out, &out_rssi);
    check(v == RXA_NONE, "T8a juste avant RXC_LONE_HOLD_US : toujours en attente");
    out[0] = 0; out_rssi = 0;
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, BASE "00") == 0 && out_rssi == -90,
          "T8a restee seule : livree avec ses 66 bits et son RSSI");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 2 * RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8a livree une seule fois");

    /* T8b : telecommande qui repete (Profalux) : la paire confirme, jamais de livraison isolee. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    v = rx_accept(&c, &lone, BASE "00", 66, -70, true, 0, out, &out_rssi);
    check(v == RXA_NONE, "T8b 1re trame : en attente de la 2e, comme avant");
    v = rx_accept(&c, &lone, BASE "01", 66, -70, true, 125000, out, &out_rssi);
    check(v == RXA_CONFIRMED, "T8b 2e trame identique : confirmee par la paire (#39)");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 125000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8b apres la paire : aucune livraison isolee en plus");

    /* T8c : 1re trame abimee (code tournant), puis les bonnes : l'abimee n'est jamais livree. */
    char hurt[67]; strcpy(hurt, flip(5));
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    bool hurt_out = false;
    v = rx_accept(&c, &lone, hurt, 66, -70, true, 0, out, &out_rssi);
    hurt_out |= v != RXA_NONE;
    v = rx_accept(&c, &lone, BASE "00", 66, -70, true, 125000, out, &out_rssi);
    hurt_out |= v != RXA_NONE;
    v = rx_accept(&c, &lone, BASE "01", 66, -70, true, 250000, out, &out_rssi);
    check(v == RXA_CONFIRMED, "T8c les bonnes trames confirment, comme avant");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 250000 + RXC_LONE_HOLD_US, out, &out_rssi);
    hurt_out |= v != RXA_NONE;
    check(!hurt_out, "T8c trame abimee suivie de la meme telecommande : jamais livree");

    /* T8d : telecommande inconnue : jamais de livraison isolee (#39 entiere). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    v = rx_accept(&c, &lone, BASE "00", 66, -70, false, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8d telecommande inconnue : trame isolee jamais livree");

    /* T8e : une autre telecommande parle : chacune a son attente, qui court jusqu'a son echeance
     * (revue Codex de la PR #196) ; les deux sont livrees, une par appel. */
    char other[67]; strcpy(other, flip(40));
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, other, 66, -80, true, 100000, out, &out_rssi);
    check(v == RXA_NONE, "T8e autre telecommande : la 1re n'est pas livree avant son echeance");
    out[0] = 0;
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, BASE "00") == 0 && out_rssi == -90, "T8e la 1re, restee seule, livree a son echeance");
    out[0] = 0;
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 100000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, other) == 0 && out_rssi == -80, "T8e puis la 2e, restee seule a son tour");
    /* Deux attentes echues ensemble : une par appel, aucune perdue. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    rx_accept(&c, &lone, other, 66, -80, true, 100000, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 1000000, out, &out_rssi);
    unsigned v2 = rx_accept(&c, &lone, NULL, -1, 0, false, 1000001, out, &out_rssi);
    unsigned v3 = rx_accept(&c, &lone, NULL, -1, 0, false, 1000002, out, &out_rssi);
    check(v == RXA_LONE && v2 == RXA_LONE && v3 == RXA_NONE, "T8e deux attentes echues ensemble : livrees l'une apres l'autre");

    /* T8l : murale A recue avec un bit de code tournant faux, puis B, puis la bonne repetition de A :
     * la copie abimee de A n'est jamais livree (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    char a_hurt[67]; strcpy(a_hurt, flip(9));
    rx_accept(&c, &lone, a_hurt, 66, -90, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, other, 66, -80, true, 150000, out, &out_rssi);
    check(v == RXA_NONE, "T8l B parle : A abimee n'est pas livree pour autant");
    v = rx_accept(&c, &lone, BASE "00", 66, -90, true, 250000, out, &out_rssi);
    check(v == RXA_NONE, "T8l bonne repetition de A : rien de livre tout de suite");
    bool a_hurt_out = false;
    for (int64_t t = 300000; t <= 300000 + 3 * RXC_LONE_HOLD_US; t += 100000) {
        out[0] = 0;
        if (rx_accept(&c, &lone, NULL, -1, 0, false, t, out, &out_rssi) == RXA_LONE && strcmp(out, a_hurt) == 0) a_hurt_out = true;
    }
    check(!a_hurt_out, "T8l la copie abimee de A n'est jamais livree");

    /* T8m : la carte emet (un STOP depuis HA) pendant qu'un appui attend : l'appui, plus ancien que
     * l'ordre, est abandonne (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    rx_lone_drop_held(&lone);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8m appui anterieur a un ordre de la carte : jamais livre");
    rx_accept(&c, &lone, next_hop(), 66, -90, true, 2 * RXC_LONE_HOLD_US, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 3 * RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, next_hop()) == 0, "T8m un appui suivant, apres l'ordre, est livre");

    /* T8n : 1re trame coupee a 64 bits, puis la repetition complete avec un bit de code tournant
     * faux : la repetition n'est pas livree seule (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    v = rx_accept(&c, &lone, BASE, 64, -90, true, 0, out, &out_rssi);
    check(v == RXA_NONE, "T8n trame de 64 bits : rien");
    v = rx_accept(&c, &lone, flip(11), 66, -90, true, 125000, out, &out_rssi);
    check(v == RXA_NONE, "T8n repetition complete abimee : rien tout de suite");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 125000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8n la repetition abimee n'est jamais livree seule");
    /* La repetition complete et intacte confirme la paire, comme avant. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE, 64, -90, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, BASE "01", 66, -90, true, 125000, out, &out_rssi);
    check(v == RXA_CONFIRMED, "T8n repetition complete intacte : confirmee par la paire");

    /* T8o : A attend, B repete toutes les 125 ms pendant 5 s : A est livree a son echeance, en meme
     * temps qu'une confirmation de B, et pas perdue (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    int a_out = 0, b_conf = 0;
    for (int64_t t = 100000; t <= 5000000; t += 125000) {
        out[0] = 0;
        unsigned vv = rx_accept(&c, &lone, other, 66, -80, true, t, out, &out_rssi);
        if ((vv & RXA_LONE) && strcmp(out, BASE "00") == 0) a_out++;
        if (vv & RXA_CONFIRMED) b_conf++;
    }
    check(a_out == 1 && b_conf > 30, "T8o A livree une fois pendant que B repete, et B confirme toujours");

    /* T8p : appui livre SEUL, puis sa repetition abimee (code tournant) arrive tard : une copie, jamais
     * un appui de plus (revue Codex de la PR #196). Un vrai nouvel appui, lui, passe. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -95, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 500000, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, BASE "00") == 0, "T8p l'appui reste seul est livre");
    rx_accept(&c, &lone, flip(4), 66, -97, true, 625000, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 625000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8p sa copie abimee tardive n'est jamais livree");
    rx_accept(&c, &lone, next_hop(), 66, -95, true, 1500000, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 1500000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, next_hop()) == 0, "T8p un vrai nouvel appui est livre");

    /* T8q : deux telecommandes du meme volet, attentes echues au meme appel : l'ordre des APPUIS, pas des
     * cases (revue Codex de la PR #196). A occupe deja la case 0 ; B descend, puis A fait STOP. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    rx_accept(&c, &lone, BASE "01", 66, -90, true, 125000, out, &out_rssi);        /* A connue, case 0 */
    rx_accept(&c, &lone, other, 66, -80, true, 5000000, out, &out_rssi);            /* B, l'appui le plus ancien */
    rx_accept(&c, &lone, next_hop(), 66, -90, true, 5100000, out, &out_rssi);       /* A, juste apres */
    out[0] = 0;
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 5500000, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, other) == 0, "T8q B, appuye le premier, livre le premier");
    check(rx_lone_next(&lone, out, &out_rssi) && strcmp(out, next_hop()) == 0 && out_rssi == -90, "T8q puis A, au meme appel");
    check(!rx_lone_next(&lone, out, &out_rssi), "T8q puis plus rien");
    /* La case de A se libere par A elle-meme (appui suivant) : B, plus ancien, passe quand meme avant. */
    char third[67]; strcpy(third, flip(2)); for (int i = 1; i < 32; i += 3) third[i] = third[i] == '1' ? '0' : '1';
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, other, 66, -80, true, 0, out, &out_rssi);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 100000, out, &out_rssi);
    out[0] = 0;
    v = rx_accept(&c, &lone, third, 66, -90, true, 450000, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, other) == 0, "T8q appui suivant de A : B, plus ancien, d'abord");
    check(rx_lone_next(&lone, out, &out_rssi) && strcmp(out, BASE "00") == 0, "T8q puis le premier appui de A");
    /* Un ordre de la carte abandonne aussi ce qui attend dans la file. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    rx_accept(&c, &lone, other, 66, -80, true, 1000, out, &out_rssi);
    rx_accept(&c, &lone, NULL, -1, 0, false, 400000, out, &out_rssi);
    rx_lone_drop_held(&lone);
    check(!rx_lone_next(&lone, out, &out_rssi), "T8q ordre de la carte : la file est videe");

    /* T8r : 1re trame abimee, fenetre vide avant l'echeance, puis la repetition intacte apres elle : la
     * trame abimee n'est jamais livree (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, flip(9), 66, -95, true, 0, out, &out_rssi);
    rx_accept(&c, &lone, NULL, -1, 0, false, 250000, out, &out_rssi);
    v = rx_accept(&c, &lone, BASE "00", 66, -95, true, 400000, out, &out_rssi);
    check(v == RXA_NONE, "T8r repetition intacte apres l'echeance : la trame abimee n'est pas livree");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 400000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8r ni plus tard");
    v = rx_accept(&c, &lone, next_hop(), 66, -95, true, 1500000, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 1500000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, next_hop()) == 0, "T8r l'appui suivant est livre");

    /* T8s : A monte (murale, trame isolee a 0), B arrete (paire a 100/225 ms). B est livre d'abord, A
     * ensuite : le suivi garde l'arret, l'appui le plus recent (revue Codex de la PR #196). */
    int64_t applied = 0;
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    const int64_t t0 = 10000000;
    rx_accept(&c, &lone, BASE "00", 66, -90, true, t0, out, &out_rssi);
    rx_accept(&c, &lone, other, 66, -80, true, t0 + 100000, out, &out_rssi);
    v = rx_accept(&c, &lone, other, 66, -80, true, t0 + 225000, out, &out_rssi);
    check(v == RXA_CONFIRMED && lone.confirmed_us == t0 + 100000, "T8s B confirme, date de sa 1re trame");
    check(rx_press_newer(&applied, lone.confirmed_us), "T8s le STOP de B s'applique");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, t0 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && lone.lone_us == t0, "T8s A livre ensuite, date de sa reception");
    check(!rx_press_newer(&applied, lone.lone_us) && applied == t0 + 100000, "T8s A, plus ancien, ne relance pas le suivi");
    /* B tient son bouton, A appuie au milieu : l'appui de A est le plus recent, il s'applique, et la
     * rafale de B qui continue ne le defait pas. */
    rx_confirm_reset(&c); rx_lone_reset(&lone); applied = 0;
    rx_accept(&c, &lone, other, 66, -80, true, t0, out, &out_rssi);
    rx_accept(&c, &lone, other, 66, -80, true, t0 + 125000, out, &out_rssi);
    check(rx_press_newer(&applied, lone.confirmed_us) && applied == t0, "T8s B tenu : applique");
    rx_accept(&c, &lone, BASE "00", 66, -90, true, t0 + 200000, out, &out_rssi);
    rx_accept(&c, &lone, other, 66, -80, true, t0 + 250000, out, &out_rssi);
    v = rx_accept(&c, &lone, other, 66, -80, true, t0 + 375000, out, &out_rssi);
    check(v == RXA_CONFIRMED && lone.confirmed_us == t0, "T8s la rafale de B garde la date de son appui");
    check(rx_press_newer(&applied, lone.confirmed_us), "T8s une repetition n'est pas un appui plus ancien");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, t0 + 200000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && rx_press_newer(&applied, lone.lone_us), "T8s A, appuye pendant la rafale de B, s'applique");
    v = rx_accept(&c, &lone, other, 66, -80, true, t0 + 510000, out, &out_rssi);
    check(v == RXA_CONFIRMED && !rx_press_newer(&applied, lone.confirmed_us), "T8s la suite de la rafale de B ne defait pas A");

    /* T8t : un appui confirme, puis, plus tard, un autre dont la 1re trame est abimee et les deux
     * suivantes intactes : il porte SA date, pas celle du precedent (revue Codex de la PR #214). */
    char press2_hurt[67]; strcpy(press2_hurt, next_hop()); press2_hurt[5] = press2_hurt[5] == '1' ? '0' : '1';
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -80, true, t0, out, &out_rssi);
    v = rx_accept(&c, &lone, BASE "01", 66, -80, true, t0 + 125000, out, &out_rssi);
    check(v == RXA_CONFIRMED && lone.confirmed_us == t0, "T8t 1er appui, sa date");
    rx_accept(&c, &lone, press2_hurt, 66, -80, true, t0 + 11000000, out, &out_rssi);
    rx_accept(&c, &lone, next_hop(), 66, -80, true, t0 + 11125000, out, &out_rssi);
    v = rx_accept(&c, &lone, next_hop(), 66, -80, true, t0 + 11250000, out, &out_rssi);
    check(v == RXA_CONFIRMED && lone.confirmed_us == t0 + 11125000, "T8t 2e appui a 1re trame abimee : sa date a lui");

    /* T8f : trame isolee incomplete ou a deux boutons : jamais livree. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE, 64, -90, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8f 64 bits seulement : jamais livree seule");
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, two, 66, -90, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8f deux bits de bouton : jamais livree seule");

    /* T8g : ecoute en pause longtemps : la trame en attente est oubliee, pas livree en retard. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -90, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_WINDOW_MAX_US + 1, out, &out_rssi);
    check(v == RXA_NONE, "T8g trame trop vieille : oubliee");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, RXC_WINDOW_MAX_US + 2, out, &out_rssi);
    check(v == RXA_NONE, "T8g et pas livree plus tard");

    /* T8h : paire confirmee puis 3e copie abimee (murale Eveno, trois trames pour un appui) :
     * suite de la rafale, jamais livree. Un vrai nouvel appui, plus tard, l'est. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -82, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, BASE "01", 66, -82, true, 105000, out, &out_rssi);
    check(v == RXA_CONFIRMED, "T8h la paire confirme");
    char hurt6[67];   /* 3e copie tres abimee : 6 bits du code tournant, au-dela d'une copie tardive */
    strcpy(hurt6, BASE "00");
    for (int i = 1; i < 12; i += 2) hurt6[i] = hurt6[i] == '1' ? '0' : '1';
    v = rx_accept(&c, &lone, hurt6, 66, -88, true, 192000, out, &out_rssi);
    check(v == RXA_NONE, "T8h 3e copie abimee : rien tout de suite");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 192000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8h 3e copie abimee : jamais livree");
    v = rx_accept(&c, &lone, next_hop(), 66, -88, true, 192000 + 2 * RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8h appui suivant, apres une pause : en attente");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 192000 + 3 * RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, next_hop()) == 0, "T8h appui suivant reste seul : livre");

    /* T8i : seulement deux trames d'une telecommande connue, la 2e abimee (code tournant) : aucune
     * des deux n'est livree, comme avant #195 (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    v = rx_accept(&c, &lone, BASE "00", 66, -82, true, 0, out, &out_rssi);
    check(v == RXA_NONE, "T8i 1re trame : en attente");
    v = rx_accept(&c, &lone, flip(7), 66, -84, true, 125000, out, &out_rssi);
    check(v == RXA_NONE, "T8i 2e trame differente : rien tout de suite");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 125000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8i la 2e trame n'est pas livree seule (pas de code tournant faux)");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 125000 + 2 * RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8i ni plus tard");

    /* T8j : echeance passee pendant la fenetre d'ecoute (fenetres de 250 ms) : un appui A reste
     * seul, une fenetre vide a 250 ms le garde, l'appui B de la meme murale arrive a 400 ms. A est
     * livre avant B, puis B a son tour (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    char press_b[67];
    strcpy(press_b, next_hop());   /* autre appui : autre code tournant, autre bouton, meme serial */
    press_b[61] = press_b[61] == '1' ? '0' : '1'; press_b[63] = press_b[63] == '1' ? '0' : '1';   /* 0001 -> 0100 */
    rx_accept(&c, &lone, BASE "00", 66, -81, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 250000, out, &out_rssi);
    check(v == RXA_NONE, "T8j fenetre vide avant l'echeance : toujours en attente");
    out[0] = 0; out_rssi = 0;
    v = rx_accept(&c, &lone, press_b, 66, -86, true, 400000, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, BASE "00") == 0 && out_rssi == -81,
          "T8j appui B apres l'echeance : A est livre, pas efface");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 400000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, press_b) == 0, "T8j puis B, reste seul a son tour");
    /* Avant l'echeance, une autre trame de la meme murale reste une rafale (T8c, T8i). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -81, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, press_b, 66, -86, true, RXC_LONE_HOLD_US - 1, out, &out_rssi);
    check(v == RXA_NONE, "T8j juste avant l'echeance : rien n'est livre");
    /* Repetition identique arrivee apres l'echeance (signal faible) : un seul appui, par la paire. */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -81, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, BASE "01", 66, -83, true, 400000, out, &out_rssi);
    check(v == RXA_CONFIRMED, "T8j repetition identique tardive : confirmee par la paire");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 400000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8j et pas livree une 2e fois seule");

    /* T8k : reception clairsemee : paire a 0/125 ms, repetitions perdues, copie abimee (code
     * tournant, 2 bits) a 625 ms : jamais livree. Un vrai nouvel appui (code tournant tout autre)
     * a 1,5 s l'est (revue Codex de la PR #196). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -95, true, 0, out, &out_rssi);
    v = rx_accept(&c, &lone, BASE "01", 66, -95, true, 125000, out, &out_rssi);
    check(v == RXA_CONFIRMED, "T8k la paire confirme");
    char late[67];
    strcpy(late, flip(4)); late[20] = late[20] == '1' ? '0' : '1';
    v = rx_accept(&c, &lone, late, 66, -97, true, 625000, out, &out_rssi);
    check(v == RXA_NONE, "T8k copie abimee tardive : rien tout de suite");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 625000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_NONE, "T8k copie abimee tardive : jamais livree");
    char next_press[67];
    strcpy(next_press, next_hop());
    v = rx_accept(&c, &lone, next_press, 66, -95, true, 1500000, out, &out_rssi);
    check(v == RXA_NONE, "T8k nouvel appui : en attente");
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 1500000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE && strcmp(out, next_press) == 0, "T8k nouvel appui reste seul : livre");
    /* A la limite : 5 bits differents, ce n'est plus une copie (seuil RXC_COPY_MAX_FLIPS). */
    rx_confirm_reset(&c); rx_lone_reset(&lone);
    rx_accept(&c, &lone, BASE "00", 66, -95, true, 0, out, &out_rssi);
    rx_accept(&c, &lone, BASE "00", 66, -95, true, 125000, out, &out_rssi);
    strcpy(late, BASE "00");
    for (int i = 0; i < 5; i++) late[3 * i] = late[3 * i] == '1' ? '0' : '1';
    rx_accept(&c, &lone, late, 66, -95, true, 625000, out, &out_rssi);
    v = rx_accept(&c, &lone, NULL, -1, 0, false, 625000 + RXC_LONE_HOLD_US, out, &out_rssi);
    check(v == RXA_LONE, "T8k 5 bits differents du code tournant : un appui, livre");

    return g_fail ? 1 : 0;
}
