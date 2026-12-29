/* Banc de test du compte de ceux qui tiennent le cloud en pause (main/cloud_hold.h), sur PC.
 * cc -std=gnu11 -Wall -Wextra -fsanitize=address -g -I ../../main main/test_main.c */
#include <stdio.h>
#include "cloud_hold.h"

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

int main(void) {
    printf("Banc cloud_hold\n");
    cloud_hold_t h = {0};
    check(!cloud_hold_active(&h), "au depart, personne ne le tient");
    check(cloud_hold_take(&h), "le premier l'arrete");
    check(!cloud_hold_take(&h), "le second le trouve arrete");
    check(!cloud_hold_give(&h), "la verification finit : l'envoi en cours le tient encore");
    check(cloud_hold_active(&h), "il reste en pause");
    check(cloud_hold_give(&h), "le dernier le relance");
    check(!cloud_hold_give(&h), "un rendu en trop ne relance rien");
    check(cloud_hold_take(&h), "et ne fausse pas le compte suivant");
    printf(g_fail ? "%d echec(s)\n" : "tout est bon\n", g_fail);
    return g_fail ? 1 : 0;
}
