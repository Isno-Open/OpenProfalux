#pragma once
#include <stddef.h>
#include <stdint.h>
#include "io_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Apprend UNE action (monter/stop/descendre) depuis une trame 0x00 captee de la vraie telecommande.
 * Remplit cmd_target, payload[action] et low_power de *out (mis a zero par l'appelant, appele une fois
 * par action). CRC et longueur verifies. Rend 0 si exploitable. */
int io_profile_from_capture(const uint8_t *frame, int n, io_profile_t *out, io_action_t action);
/* Vrai si cand est l'AUTRE trame du MEME appui que cur (commande 0x00 valide, meme source, meme code
 * roulant) et qu'elle vise la diffusion 1W (IO_PAIR_BROADCAST) alors que cur ne la vise pas. Une
 * telecommande Somfy io emet a chaque montee ou descente une forme longue vers 00 01 BF PUIS la forme
 * courte vers 00 00 3F, meme compteur ; seule la courte est celle d'une passerelle qui pilote le moteur
 * (passerelle de reference, 24/10). */
bool io_command_capture_prefer(const uint8_t *cur, int ncur, const uint8_t *cand, int ncand);
/* Recepteur et horloge fournis par l'appelant (io_radio_rx_packet et esp_timer_get_time sur la
 * carte, des simulations sur le banc hote). */
typedef int (*io_rx_packet_fn)(uint8_t *buf, size_t max, uint32_t timeout_ms);
typedef int64_t (*io_clock_us_fn)(void);
typedef uint32_t (*io_carrier_khz_fn)(void);
/* Geste 1 : capte UNE commande 0x00 valide de la vraie telecommande dans timeout_ms. Si la premiere
 * entendue ne vise pas la diffusion 1W, ecoute encore IO_CMD_COMPANION_WAIT_MS la forme courte du MEME
 * appui et la retient a sa place (io_command_capture_prefer). Sans forme courte, garde la premiere.
 * La porteuse mesuree (carrier_khz, relue juste apres chaque reception) est rangee dans *out_khz AVEC la
 * trame retenue : une trame ecoutee puis ignoree pendant l'attente ne doit pas lui preter la sienne.
 * Rend la longueur de la trame rangee dans buf, 0 si rien de valide, -1 sur argument invalide. */
int io_capture_command(uint8_t *buf, int max, uint32_t timeout_ms, io_rx_packet_fn rx, io_clock_us_fn now_us,
                       io_carrier_khz_fn carrier_khz, uint32_t *out_khz);
/* Apprend l'enrolement depuis le 0x30 de la vraie telecommande capte pendant sa fenetre PROG :
 * enroll_target, low_power, man_id et pair_status de *out. Rien n'est suppose. Rend 0 si 0x30 valide. */
int io_enroll_from_capture(const uint8_t *frame, int n, io_profile_t *out);
/* PROG non entendu mais volet qui a bouge : destination de diffusion et statut constates partout. */
void io_enroll_defaults(io_profile_t *out);
/* Trame du PROG, 0x30 ou 0x2e : remplit les champs d'enrolement. `src` : la telecommande attendue, celle du
 * geste 1 (NULL = n'importe laquelle). 0 si la trame prouve le PROG, -1 sinon. */
int io_prog_from_capture(const uint8_t *frame, int n, const uint8_t *src, io_profile_t *out);
/* Adresse de l'emetteur d'une trame au CRC juste. */
bool io_frame_src(const uint8_t *frame, int n, uint8_t out[3]);
/* Longueur annoncee et CRC justes, quelle que soit la commande. */
bool io_frame_crc_ok(const uint8_t *frame, int n);
/* Trame en hexadecimal pour un JOURNAL : la cle d'un 0x30 y est masquee (**). `cap` >= 2 * n + 1. */
void io_frame_hex_public(const uint8_t *frame, int n, char *out, size_t cap);
/* Nom de marque d'apres l'octet fabricant d'une commande 0x00 (payload[1]) : "Somfy" (0x43) /
 * "Velux" (0x61) / NULL si inconnu. */
const char *io_marque_name(uint8_t fabricant);
/* Nom de marque d'apres le man_id capte du 0x30 (0x02 Somfy / 0x01 Velux), pour le panneau avance. */
const char *io_man_name(uint8_t man_id);
/* Octet de commande d'une trame io (offset fixe), ou 0xFF si la trame est trop courte. Pour que les
 * sondes de diagnostic (radio.c, C) nomment une trame captee sans connaitre la disposition io. */
uint8_t io_frame_cmd(const uint8_t *frame, int n);
/* Libelle francais court d'un octet de commande io (0x30 cle, 0x20 private-write, 0x2e confirmation,
 * 0x00 commande...), ou NULL si inconnu. Sert au journal auto-explicatif. Pas de valeur en dur chez
 * l'appelant : les octets vivent dans iohome_constants.h. */
const char *io_cmd_label(uint8_t cmd);
/* Vrai si l'octet est la confirmation de fin de ceremonie (0x2e), pour poser une banniere de journal. */
bool io_cmd_is_pair_confirm(uint8_t cmd);
/* Identite deterministe de la carte : MAC STA + index. */
bool io_derive_identity(uint32_t index, uint8_t out_src[3], uint8_t out_key[16]);
/* Identite deterministe LIBRE : plus petit index dont la source n'est pas deja enrolee (une par volet io). */
bool io_derive_free_identity(uint8_t out_src[3], uint8_t out_key[16]);
/* Mode diagnostic prive : reproduit la fabrique de reference pour une des 11 identites du pool.
 * seed_us=0 prend gettimeofday ; une valeur imposee rend le calcul testable. out_x4 optionnel. */
bool io_derive_compat_pool_identity(uint8_t pool_index, uint64_t seed_us,
                                    uint8_t out_src[3], uint8_t out_key[16], uint8_t out_x4[4]);
/* Identite tiree a l'appairage : rnd = 19 octets d'alea (3 adresse + 16 R). Adresse en plage controleur,
 * cle = R ^ AES(cle de transfert, IV) ^ X4. seed_us=0 prend gettimeofday. out_x4 optionnel. */
bool io_make_random_identity(const uint8_t rnd[19], uint64_t seed_us,
                             uint8_t out_src[3], uint8_t out_key[16], uint8_t out_x4[4]);
/* Pool produit fixe de 11 identites : meme fabrique X4/T que le pool de compatibilite. */
bool io_derive_local_pool_identity(uint8_t pool_index, uint64_t seed_us,
                                   uint8_t out_src[3], uint8_t out_key[16], uint8_t out_x4[4]);
/* Emet NOTRE 0x30 d'enrolement vers la dest CAPTEE du profil ; identite deja persistee ; l'appelant
 * tient la radio en mode io. Dest, basse conso, fabricant et statut viennent tous du profil capte.
 * out_frame (>= 31 o) et out_len, s'ils sont fournis, recoivent la trame reellement emise pour le
 * journal de diagnostic ; passer NULL/NULL si on n'en veut pas. */
int io_hc_pair_1w(const io_profile_t *profile, const uint8_t src[3], const uint8_t key[16],
                  uint8_t *out_frame, int *out_len);
/* Ceremonie d'ajout complete (recette iohc-flipper, Somfy et Velux) : 0x39 signe (notre adresse),
 * 0x30 vers 4 destinations (man_id CAPTE), puis STOP et DESCENTE signes. out_frame recoit le 0x30. */
int io_hc_pair_1w_ceremony(const io_profile_t *profile, const uint8_t src[3], const uint8_t key[16],
                           uint8_t *out_frame, int *out_len);
#ifdef __cplusplus
}
#endif
