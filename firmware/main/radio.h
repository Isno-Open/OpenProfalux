/*
 * radio.h : arbitrage RX/TX sur l'unique CC1101 (GDO0 + canal RMT partages).
 *
 * Le driver cc1101 ne fait PAS de RX asynchrone (cc1101_rx_start est un squelette) :
 * le seul RX reel est cc1101_rx_listen_bits() (bloquant). RX et TX se disputent GDO0
 * et le canal RMT unique. Ce module serialise tout via un mutex + une tache RX unique :
 *   - une tache ecoute en fenetres courtes et dispatche chaque trame recue au callback,
 *   - radio_tx() prend le mutex et rejoue une trame (replay UI/MQTT/HA),
 *   - radio_pause_rx() suspend l'ecoute pendant qu'on STREAM notre propre commande
 *     (maintien), pour que le TX ne soit jamais bloque par une fenetre RX en cours,
 *   - radio_listen_confirmed() fait une ecoute dediee (apprentissage) sans collision.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>    /* size_t (radio_phy_selfcheck) : radio.h se compile aussi sur l'hote (bancs) */
#include "io/io_store.h"   /* io_profile_t (appairage 1W io, #87) */

/* Callback appele (hors mutex) pour chaque trame recue. bits = chaine '0'/'1' ordre du fil. */
typedef void (*radio_frame_cb_t)(const char *bits, uint32_t serial, uint8_t button,
                                 uint32_t hop, int8_t rssi);

void radio_init(void);                 /* cree le mutex (idempotent) */
void radio_start(radio_frame_cb_t cb); /* demarre la tache RX (en veille tant que listening OFF) */
/* Trame confirmee d'un protocole autre que KeeLoq (Somfy RTS, CAME : rx_decoders.h), recue par
 * l'ecoute permanente. bits : la trame telle que son decodeur la rend ; series : numero de l'appui
 * (change a chaque nouvel appui, utile a un code fixe). */
typedef void (*radio_proto_cb_t)(int radio, int decoder, const char *bits, int8_t rssi, uint32_t series);
void radio_set_proto_cb(radio_proto_cb_t cb);
/* Radio (index de la carte) de la derniere trame confirmee par l'ecoute permanente. */
int radio_last_rx_radio(void);
/* Moment (esp_timer) de l'appui dont la trame vient d'etre livree : sa 1re reception, pas sa livraison. */
int64_t radio_last_rx_press_us(void);

/* Optionnel : dit si un serial est celui d'une telecommande deja connue. L'ecoute permanente
 * accepte alors une trame isolee de cette telecommande, restee seule (cf rx_accept). Appele hors
 * mutex radio. NULL (defaut) = comportement d'avant : la paire identique est toujours exigee. */
typedef bool (*radio_known_serial_fn_t)(uint32_t serial);
void radio_set_known_serial(radio_known_serial_fn_t fn);
void radio_tx(const char *bits, int repeats);   /* rejoue une trame `repeats` fois en UNE rafale TX (mutex-garde) */
/* Parametres d'emission d'UN appareil (etage 2 de la pyramide, issue #111) : la porteuse, le TE, et
 * les deux options bit de repetition / RMT, PAR APPAREIL et non plus en global. Deux marques sur la
 * meme radio (Profalux 868425, Eveno/NeoSol 868330) coexistent ainsi sans qu'un reglage en casse une
 * autre. Sentinelles : freq_khz / te_us a 0 = garder le defaut courant ; rpt / rmt a -1 = idem, 0/1 =
 * forcer. */
typedef struct { uint32_t freq_khz; uint32_t te_us; int8_t rpt; int8_t rmt; } tx_params_t;
/* Comme radio_tx, mais pose les params de CET appareil juste avant la rafale et les RESTAURE apres
 * (transactionnel, comme radio_tx_ook_pulses pour la freq). p=NULL -> comportement de radio_tx. */
void radio_tx_device(const char *bits, int repeats, const tx_params_t *p);
/* Emet un train d'impulsions OOK sur une AUTRE porteuse (p.ex. Somfy RTS a 433,42 MHz),
 * puis RETABLIT la porteuse Profalux, meme si l'emission echoue. Sous mutex + ecoute en
 * pause, comme radio_tx : l'unique CC1101 est a nous le temps de la rafale. 0=emis, -1=non. */
int  radio_tx_ook_pulses(uint32_t freq_khz, const uint8_t *levels, const uint32_t *us, int n);
/* Ecoute dediee (apprentissage, capture d'enrolement), meme ecoute permanente coupee. Rend la
 * 1re trame CONFIRMEE par une seconde identique (rx_confirm.h) ; full = exiger une trame complete
 * de 66 bits. max >= 67. Rend le nombre de bits, ou <0 si rien de confirme avant timeout_ms. */
int  radio_listen_confirmed(uint32_t timeout_ms, char *buf, int max, bool full);
int  radio_listen_confirmed_on(int idx, uint32_t timeout_ms, char *buf, int max, bool full); /* ecoute sur la radio idx (issue #95) */
int  radio_listen_confirmed_on_freq(int idx, uint32_t freq_khz, uint32_t timeout_ms, char *buf, int max, bool full); /* idem, cale idx sur freq_khz (0 = garder) : capture a la frequence du profil de marque */
int  radio_capture_raw_on(int idx, uint32_t timeout_ms, uint8_t *levels, uint16_t *us, int max, int8_t *rssi_out); /* capture OOK brute sur la radio idx (issue #95) */
int  radio_capture_raw_on_freq(int idx, uint32_t freq_khz, uint32_t timeout_ms, uint8_t *levels, uint16_t *us, int max, int8_t *rssi_out); /* idem, cale idx sur freq_khz (0 = garder) */
/* Index de la radio (cc1101) qui a fait la derniere emission (la reception : radio_last_rx_radio,
 * plus haut). Pour l'ecran du mikroBUS ; 0 avant la premiere. */
int  radio_last_tx_radio(void);
void radio_pause_rx(bool pause);       /* pause TEMPORAIRE pendant nos TX (stream maintien) */
void radio_set_listening(bool on);     /* interrupteur MAITRE : l'ecoute permanente (case UI "capture") */

/* ── io-homecontrol (2-FSK 868, experimental #87). EXCLUSIF de l'ecoute PFX : tant que l'ecoute io
 * est ON, le chemin OOK/PFX est suspendu ; a l'arret l'OOK est restaure. Captures/emissions dediees
 * passent la radio en FSK io sous mutex, puis restaurent l'OOK et la porteuse. ── */
void radio_set_io_listening(bool on);  /* ecoute permanente io : journalise chaque trame captee */
bool radio_is_io_listening(void);
/* Suivi des telecommandes io d'origine : meme ecoute 2-FSK, donc a la place de l'ecoute PFX, mais demandee par
 * shutters.c (« Ecoute RF permanente » d'une maison toute en io) et sans journaliser chaque trame. */
void radio_set_io_following(bool on);
/* Chaque trame io entendue par l'ecoute permanente, hors mutex ; radio_last_rx_press_us donne son moment. */
typedef void (*radio_io_cb_t)(const uint8_t *frame, int n, int8_t rssi);
void radio_set_io_cb(radio_io_cb_t cb);
/* Ce qu'une capture attend : une commande 0x00 (geste 1) ou le 0x30 d'enrolement (geste 2, PROG). La
 * validite est jugee par la meme fonction que l'enrolement (io_profile_from_capture / io_enroll_from_capture),
 * source unique du controle. */
typedef enum { IO_SNIFF_CMD = 0, IO_SNIFF_ENROLL = 1 } io_sniff_kind_t;
/* freq_khz : porteuse d'ecoute par appareil (0 = canal par defaut). Geste 1 ecoute au defaut et MESURE
 * la porteuse reelle (io_radio_last_carrier_khz) ; geste 2 ecoute le 0x30 a cette porteuse apprise. */
/* `src` : la telecommande dont on attend le PROG (geste 2), NULL = n'importe laquelle. */
int  radio_io_sniff(uint8_t *buf, int max, uint32_t timeout_ms, io_sniff_kind_t kind, uint32_t freq_khz, const uint8_t *src);
int  radio_io_send(const uint8_t src[3], io_action_t action, uint32_t freq_khz);  /* emet UNE action io 1W (rejeu verbatim) ; freq_khz != 0 = porteuse PAR APPAREIL (offset carte en plus) */
int  radio_phy_selfcheck(char *io_desc, size_t io_len, char *ook_desc, size_t ook_len);   /* autotest des couches radio io et OOK, sans emission ; 0 = conformes */
int  radio_io_erase(void);   /* purge sous le meme mutex que les compteurs TX */
/* Range l'identite puis emet notre 0x30. freq_khz : porteuse par appareil (0 = canal par defaut), apprise de la
 * capture (geste 1). Un appairage qui n'aboutit pas oublie l'identite. */
int  radio_io_enroll(const io_profile_t *profile, const uint8_t src[3], const uint8_t key[16],
                     uint32_t freq_khz, bool wait_ceremony_end);
bool radio_io_forget(const uint8_t src[3]);   /* oublie l'identite d'un volet supprime (cle, profil, compteur) */
/* Remplace les identites io par `next`, ou remet `now` si elles ne tiennent pas. */
typedef enum { RADIO_IO_REPLACED = 0, RADIO_IO_KEPT /* rien n'a change */, RADIO_IO_LOST /* ni les unes ni les autres */ } radio_io_replace_t;
radio_io_replace_t radio_io_replace(const io_identity_t *next, int n, const io_identity_t *now, int m);
bool radio_io_set_profile(const uint8_t src[3], const io_profile_t *p);   /* sous le mutex des compteurs, sans y toucher */

/* Auto-calibration du gain RX : balaie les gains, verrouille le 1er qui capte une trame
 * valide pendant que l'utilisateur appuie sur sa telecommande. Non bloquant (tache de fond). */
int  radio_set_freq_khz(uint32_t khz); /* frequence porteuse a chaud (sous mutex) ; 0=OK, -1=non prise */
/* Applique un lot de reglages (freq, gain RX, TE, options) a la radio idx, sous mutex, puis rend
 * la main a la radio d'avant (issue #95). Pointeur NULL = inchange. 0=OK, -1=idx hors borne. */
int  radio_apply(int idx, const uint32_t *freq_khz, const uint8_t *rx_gain,
                 const uint32_t *tx_te, const int *tx_rpt, const int *tx_rmt);
int  radio_tx_selftest(void);          /* relance le self-test TX (sous mutex) ; 0=OK, -1=HS */
int  radio_calibrate_start(void);      /* 0=lance, 1=deja en cours, -1=erreur (radio active) */
int  radio_calibrate_start_on(int idx);/* idem, mais calibre la radio idx (issue #95) */
void radio_calibrate_status(int *state, uint8_t *testing, uint8_t *result); /* state:0 idle/1 run/2 ok/3 echec */

/* Balayage RSSI (issue #51) : porteuse de la telecommande pendant une emission longue (commutateur
 * P seul). Non bloquant ; n'applique rien. start : 0 lance, 1 deja en cours, -1 erreur.
 * status : rend l'etat (0 jamais, 1 en cours, 2 fini) ; *status = fsweep_status_t (0 = trouvee)
 * ou -10 (puce pas en RX) ; la courbe (khz[], hdb[] en demi-dB, n points) une fois fini. */
int  radio_sweep_start(void);          /* balaie la radio active */
int  radio_sweep_start_on(int idx);    /* balaie la radio idx, dans sa bande declaree (issue #95) */
int  radio_sweep_status(int *status, uint32_t *from_khz, const uint32_t **khz, const int16_t **hdb, int *n,
                        uint32_t *center_khz, int16_t *peak_hdb, int16_t *floor_hdb);
