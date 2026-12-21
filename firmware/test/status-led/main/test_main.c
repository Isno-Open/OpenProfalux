/* Banc de la LED d'etat (status_led.c), compile tel quel sur l'hote. Voir ../README.md.
 *
 * La carte de reference est la Super v1.1 : LED RGB a anode commune (allumee a l'etat BAS),
 * luminosites declarees rouge 8, vert 0, bleu 3 (boards/isno-super.json). Le banc les lit dans
 * board_pins.h, engendre depuis cette declaration par tools/gen_board.py : aucune valeur de la
 * carte n'est recopiee ici. Rend 1 au premier echec. */
#include <stdio.h>
#include <stdlib.h>

#include "status_led.h"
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
          status_led_derive(STATUS_LINK_UNCONFIGURED) == STATUS_WIFI_UNCONFIGURED);
    CHECK("T1 point d'acces leve -> etat point d'acces",
          status_led_derive(STATUS_LINK_SETUP_AP) == STATUS_WIFI_SETUP_AP);
    CHECK("T1 connexion en cours -> etat connexion",
          status_led_derive(STATUS_LINK_CONNECTING) == STATUS_WIFI_CONNECTING);
    CHECK("T1 connecte -> etat connecte",
          status_led_derive(STATUS_LINK_CONNECTED) == STATUS_WIFI_CONNECTED);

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
                status_led_look_t li = status_led_look(status_led_derive(links[i]));
                status_led_look_t lj = status_led_look(status_led_derive(links[j]));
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

    /* T8 : l'eclat de reception. Un creux de STATUS_LED_RX_DIP_MS en bleu fixe, puis retour au
     * bleu fixe ; rien dans un autre etat ; au plus un creux par fenetre de garde. Le pas de 10 ms
     * est plus fin que la tache (20 ms) : les bords se voient a la milliseconde pres. */
    {
        status_led_rx_flash_t f = { 0 };
        const uint32_t t0 = 10000;
        CHECK("T8 sans trame, aucun creux", !status_led_rx_flash_step(&f, STATUS_WIFI_CONNECTED, false, t0));
        CHECK("T8 trame en bleu fixe : creux immediat", status_led_rx_flash_step(&f, STATUS_WIFI_CONNECTED, true, t0));
        CHECK("T8 creux tenu jusqu'a sa fin",
              status_led_rx_flash_step(&f, STATUS_WIFI_CONNECTED, false, t0 + STATUS_LED_RX_DIP_MS - 1));
        CHECK("T8 retour au bleu fixe apres le creux",
              !status_led_rx_flash_step(&f, STATUS_WIFI_CONNECTED, false, t0 + STATUS_LED_RX_DIP_MS));

        /* Rafale : une trame tous les 100 ms pendant toute la garde, un seul creux. */
        int dips = 0, prev = 1;
        for (uint32_t t = t0 + 100; t < t0 + STATUS_LED_RX_GUARD_MS; t += 10) {
            int d = status_led_rx_flash_step(&f, STATUS_WIFI_CONNECTED, (t % 100) == 0, t);
            if (d && !prev) dips++;
            prev = d;
        }
        CHECK("T8 rafale pendant la garde : aucun creux de plus", dips == 0);
        CHECK("T8 apres la garde, une trame refait un creux",
              status_led_rx_flash_step(&f, STATUS_WIFI_CONNECTED, true, t0 + STATUS_LED_RX_GUARD_MS));

        /* Rafale continue sur 10 s : creux comptes, et LED allumee l'essentiel du temps. */
        status_led_rx_flash_t g = { 0 };
        int n = 0, off = 0, total = 0; prev = 0;
        for (uint32_t t = 50000; t < 60000; t += 10) {
            int d = status_led_rx_flash_step(&g, STATUS_WIFI_CONNECTED, (t % 50) == 0, t);
            if (d && !prev) n++;
            prev = d; off += d; total++;
        }
        CHECK("T8 rafale continue : un creux par fenetre de garde, pas plus",
              n == (int)((10000 + STATUS_LED_RX_GUARD_MS - 1) / STATUS_LED_RX_GUARD_MS));
        CHECK("T8 rafale continue : jamais le rythme du clignotement (eteinte moins de 10 % du temps)",
              off * 10 < total);

        /* Hors bleu fixe : jamais de creux, et la trame est oubliee (pas de creux en retard). */
        status_led_status_t others[] = { STATUS_WIFI_UNCONFIGURED, STATUS_WIFI_SETUP_AP, STATUS_WIFI_CONNECTING };
        int none = 1;
        for (unsigned i = 0; i < 3; i++) {
            status_led_rx_flash_t h = { 0 };
            if (status_led_rx_flash_step(&h, others[i], true, t0)) none = 0;
            if (status_led_rx_flash_step(&h, STATUS_WIFI_CONNECTED, false, t0 + 10)) none = 0;
        }
        CHECK("T8 magenta et bleu clignotant : aucun creux, trame oubliee", none);

        /* Le lien tombe pendant le creux : l'etat reprend son apparence, le creux ne revient pas. */
        status_led_rx_flash_t m = { 0 };
        status_led_rx_flash_step(&m, STATUS_WIFI_CONNECTED, true, t0);
        CHECK("T8 lien perdu pendant le creux : pas de creux",
              !status_led_rx_flash_step(&m, STATUS_WIFI_CONNECTING, false, t0 + 10));

        /* L'horloge deborde (49 jours) : la garde expire, une trame fait encore son creux. */
        status_led_rx_flash_t w = { 0 };
        status_led_rx_flash_step(&w, STATUS_WIFI_CONNECTED, true, UINT32_MAX - 20u);
        CHECK("T8 debordement de l'horloge : creux puis garde",
              status_led_rx_flash_step(&w, STATUS_WIFI_CONNECTED, false, 10u)
              && !status_led_rx_flash_step(&w, STATUS_WIFI_CONNECTED, true, 100u));
        CHECK("T8 debordement de l'horloge : garde expiree, nouveau creux",
              status_led_rx_flash_step(&w, STATUS_WIFI_CONNECTED, true, STATUS_LED_RX_GUARD_MS));
    }

    printf("LED d'etat : %s\n", s_fail ? "en echec" : "ok");
    return s_fail;
}
