#pragma once
/* rx_confirm : une trame recue n'est retenue que CONFIRMEE par une seconde trame identique.
 *
 * Une vraie telecommande repete le meme mot de code tant que le bouton est tenu (meme code
 * tournant, seul le bit Repeat change). Une trame isolee, souvent faible, qui porte un ou deux
 * bits faux ne se repete pas a l'identique : elle creait des telecommandes fantomes (liste de
 * 16 saturee) et pouvait etre apprise (serial ou commande corrompus). Issue #39.
 *
 * Confirmee = memes 64 premiers bits (code tournant, serial, bouton) que la trame precedente,
 * recue moins de RXC_WINDOW_MAX_US apres elle. Les bits 64 (VLOW) et 65 (Repeat) sont ignores.
 *
 * Fenetre ADAPTATIVE, auto, sans reglage : une reception DENSE confirme vite (ecart sous
 * RXC_WINDOW_US) ; une reception CLAIRSEMEE (signal faible, trames rares) confirme plus tard,
 * jusqu'a RXC_WINDOW_MAX_US ; au-dela c'est un nouvel appui. La protection de #39 reste ENTIERE :
 * il faut toujours DEUX trames identiques, jamais une trame isolee. Le champ `weak` dit si la
 * confirmation a demande la fenetre longue (reception faible), pour l'afficher a l'utilisateur
 * sans rien lui demander de regler.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/rx-confirm. */
#include <stdbool.h>
#include <stdint.h>

#define RXC_CMP_BITS   64          /* bits compares : code tournant + serial + bouton */
#define RXC_FULL_BITS  66          /* trame complete (VLOW + Repeat compris) */
/* Une trame dure ~125 ms (Te 448). L'ecoute se re-arme entre deux trames et peut en manquer
 * une : 500 ms couvre la trame suivante, ou celle d'apres (reception normale). */
#define RXC_WINDOW_US      500000
/* Plafond pour une reception FAIBLE : tant que le bouton est tenu, la telecommande repete le
 * meme code, donc deux trames identiques finissent par arriver meme si le recepteur en rate
 * beaucoup. 4 s couvre un recepteur tres clairseme, sans jamais confirmer entre deux appuis
 * distincts (le code tournant change a chaque appui : pas de fausse confirmation possible). */
#define RXC_WINDOW_MAX_US  4000000

typedef struct {
    char    last[RXC_FULL_BITS + 1];   /* trame precedente ("" = aucune) */
    int64_t last_us;
    char    full[RXC_FULL_BITS + 1];   /* derniere trame de 66 bits de la serie confirmee ("" = aucune) */
    bool    weak;                      /* derniere confirmation obtenue par la fenetre longue (reception faible) */
    int64_t first_us;                  /* reception de la 1re trame de la serie en cours : le moment de l'appui */
    uint32_t series;                   /* numero de la serie en cours : change a chaque nouvel appui (un code
                                        * fixe, CAME, n'a pas de code tournant pour distinguer deux appuis) */
} rx_confirm_t;

void rx_confirm_reset(rx_confirm_t *c);

/* Presente une trame decodee de n bits ('0'/'1', ordre du fil), recue a now_us. Rend true si
 * elle confirme la precedente. Une trame de moins de 64 bits est ignoree (rend false, etat
 * inchange). Apres un true, c->full contient une trame de 66 bits de la serie si l'une des
 * trames confirmees l'etait (sinon ""), et c->weak vaut true si la confirmation a demande plus
 * de RXC_WINDOW_US (reception faible). */
bool rx_confirm_push(rx_confirm_t *c, const char *bits, int n, int64_t now_us);

/* La meme regle pour un autre protocole (rx_decoders.h) : cmp_bits compares, full_bits pour une
 * trame complete (au plus RXC_FULL_BITS). rx_confirm_push = (RXC_CMP_BITS, RXC_FULL_BITS). Une
 * trame de moins de cmp_bits est ignoree. */
bool rx_confirm_push_bits(rx_confirm_t *c, const char *bits, int n, int cmp_bits, int full_bits, int64_t now_us);

/* Idem avec la fenetre maximale de confirmation (us). Un code FIXE (CAME) n'a pas de code tournant pour
 * separer deux appuis : il prend RXC_WINDOW_US (une rafale tenue repete bien plus vite), sans quoi deux
 * appuis a moins de RXC_WINDOW_MAX_US formeraient une seule serie, et le second disparaitrait du
 * journal (revue Codex de la PR #200). */
bool rx_confirm_push_window(rx_confirm_t *c, const char *bits, int n, int cmp_bits, int full_bits,
                            int64_t window_max_us, int64_t now_us);

/* --- Trame isolee d'une telecommande connue (issue #195) -------------------------------------
 *
 * Les murales Eveno n'emettent qu'UNE trame par appui, meme bouton tenu : la paire identique
 * n'arrive jamais. Une trame isolee peut donc etre livree, mais seulement si :
 *  - elle est complete (66 bits), d'une telecommande deja enregistree et non ignoree (`known`),
 *    et porte un bouton simple (un seul bit parmi 60..63) : rx_confirm_single ;
 *  - elle RESTE seule : aucune autre trame de la meme telecommande pendant RXC_LONE_HOLD_US.
 *    Une autre telecommande qui parle ne prouve rien : chaque telecommande a sa propre attente
 *    (RXC_LONE_REMOTES a la fois), qui court jusqu'a l'echeance (revue Codex de la PR #196) ;
 *  - la carte n'a rien emis depuis : un ordre de la carte (STOP depuis HA, par exemple) est plus
 *    recent que l'appui en attente, qui est abandonne (rx_lone_drop_held, revue Codex de la PR #196).
 *
 * Une telecommande qui repete (Profalux) garde la garantie de #39 : sa 2e trame arrive ~125 ms
 * apres la 1re, bien avant RXC_LONE_HOLD_US. Identique, la paire confirme et la trame en attente
 * est oubliee ; differente (l'une des deux abimee), aucune n'est livree. Seule une trame
 * restee seule est livree : environ RXC_LONE_HOLD_US de latence, pour les murales seulement.
 * L'echeance est jugee a l'arrivee de la trame suivante, meme si elle tombe pendant la fenetre
 * d'ecoute : une trame de la meme telecommande arrivee apres RXC_LONE_HOLD_US est un appui
 * suivant, et la trame en attente est livree avant elle.
 *
 * Apres une paire confirmee, ou deux trames differentes de la meme telecommande, les trames
 * suivantes d'elle, a moins de RXC_LONE_HOLD_US l'une de l'autre, sont la suite de la meme
 * rafale : jamais mises en attente. Sans cela, une copie abimee (code tournant faux) serait
 * livree comme un appui de plus (vu sur une murale Eveno, trois trames pour un appui ; revue
 * Codex de la PR #196 pour deux trames). Plus tard, jusqu'a RXC_WINDOW_MAX_US (reception
 * clairsemee, repetitions perdues), une trame de la meme telecommande dont le code tournant ne
 * differe que de RXC_COPY_MAX_FLIPS bits au plus est aussi une copie abimee, que l'appui ait ete livre
 * par une paire ou seul : le code tournant
 * d'un nouvel appui est chiffre, il en change ~16 sur 32 ; en tomber a 4 ou moins arrive
 * environ une fois sur 100 000 (somme des C(32,k), k <= 4, sur 2^32). */

/* Une trame dure ~125 ms : 300 ms couvrent la repetition suivante, meme si une est perdue. */
#define RXC_LONE_HOLD_US   300000
/* Copie abimee d'une rafale : au plus 4 bits du code tournant differents (vu : 2 sur le terrain). */
#define RXC_COPY_MAX_FLIPS 4
/* Telecommandes suivies a la fois (attente et rafale), par radio. Au-dela, la plus ancienne
 * sans trame en attente cede sa place. */
#define RXC_LONE_REMOTES   4

typedef struct {
    char    serial[28 + 1];            /* bits 32..59 de la telecommande ("" = place libre) */
    char    bits[RXC_FULL_BITS + 1];   /* trame isolee en attente ("" = aucune) */
    int64_t since_us;                  /* sa reception */
    int8_t  rssi;                      /* son RSSI, livre avec elle */
    char    burst[RXC_CMP_BITS + 1];   /* derniere trame de sa rafale ("" = aucune) */
    int64_t burst_us;                  /* derniere trame vue de cette rafale */
    char    press[RXC_CMP_BITS + 1];   /* son dernier appui CONFIRME ("" = aucun). A part de burst, qu'une
                                        * trame abimee remplace : sa date passerait a l'appui suivant */
    int64_t press_us;                  /* 1re reception de cet appui */
    int64_t press_seen_us;             /* sa derniere trame confirmee */
} rx_remote_t;

/* Un appui isole a livrer. */
typedef struct {
    char    bits[RXC_FULL_BITS + 1];
    int64_t since_us;                  /* sa reception : l'ordre de livraison */
    int8_t  rssi;
} rx_due_t;

typedef struct {
    rx_remote_t remote[RXC_LONE_REMOTES];
    rx_due_t    due[RXC_LONE_REMOTES];   /* appuis restes seuls, du plus ancien au plus recent */
    int         ndue;
    int64_t     lone_us;                 /* moment de l'appui isole rendu en dernier (RXA_LONE, rx_lone_next) */
    int64_t     confirmed_us;            /* moment de l'appui de la derniere trame confirmee (RXA_CONFIRMED) */
} rx_lone_t;

/* Verdicts de rx_accept : des drapeaux, les deux peuvent venir ensemble (une attente echue
 * pendant qu'une autre telecommande confirme sa paire). */
enum {
    RXA_NONE      = 0,   /* rien a livrer */
    RXA_CONFIRMED = 1,   /* la trame presentee confirme la precedente (#39) : la livrer */
    RXA_LONE      = 2,   /* une trame isolee en attente est restee seule : livrer lone_out */
};

void rx_lone_reset(rx_lone_t *l);
/* La carte va emettre : les trames en attente, plus anciennes que son ordre, sont abandonnees. */
void rx_lone_drop_held(rx_lone_t *l);

/* L'appui isole suivant a livrer, du plus ancien au plus recent. false : plus aucun. A appeler jusqu'a
 * false apres chaque RXA_LONE, AVANT de livrer une trame confirmee : elle est plus recente qu'eux. */
bool rx_lone_next(rx_lone_t *l, char *lone_out, int8_t *lone_rssi);

/* Deux telecommandes du meme volet : un appui isole n'est livre qu'apres RXC_LONE_HOLD_US, donc parfois
 * APRES un appui plus recent, confirme entre-temps par une paire. Le suivi s'en tient au dernier appui
 * FAIT, pas au dernier livre. Rend false si l'appui fait a at_us est plus ancien que le dernier applique
 * (*last_us) ; sinon le retient. Les repetitions d'un appui portent le moment de l'appui : acceptees. */
bool rx_press_newer(int64_t *last_us, int64_t at_us);

/* Regle de la trame isolee : 66 bits, telecommande connue, un seul bit de bouton. */
bool rx_confirm_single(const char *bits, int n, bool known_serial);

/* Decision de la tache d'ecoute, a appeler apres CHAQUE fenetre, trame recue ou non (bits NULL
 * ou n < 64 : aucune trame). `known` dit si la telecommande de cette trame est connue (ignore
 * sans trame). Rend des drapeaux, ensemble possibles : RXA_CONFIRMED : livrer la trame presentee ; RXA_LONE : livrer lone_out
 * (RXC_FULL_BITS + 1 octets) et *lone_rssi. Une trame en attente plus vieille que
 * RXC_WINDOW_MAX_US (ecoute en pause) est oubliee, jamais livree en retard. lone_out est le plus
 * ancien des appuis echus ; les autres suivent par rx_lone_next, dans l'ordre de leur reception.
 * Un appui isole (plus ancien) se livre avant la trame confirmee. */
unsigned rx_accept(rx_confirm_t *c, rx_lone_t *l, const char *bits, int n, int8_t rssi,
                   bool known, int64_t now_us, char *lone_out, int8_t *lone_rssi);
