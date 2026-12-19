/* Encodeur a CODE FIXE (docs/PROFILES.md, section 2) : une telecommande qui envoie la meme trame a chaque appui
 * (CAME TOP-432, Nice FLO, EV1527...). Son protocole DECLARE la forme de la trame (protocols.<p>.frame) : la duree de
 * base (TE), le nombre de bits, la forme d'un 0 et d'un 1 en multiples de TE, une cellule de depart, l'ordre des bits.
 * Ce module la construit a partir d'un code, et retrouve le code dans une capture brute : la copie garde la capture,
 * l'emission la decode puis reemet une trame PROPRE, sans les scories de la demodulation.
 *
 * Codage PWM seulement : chaque cellule est une impulsion haute puis un creux. Le PPM (EV1527 « Steffen ») viendra
 * avec son premier profil.
 *
 * Unite PURE : le banc firmware/test/catalog la compile telle quelle. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define FIXED_CODE_BITS_MAX  32    /* le code tient dans un uint32_t */
#define FIXED_CODE_UNITS_MAX 8     /* plus longue impulsion ou plus long creux d'une cellule, en TE */
#define FIXED_CODE_TE_MIN_US 50
#define FIXED_CODE_TE_MAX_US 5000
/* Le decodage lit les LARGEURS D'IMPULSION, comme le decodeur OOK_PWM de rtl_433 : la demodulation retarde le front
 * montant (captures CAME de Pascal, 31/10 : impulsions raccourcies et creux allonges d'environ 120 us sur un TE de
 * 320), ce qui deplace la frontiere entre une impulsion et son creux mais garde l'ecart entre une impulsion courte et
 * une longue. Une impulsion est un 0 ou un 1 selon celle des deux largeurs declarees dont elle est la plus proche ;
 * elle est rejetee hors de [la plus courte / 2, la plus longue x 3 / 2]. Une trame finit sur un creux de plus de
 * FIXED_CODE_FRAME_GAP_UNITS TE. */
#define FIXED_CODE_FRAME_GAP_UNITS 12

/* Une cellule : impulsion haute puis creux, en multiples de TE. {0, 0} : pas de cellule (cellule de depart absente). */
typedef struct { uint8_t high, low; } fixed_code_cell_t;
typedef struct {
    uint16_t          te_us;
    uint8_t           bits;
    fixed_code_cell_t start, zero, one;
    bool              lsb_first;
} fixed_code_frame_t;

/* Les noms de l'ordre des bits (frame.order), dans l'ordre de lsb_first : faux puis vrai. */
#define FIXED_CODE_ORDERS "msb", "lsb"

/* Vrai si la forme est utilisable : TE et bits dans les bornes, cellules non vides et distinctes. */
bool fixed_code_frame_ok(const fixed_code_frame_t *f);
/* Construit UNE trame de `code` : paires niveau (1 = porteuse) / duree en us. Le dernier creux est celui du dernier
 * bit : l'appelant ajoute le silence entre deux trames. Rend le nombre d'elements, 0 si max est trop petit. */
int fixed_code_build(const fixed_code_frame_t *f, uint32_t code, uint8_t *levels, uint32_t *us, int max);
/* Cherche une trame complete dans une capture brute (levels/us, n elements) et rend son code : une suite d'impulsions
 * entre deux silences, de exactement (cellule de depart) + bits impulsions, chacune d'une largeur de 0 ou de 1. Une
 * impulsion de depart compte sans etre lue (elle a la largeur d'un bit chez CAME). 0 si une trame est trouvee, -1
 * sinon. */
int fixed_code_decode(const fixed_code_frame_t *f, const uint8_t *levels, const uint32_t *us, int n, uint32_t *code);
