/**
 * OpenProfalux - entite « update » de Home Assistant : etat publie et decision d'installation.
 *
 * Module PUR (ni ESP-IDF ni MQTT) : il se teste au banc (firmware/test/ha-update).
 *
 * Pourquoi il existe (signale le 2026-12-02 par un utilisateur, reproduit sur un ATOM Lite) :
 *  - le bouton « Installer » de HA lancait bien le telechargement, mais rien ne le montrait
 *    pendant les ~40 s qu'il dure : l'etat publie ne portait ni in_progress ni pourcentage,
 *    alors que l'annonce declare l'entite capable de les suivre. L'utilisateur voyait « aucune
 *    reaction » ;
 *  - un clic arrive avant la premiere verification GitHub (la minute qui suit un demarrage)
 *    etait ignore sans rien dire.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pas de publication de la progression, en points de pourcentage : HA suit la barre sans que
 * le broker recoive un message par morceau de 4 Ko (~320 pour une image de 1,3 Mo). */
#define HA_UPDATE_STEP_PCT 5
#define HA_UPDATE_PCT_MAX  100
#define HA_UPDATE_IDLE     (-1)   /* aucune installation en cours */

typedef struct {
    const char *installed;   /* version qui tourne */
    const char *latest;      /* derniere version connue ; "" ou NULL : pas encore verifie */
    int         percent;     /* HA_UPDATE_IDLE, ou 0..HA_UPDATE_PCT_MAX pendant l'installation */
} ha_update_state_t;

/* Charge utile retenue de openprofalux/update/state. Rend la longueur ecrite, ou -1 si buf est
 * trop petit (rien de tronque n'est publie). Sans version connue, latest = installed : aucune
 * mise a jour n'est signalee. */
int ha_update_state_json(char *buf, size_t len, const ha_update_state_t *s);

/* Pourcentage d'une image en cours d'ecriture, borne a 0..HA_UPDATE_PCT_MAX ; 0 si la taille
 * totale est encore inconnue. */
int ha_update_percent(uint32_t written, uint32_t total);

/* Vrai s'il faut publier `pct`, la derniere valeur publiee etant `last` : debut d'installation,
 * fin, ou un pas de HA_UPDATE_STEP_PCT franchi. */
bool ha_update_should_publish(int last, int pct);

typedef enum {
    HA_INSTALL_NOW,          /* telecharger l'adresse connue */
    HA_INSTALL_AFTER_CHECK,  /* aucune version connue : verifier GitHub, puis installer */
    HA_INSTALL_UP_TO_DATE,   /* la derniere version tourne deja */
    HA_INSTALL_BUSY,         /* une installation est deja en cours */
} ha_install_t;

/* Que faire d'un ordre « Installer ». latest_url vide = pas encore de verification reussie. */
ha_install_t ha_install_decide(const char *installed, const char *latest, const char *latest_url, bool busy);
