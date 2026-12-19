/* Banc de la LED d'etat (status_led.c), compile tel quel sur l'hote. Voir ../README.md.
 *
 * La carte de reference est la Super v1.1 : LED RGB a anode commune (allumee a l'etat BAS),
 * luminosites declarees rouge 8, vert 0, bleu 3 (boards/isno-super.json). Le banc les lit dans
 * board_pins.h, engendre depuis cette declaration par tools/gen_board.py : aucune valeur de la
 * carte n'est recopiee ici. Rend 1 au premier echec. */
#include <stdio.h>
#include <stdlib.h>

#include "status_led.h"
#include "button_hold.h"
#include "board_pins.h"

static int s_fail;
#define CHECK(name, cond) do { if (cond) printf("ok   %s\n", name); \
                               else { printf("FAIL %s\n", name); s_fail = 1; } } while (0)

#define FULL (1u << 13)   /* le plein de LEDC en 13 bits, comme status_led_target.c */

static const unsigned PCT[STATUS_LED_CH_COUNT] = {
    [STATUS_LED_CH_RED] = LED_BRIGHTNESS_RED_PCT,
    [STATUS_LED_CH_GREEN] = LED_BRIGHTNESS_GREEN_PCT,
    [STATUS_LED_CH_BLUE] = LED_BRIGHTNESS_BLUE_PCT,
};

/* La couleur montree, canal par canal, sur la carte declaree. */
static uint32_t duty(status_led_color_t c, status_led_channel_t ch)
{
    return status_led_channel_duty(c, ch, PCT[ch], LED_ACTIVE_HIGH != 0, FULL);
}

/* Le canal brille-t-il, quelle que soit la polarite declaree ? */
static int lit(status_led_color_t c, status_led_channel_t ch)
{
    uint32_t off = status_led_duty(false, PCT[ch], LED_ACTIVE_HIGH != 0, FULL);
    return duty(c, ch) != off;
}

int main(void)
{
    /* T0 : la carte du banc est bien une LED RGB a anode commune, sinon le banc ne prouve rien. */
    CHECK("T0 carte de reference : LED RGB discrete, active basse",
          LED_RGB_KIND == STATUS_LED_KIND_RGB_DISCRETE && LED_ACTIVE_HIGH == 0
          && LED_PIN_RED >= 0 && LED_PIN_GREEN >= 0 && LED_PIN_BLUE >= 0);

    /* T1 : chaque lien donne son etat, et quatre liens donnent quatre etats (pas d'etat fige). */
    CHECK("T1 lien non configure -> magenta fixe",
          status_led_derive(STATUS_LINK_UNCONFIGURED, STATUS_RETURN_NONE) == STATUS_WIFI_UNCONFIGURED);
    CHECK("T1 point d'acces leve -> etat point d'acces",
          status_led_derive(STATUS_LINK_SETUP_AP, STATUS_RETURN_NONE) == STATUS_WIFI_SETUP_AP);
    CHECK("T1 connexion en cours -> etat connexion",
          status_led_derive(STATUS_LINK_CONNECTING, STATUS_RETURN_NONE) == STATUS_WIFI_CONNECTING);
    CHECK("T1 connecte -> etat connecte",
          status_led_derive(STATUS_LINK_CONNECTED, STATUS_RETURN_NONE) == STATUS_WIFI_CONNECTED);

    /* T2 : LA table, conforme au code couleur du launcher, plus le point d'acces. */
    status_led_look_t u = status_led_look(STATUS_WIFI_UNCONFIGURED);
    status_led_look_t a = status_led_look(STATUS_WIFI_SETUP_AP);
    status_led_look_t k = status_led_look(STATUS_WIFI_CONNECTING);
    status_led_look_t c = status_led_look(STATUS_WIFI_CONNECTED);
    CHECK("T2 non configure : magenta fixe", u.color == STATUS_LED_COLOR_MAGENTA && u.rhythm == STATUS_LED_STEADY);
    CHECK("T2 point d'acces : magenta clignotant", a.color == STATUS_LED_COLOR_MAGENTA && a.rhythm == STATUS_LED_BLINK);
    CHECK("T2 connexion : bleu clignotant", k.color == STATUS_LED_COLOR_BLUE && k.rhythm == STATUS_LED_BLINK);
    CHECK("T2 connecte : bleu fixe", c.color == STATUS_LED_COLOR_BLUE && c.rhythm == STATUS_LED_STEADY);
    status_led_look_t x = status_led_look(STATUS_COUNT);
    CHECK("T2 etat hors table : eteinte", x.color == STATUS_LED_COLOR_OFF && x.rhythm == STATUS_LED_STEADY);

    /* T3 : un changement de lien change ce que montre la LED (la sortie suit l'entree). */
    {
        int distinct = 1;
        status_led_link_t links[] = { STATUS_LINK_UNCONFIGURED, STATUS_LINK_SETUP_AP,
                                      STATUS_LINK_CONNECTING, STATUS_LINK_CONNECTED };
        for (unsigned i = 0; i < 4; i++)
            for (unsigned j = i + 1; j < 4; j++) {
                status_led_look_t li = status_led_look(status_led_derive(links[i], STATUS_RETURN_NONE));
                status_led_look_t lj = status_led_look(status_led_derive(links[j], STATUS_RETURN_NONE));
                if (li.color == lj.color && li.rhythm == lj.rhythm) distinct = 0;
            }
        CHECK("T3 quatre liens, quatre apparences", distinct);
    }

    /* T4 : composition des couleurs. Le vert ne s'allume jamais, le rouge jamais seul. */
    CHECK("T4 magenta = rouge + bleu",
          status_led_color_has(STATUS_LED_COLOR_MAGENTA, STATUS_LED_CH_RED)
          && status_led_color_has(STATUS_LED_COLOR_MAGENTA, STATUS_LED_CH_BLUE)
          && !status_led_color_has(STATUS_LED_COLOR_MAGENTA, STATUS_LED_CH_GREEN));
    CHECK("T4 bleu = bleu seul",
          status_led_color_has(STATUS_LED_COLOR_BLUE, STATUS_LED_CH_BLUE)
          && !status_led_color_has(STATUS_LED_COLOR_BLUE, STATUS_LED_CH_RED)
          && !status_led_color_has(STATUS_LED_COLOR_BLUE, STATUS_LED_CH_GREEN));
    {
        int any = 0;
        for (int ch = 0; ch < STATUS_LED_CH_COUNT; ch++)
            any |= status_led_color_has(STATUS_LED_COLOR_OFF, (status_led_channel_t)ch);
        CHECK("T4 eteinte = aucun canal", !any);
    }

    /* T5 : le rythme. Fixe ne s'eteint jamais ; clignotant alterne toutes les 500 ms. */
    {
        int steady_ok = 1, blink_ok = 1;
        for (uint32_t t = 0; t < 4000; t += 50) {
            if (status_led_color_at(c, t) != STATUS_LED_COLOR_BLUE) steady_ok = 0;
            status_led_color_t want = ((t / STATUS_LED_BLINK_HALF_MS) % 2) ? STATUS_LED_COLOR_OFF : STATUS_LED_COLOR_BLUE;
            if (status_led_color_at(k, t) != want) blink_ok = 0;
        }
        CHECK("T5 fixe reste allume", steady_ok);
        CHECK("T5 clignotant : 500 ms allume, 500 ms eteint", blink_ok);
        CHECK("T5 magenta clignotant s'eteint dans sa phase eteinte",
              status_led_color_at(a, 0) == STATUS_LED_COLOR_MAGENTA
              && status_led_color_at(a, STATUS_LED_BLINK_HALF_MS) == STATUS_LED_COLOR_OFF);
    }

    /* T6 : polarite. Anode commune : eteinte = broche haute en permanence (le plein), allumee =
     * basse pendant la luminosite declaree. */
    CHECK("T6 active basse, eteinte : broche toujours haute", status_led_duty(false, 8, false, FULL) == FULL);
    CHECK("T6 active basse, 8 % : haute 92 % du temps", status_led_duty(true, 8, false, FULL) == FULL - 655);
    CHECK("T6 active haute, eteinte : broche toujours basse", status_led_duty(false, 8, true, FULL) == 0);
    CHECK("T6 active haute, 8 %", status_led_duty(true, 8, true, FULL) == 655);
    CHECK("T6 luminosite bornee a 100 %", status_led_duty(true, 250, true, FULL) == FULL);
    CHECK("T6 luminosite 0 : eteinte meme allumee", status_led_duty(true, 0, false, FULL) == FULL);

    /* T7 : la carte declaree, couleur par couleur. Le rouge s'eteint vraiment (GPIO47 tenu haut,
     * contre R92), et chaque couleur allume ses canaux et eux seuls. */
    CHECK("T7 eteinte : les trois canaux eteints",
          !lit(STATUS_LED_COLOR_OFF, STATUS_LED_CH_RED) && !lit(STATUS_LED_COLOR_OFF, STATUS_LED_CH_GREEN)
          && !lit(STATUS_LED_COLOR_OFF, STATUS_LED_CH_BLUE));
    CHECK("T7 eteinte sur anode commune : broches hautes (le rouge de R92 s'eteint)",
          duty(STATUS_LED_COLOR_OFF, STATUS_LED_CH_RED) == FULL && duty(STATUS_LED_COLOR_OFF, STATUS_LED_CH_BLUE) == FULL);
    CHECK("T7 magenta : rouge et bleu allumes, vert eteint",
          lit(STATUS_LED_COLOR_MAGENTA, STATUS_LED_CH_RED) && lit(STATUS_LED_COLOR_MAGENTA, STATUS_LED_CH_BLUE)
          && !lit(STATUS_LED_COLOR_MAGENTA, STATUS_LED_CH_GREEN));
    CHECK("T7 bleu : bleu seul allume",
          lit(STATUS_LED_COLOR_BLUE, STATUS_LED_CH_BLUE) && !lit(STATUS_LED_COLOR_BLUE, STATUS_LED_CH_RED)
          && !lit(STATUS_LED_COLOR_BLUE, STATUS_LED_CH_GREEN));
    CHECK("T7 luminosite par canal : le rouge du magenta a SA valeur",
          duty(STATUS_LED_COLOR_MAGENTA, STATUS_LED_CH_RED)
          == status_led_duty(true, LED_BRIGHTNESS_RED_PCT, LED_ACTIVE_HIGH != 0, FULL));
    CHECK("T7 luminosite par canal : le bleu a SA valeur",
          duty(STATUS_LED_COLOR_BLUE, STATUS_LED_CH_BLUE)
          == status_led_duty(true, LED_BRIGHTNESS_BLUE_PCT, LED_ACTIVE_HIGH != 0, FULL));

    /* T8 : l'appui long passe avant le Wi-Fi, en magenta tres rapide, distinct de tout etat. */
    {
        int prio = 1;
        status_led_link_t links[] = { STATUS_LINK_UNCONFIGURED, STATUS_LINK_SETUP_AP,
                                      STATUS_LINK_CONNECTING, STATUS_LINK_CONNECTED };
        for (unsigned i = 0; i < 4; i++)
            if (status_led_derive(links[i], STATUS_RETURN_HOLDING) != STATUS_BUTTON_HOLD) prio = 0;
        CHECK("T8 appui long prioritaire sur chaque lien", prio);
        status_led_look_t h = status_led_look(STATUS_BUTTON_HOLD);
        CHECK("T8 appui long : magenta tres rapide", h.color == STATUS_LED_COLOR_MAGENTA && h.rhythm == STATUS_LED_BLINK_FAST);
        CHECK("T8 tres rapide : 100 ms allume, 100 ms eteint",
              status_led_color_at(h, 0) == STATUS_LED_COLOR_MAGENTA
              && status_led_color_at(h, STATUS_LED_BLINK_FAST_HALF_MS) == STATUS_LED_COLOR_OFF
              && status_led_color_at(h, 2 * STATUS_LED_BLINK_FAST_HALF_MS) == STATUS_LED_COLOR_MAGENTA);
        int differs = 1;
        for (unsigned i = 0; i < 4; i++) {
            status_led_look_t l = status_led_look(status_led_derive(links[i], STATUS_RETURN_NONE));
            if (l.color == h.color && l.rhythm == h.rhythm) differs = 0;
        }
        CHECK("T8 l'appui long ne ressemble a aucun etat du Wi-Fi", differs);
    }

    /* T9 a T13 : la decision de l'appui long (button_hold.c). Une lecture toutes les 10 ms. */
    {
        button_hold_t b; button_hold_init(&b);
        uint32_t t = 0; button_hold_state_t st = BUTTON_HOLD_IDLE;
        int returned_at = -1, holding_seen = 0;
        st = button_hold_step(&b, false, t);                       /* vu relache */
        for (t = 10; t <= 4000; t += 10) {
            st = button_hold_step(&b, true, t);
            if (st == BUTTON_HOLD_HOLDING) holding_seen = 1;
            if (st == BUTTON_HOLD_RETURN) { returned_at = (int)t; break; }
        }
        CHECK("T9 appui tenu : la LED le montre avant le retour", holding_seen);
        CHECK("T9 appui tenu 3 s : retour au launcher, ni avant ni bien apres",
              returned_at >= 10 + (int)BUTTON_HOLD_RETURN_MS && returned_at <= 10 + (int)BUTTON_HOLD_RETURN_MS + 10);
        int again = 0;
        for (t += 10; t <= 8000; t += 10) if (button_hold_step(&b, true, t) == BUTTON_HOLD_RETURN) again = 1;
        CHECK("T9 un seul retour demande", !again);
    }
    {
        button_hold_t b; button_hold_init(&b);
        int ret = 0;
        button_hold_step(&b, false, 0);
        for (uint32_t t = 10; t <= 2900; t += 10) ret |= button_hold_step(&b, true, t) == BUTTON_HOLD_RETURN;
        button_hold_state_t rel = button_hold_step(&b, false, 2910);   /* relache avant 3 s */
        for (uint32_t t = 2920; t <= 5000; t += 10) ret |= button_hold_step(&b, true, t) == BUTTON_HOLD_RETURN;
        CHECK("T10 relache avant 3 s : annule, et la duree repart de zero", !ret && rel == BUTTON_HOLD_IDLE);
    }
    {
        button_hold_t b; button_hold_init(&b);
        int any = 0;
        for (uint32_t t = 0; t <= 10000; t += 10) any |= button_hold_step(&b, true, t) != BUTTON_HOLD_IDLE;
        CHECK("T11 bouton bloque a la masse des le demarrage : ignore", !any);
    }
    {
        button_hold_t b; button_hold_init(&b);
        int any = 0;
        button_hold_step(&b, false, 0);
        /* rebonds : jamais 3 lectures basses de suite, pendant 10 s */
        for (uint32_t t = 10; t <= 10000; t += 10) any |= button_hold_step(&b, (t / 10) % 3 != 0, t) != BUTTON_HOLD_IDLE;
        CHECK("T12 rebonds et parasites (moins de 3 lectures basses) : rien", !any);
    }
    {
        button_hold_t b; button_hold_init(&b);
        button_hold_step(&b, false, 0);
        button_hold_state_t s1 = button_hold_step(&b, true, 10), s2 = button_hold_step(&b, true, 20),
                            s3 = button_hold_step(&b, true, 30);
        CHECK("T13 l'appui compte a la 3e lecture basse", s1 == BUTTON_HOLD_IDLE && s2 == BUTTON_HOLD_IDLE && s3 == BUTTON_HOLD_HOLDING);
        /* compteur de millisecondes qui deborde pendant l'appui : la duree reste juste */
        button_hold_t w; button_hold_init(&w);
        uint32_t t0 = UINT32_MAX - 1000; int ret = -1;
        button_hold_step(&w, false, t0 - 10);
        for (uint32_t k = 0; k <= 400; k++) {
            if (button_hold_step(&w, true, t0 + k * 10) == BUTTON_HOLD_RETURN) { ret = (int)(k * 10); break; }
        }
        CHECK("T13 compteur qui deborde : retour a 3 s quand meme", ret == (int)BUTTON_HOLD_RETURN_MS);
    }

    /* T14 a T18 : APRES les 3 s, la note est effacee et l'on attend le relachement. Redemarrer doigt
     * pose envoie la Super en mode telechargement (GPIO0, broche d'amorcage : carte 2, 2026-12-19). */
    {
        /* un appui de 3 s, puis le doigt reste : jamais de redemarrage, bouton bloque signale une fois */
        button_hold_t b; button_hold_init(&b);
        uint32_t t = 0, erased = 0; int restart = 0, stuck = 0, stuck_at = -1, wait = 0;
        button_hold_step(&b, false, t);
        for (t = 10; !erased && t <= 10000; t += 10) if (button_hold_step(&b, true, t) == BUTTON_HOLD_RETURN) erased = t;
        for (; t <= erased + 60000; t += 10) {
            button_hold_state_t st = button_hold_step(&b, true, t);
            restart |= st == BUTTON_HOLD_RESTART;
            wait |= st == BUTTON_HOLD_WAIT_RELEASE;
            if (st == BUTTON_HOLD_STUCK) { stuck++; if (stuck_at < 0) stuck_at = (int)(t - erased); }
        }
        CHECK("T14 doigt toujours pose apres l'effacement : on attend, jamais de redemarrage", wait && !restart);
        CHECK("T14 bouton bloque : signale une fois, a 30 s", stuck == 1 && stuck_at >= (int)BUTTON_HOLD_STUCK_MS
              && stuck_at <= (int)BUTTON_HOLD_STUCK_MS + 10);
        /* puis il se releve : redemarrage au relachement suivant */
        int restart_at = -1;
        for (uint32_t u = t; u <= t + 1000; u += 10)
            if (button_hold_step(&b, false, u) == BUTTON_HOLD_RESTART) { restart_at = (int)(u - t); break; }
        CHECK("T15 bouton bloque puis relache : redemarrage au relachement", restart_at >= 0);
    }
    {
        /* relachement franc : 3 lectures hautes, puis 100 ms, puis le redemarrage, une seule fois */
        button_hold_t b; button_hold_init(&b);
        uint32_t t = 0; int got = 0;
        button_hold_step(&b, false, t);
        for (t = 10; !got && t <= 10000; t += 10) got = button_hold_step(&b, true, t) == BUTTON_HOLD_RETURN;
        for (uint32_t k = 0; k < 50; k++, t += 10) button_hold_step(&b, true, t);   /* le doigt reste 0,5 s */
        uint32_t up = t; int restart_at = -1, again = 0;
        for (; t <= up + 2000; t += 10) {
            button_hold_state_t st = button_hold_step(&b, false, t);
            if (st == BUTTON_HOLD_RESTART) { if (restart_at < 0) restart_at = (int)(t - up); else again = 1; }
        }
        CHECK("T16 relache : redemarrage 100 ms apres le relachement, pas avant",
              restart_at >= (int)BUTTON_HOLD_SETTLE_MS && restart_at <= (int)BUTTON_HOLD_SETTLE_MS + 10);
        CHECK("T16 un seul redemarrage demande", !again);
    }
    {
        /* rebonds au relachement : 1 ou 2 lectures hautes puis basse, pendant 5 s : rien */
        button_hold_t b; button_hold_init(&b);
        uint32_t t = 0; int got = 0, restart = 0;
        button_hold_step(&b, false, t);
        for (t = 10; !got && t <= 10000; t += 10) got = button_hold_step(&b, true, t) == BUTTON_HOLD_RETURN;
        for (uint32_t end = t + 5000; t <= end; t += 10)
            restart |= button_hold_step(&b, (t / 10) % 3 == 0, t) == BUTTON_HOLD_RESTART;
        CHECK("T17 rebonds au relachement : pas de redemarrage", !restart);
        /* une remontee breve puis le doigt revient avant 100 ms : la stabilisation repart de zero */
        for (uint32_t k = 0; k < 5; k++, t += 10) restart |= button_hold_step(&b, false, t) == BUTTON_HOLD_RESTART;
        for (uint32_t k = 0; k < 5; k++, t += 10) restart |= button_hold_step(&b, true, t) == BUTTON_HOLD_RESTART;
        CHECK("T17 remontee de 50 ms puis doigt revenu : pas de redemarrage", !restart);
    }
    {
        /* effacement rate : abandon, plus rien, meme relache */
        button_hold_t b; button_hold_init(&b);
        uint32_t t = 0; int got = 0, any = 0;
        button_hold_step(&b, false, t);
        for (t = 10; !got && t <= 10000; t += 10) got = button_hold_step(&b, true, t) == BUTTON_HOLD_RETURN;
        button_hold_abort(&b);
        for (uint32_t end = t + 5000; t <= end; t += 10) any |= button_hold_step(&b, (t / 1000) % 2, t) != BUTTON_HOLD_IDLE;
        CHECK("T18 note non effacee : retour abandonne, aucun redemarrage", !any);
        status_led_look_t acc = status_led_look(status_led_derive(STATUS_LINK_CONNECTED, STATUS_RETURN_ACCEPTED));
        CHECK("T18 retour accepte : magenta fixe (relache), prioritaire sur le Wi-Fi",
              acc.color == STATUS_LED_COLOR_MAGENTA && acc.rhythm == STATUS_LED_STEADY);
    }

    printf("LED d'etat : %s\n", s_fail ? "en echec" : "ok");
    return s_fail;
}
