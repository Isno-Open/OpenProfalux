#pragma once
#include <stdbool.h>
/* Qui tient le cloud en pause. Une mise a jour et une connexion de passage (verification GitHub, liste des cartes
 * Click) peuvent le vouloir en meme temps : il s'arrete au premier, il ne reprend qu'au dernier. Sans ce compte, la
 * verification qui finissait relancait le cloud sous un envoi en cours, et lui reprenait ses 25 Ko.
 * PUR (essai : firmware/test/cloud-hold) ; l'appelant protege l'acces. */
typedef struct { int holders; } cloud_hold_t;

/* true si c'est au premier d'arreter le cloud. */
static inline bool cloud_hold_take(cloud_hold_t *h) { return h->holders++ == 0; }
/* true si c'est au dernier de le relancer. Un rendu en trop ne compte pas. */
static inline bool cloud_hold_give(cloud_hold_t *h) { return h->holders > 0 && --h->holders == 0; }
static inline bool cloud_hold_active(const cloud_hold_t *h) { return h->holders > 0; }
