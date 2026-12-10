/* Banc de test du protocole Improv serie (improv_codec.c, compile tel quel), sur PC.
 *
 * Les paquets « du client » sont fabriques ici comme @improv-wifi/serial-sdk 3.0.0 les fabrique
 * (writePacketToStream) : entete, type, longueur, donnees, somme, saut de ligne. Les paquets de
 * l'appareil sont relus comme ce client les relit (_processInput, _handleIncomingPacket). */
#include <stdio.h>
#include <string.h>
#include "improv_codec.h"

static int s_fail, s_count;
#define CHECK(cond, what) do { s_count++; if (!(cond)) { s_fail++; printf("ECHEC %s (ligne %d)\n", what, __LINE__); } } while (0)

/* Un paquet du client : rend sa longueur. */
static size_t client_rpc(uint8_t *out, uint8_t cmd, const uint8_t *data, uint8_t len)
{
    size_t n = 0;
    memcpy(out, "IMPROV", 6); n = 6;
    out[n++] = 1; out[n++] = 0x03; out[n++] = (uint8_t)(2 + len);
    out[n++] = cmd; out[n++] = len;
    if (len) memcpy(&out[n], data, len);
    n += len;
    unsigned sum = 0; for (size_t i = 0; i < n; i++) sum += out[i];
    out[n++] = (uint8_t)sum;
    out[n++] = '\n';
    return n;
}

/* Nourrit le parseur ; rend le dernier verdict non nul, et la commande si c'en est une. */
static improv_rx_t feed(improv_parser_t *p, const uint8_t *b, size_t n, improv_command_t *c)
{
    improv_rx_t last = IMPROV_RX_NONE;
    for (size_t i = 0; i < n; i++) {
        improv_rx_t r = improv_parser_feed(p, b[i], c);
        if (r != IMPROV_RX_NONE) last = r;
    }
    return last;
}

/* Relit un flux de l'appareil COMME LE CLIENT (_processInput de serial-sdk 3.0.0, transcrit) :
 * une ligne n'est un paquet que si ses neuf premiers octets commencent par « IMPROV » ; sinon
 * tout est jete jusqu'au saut de ligne suivant. Rend le type du premier paquet valide et copie
 * ses donnees. -1 si le client n'en aurait reconnu aucun. */
static int client_read(const uint8_t *b, size_t n, uint8_t *data, size_t *dlen)
{
    uint8_t line[300]; size_t ln = 0, want = 0;
    int is_improv = -1;   /* -1 : pas encore decide ; 0 : ligne de journal ; 1 : paquet */
    for (size_t i = 0; i < n; i++) {
        uint8_t byte = b[i];
        if (is_improv == 0) {
            if (byte == '\n') is_improv = -1;
            continue;
        }
        if (is_improv == 1) {
            line[ln++] = byte;
            if (ln == want) {
                unsigned sum = 0; for (size_t k = 0; k + 1 < ln; k++) sum += line[k];
                if ((uint8_t)sum != line[ln - 1] || line[6] != 1) return -1;
                *dlen = line[8]; memcpy(data, &line[9], line[8]);
                return line[7];
            }
            continue;
        }
        if (byte == '\n') { ln = 0; continue; }
        line[ln++] = byte;
        if (ln != 9) continue;
        is_improv = memcmp(line, "IMPROV", 6) == 0;
        if (!is_improv) { ln = 0; continue; }
        want = (size_t)9 + line[8] + 1;
    }
    return -1;
}

int main(void)
{
    improv_parser_t p; improv_command_t c; uint8_t pkt[300], out[IMPROV_FRAME_MAX], data[300];
    size_t n, dl;

    /* T1 : la demande d'etat, octet pour octet celle de la specification. */
    improv_parser_init(&p);
    n = client_rpc(pkt, IMPROV_CMD_GET_STATE, NULL, 0);
    const uint8_t expected[] = { 0x49,0x4D,0x50,0x52,0x4F,0x56,0x01,0x03,0x02,0x02,0x00,0xE5,'\n' };
    CHECK(n == sizeof expected && memcmp(pkt, expected, n) == 0, "T1 paquet du client conforme a l'exemple");
    CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_COMMAND && c.cmd == IMPROV_CMD_GET_STATE && c.len == 0, "T1 demande d'etat reconnue");

    /* T2 : le Wi-Fi, avec l'exemple de la specification (12 et 16 caracteres). */
    uint8_t w[64]; size_t wl = 0; char ssid[33], pass[65];
    w[wl++] = 12; memcpy(&w[wl], "MyWirelessAP", 12); wl += 12;
    w[wl++] = 16; memcpy(&w[wl], "mysecurepassword", 16); wl += 16;
    CHECK(wl == 0x1E, "T2 longueur de l'exemple");
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, w, (uint8_t)wl);
    CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_COMMAND && c.cmd == IMPROV_CMD_WIFI_SETTINGS, "T2 commande Wi-Fi reconnue");
    CHECK(improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass), "T2 Wi-Fi lu");
    CHECK(strcmp(ssid, "MyWirelessAP") == 0 && strcmp(pass, "mysecurepassword") == 0, "T2 valeurs exactes");

    /* T3 : reseau ouvert (clef vide), et bornes : 32 et 64 passent, 33 et 65 sont refuses. */
    uint8_t big[140]; char s32[33], p64[65];
    memset(s32, 'a', 32); s32[32] = 0; memset(p64, 'b', 64); p64[64] = 0;
    wl = 0; w[wl++] = 4; memcpy(&w[wl], "Open", 4); wl += 4; w[wl++] = 0;
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, w, (uint8_t)wl); feed(&p, pkt, n, &c);
    CHECK(improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass) && pass[0] == 0, "T3 reseau ouvert");
    wl = 0; big[wl++] = 32; memcpy(&big[wl], s32, 32); wl += 32; big[wl++] = 64; memcpy(&big[wl], p64, 64); wl += 64;
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, big, (uint8_t)wl); feed(&p, pkt, n, &c);
    CHECK(improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass) && strlen(ssid) == 32 && strlen(pass) == 64, "T3 bornes hautes entieres");
    wl = 0; big[wl++] = 33; memset(&big[wl], 'a', 33); wl += 33; big[wl++] = 8; memset(&big[wl], 'b', 8); wl += 8;
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, big, (uint8_t)wl); feed(&p, pkt, n, &c);
    CHECK(!improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass), "T3 nom de 33 octets refuse");
    wl = 0; big[wl++] = 4; memcpy(&big[wl], "Open", 4); wl += 4; big[wl++] = 65; memset(&big[wl], 'b', 65); wl += 65;
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, big, (uint8_t)wl); feed(&p, pkt, n, &c);
    CHECK(!improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass), "T3 clef de 65 octets refusee");

    /* T4 : formes fausses du Wi-Fi : longueurs qui debordent, octets en trop, zero cache. */
    uint8_t bad1[] = { 9, 'a', 'b' };                 /* annonce 9, n'en a que 2 */
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, bad1, sizeof bad1); feed(&p, pkt, n, &c);
    CHECK(!improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass), "T4 longueur qui deborde");
    uint8_t bad2[] = { 1, 'a', 1, 'b', 'X' };         /* un octet en trop */
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, bad2, sizeof bad2); feed(&p, pkt, n, &c);
    CHECK(!improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass), "T4 octets en trop");
    uint8_t bad3[] = { 3, 'a', 0, 'b', 0 };           /* un zero dans le nom */
    n = client_rpc(pkt, IMPROV_CMD_WIFI_SETTINGS, bad3, sizeof bad3); feed(&p, pkt, n, &c);
    CHECK(!improv_parse_wifi(&c, ssid, sizeof ssid, pass, sizeof pass), "T4 zero cache dans une chaine");

    /* T5 : le journal de l'appareil et du bruit autour d'un paquet ne le cachent pas. */
    improv_parser_init(&p);
    const char *noise = "I (123) main: boot\r\nIMPRO pas un paquet\nIIMP";
    CHECK(feed(&p, (const uint8_t *)noise, strlen(noise), &c) == IMPROV_RX_NONE, "T5 le bruit n'est pas une commande");
    n = client_rpc(pkt, IMPROV_CMD_DEVICE_INFO, NULL, 0);
    improv_parser_init(&p);
    feed(&p, (const uint8_t *)"IMPR", 4, &c);          /* entete coupe, puis un vrai paquet */
    CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_COMMAND && c.cmd == IMPROV_CMD_DEVICE_INFO, "T5 paquet reconnu apres un entete coupe");

    /* T6 : somme fausse, version fausse, type qui n'est pas une commande : signales, pas executes. */
    n = client_rpc(pkt, IMPROV_CMD_GET_STATE, NULL, 0); pkt[n - 2] ^= 0x01;
    improv_parser_init(&p); CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_BAD, "T6 somme fausse");
    n = client_rpc(pkt, IMPROV_CMD_GET_STATE, NULL, 0); pkt[6] = 2; pkt[n - 2] += 1;
    improv_parser_init(&p); CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_BAD, "T6 version inconnue");
    n = client_rpc(pkt, IMPROV_CMD_GET_STATE, NULL, 0); pkt[10] = 5; pkt[n - 2] += 5;   /* longueur interne fausse */
    improv_parser_init(&p); CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_BAD, "T6 longueur interne incoherente");
    /* Et le parseur se remet : le paquet suivant passe. */
    n = client_rpc(pkt, IMPROV_CMD_SCAN, NULL, 0);
    CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_COMMAND && c.cmd == IMPROV_CMD_SCAN, "T6 le parseur se remet apres un paquet faux");

    /* T7 : une commande inconnue est rendue telle quelle : c'est a l'appelant de la refuser. */
    n = client_rpc(pkt, 0x7E, NULL, 0);
    CHECK(feed(&p, pkt, n, &c) == IMPROV_RX_COMMAND && c.cmd == 0x7E, "T7 commande inconnue transmise");

    /* T8 : nos paquets, relus comme le client les relit, meme colles a une ligne de journal. */
    uint8_t stream[400]; size_t sn = 0;
    memcpy(stream, "I (5) wifi: demarrage", 21); sn = 21;       /* journal SANS saut de ligne final */
    n = improv_frame_state(out, sizeof out, IMPROV_STATE_READY);
    memcpy(&stream[sn], out, n); sn += n;
    CHECK(client_read(stream, sn, data, &dl) == IMPROV_TYPE_STATE && dl == 1 && data[0] == 0x02, "T8 etat relu par le client, colle a une ligne de journal");
    n = improv_frame_error(out, sizeof out, IMPROV_ERR_UNABLE_TO_CONNECT);
    CHECK(client_read(out, n, data, &dl) == IMPROV_TYPE_ERROR && data[0] == 0x03, "T8 erreur relue par le client");
    CHECK(out[0] == '\n' && out[n - 1] == '\n', "T8 saut de ligne avant et apres");

    /* T9 : un resultat. Informations de l'appareil : quatre chaines, dans l'ordre du protocole. */
    const char *info[] = { "OpenProfalux", "0.2.22", "m5-atom-lite/esp32", "openprofalux-59e1" };
    n = improv_frame_result(out, sizeof out, IMPROV_CMD_DEVICE_INFO, info, 4);
    CHECK(client_read(out, n, data, &dl) == IMPROV_TYPE_RESULT, "T9 resultat relu par le client");
    CHECK(data[0] == IMPROV_CMD_DEVICE_INFO && data[1] == dl - 2, "T9 commande et longueur de liste");
    size_t idx = 2; int k = 0; bool same = true;
    while (idx < (size_t)2 + data[1]) {
        same = same && k < 4 && data[idx] == strlen(info[k]) && memcmp(&data[idx + 1], info[k], data[idx]) == 0;
        idx += data[idx] + 1; k++;
    }
    CHECK(same && k == 4, "T9 les quatre chaines, dans l'ordre");

    /* T10 : liste vide (fin d'un balayage), adresse de redirection, et ce qui ne tient pas. */
    n = improv_frame_result(out, sizeof out, IMPROV_CMD_SCAN, NULL, 0);
    CHECK(client_read(out, n, data, &dl) == IMPROV_TYPE_RESULT && dl == 2 && data[1] == 0, "T10 liste vide");
    const char *url[] = { "http://192.168.1.50/" };
    n = improv_frame_result(out, sizeof out, IMPROV_CMD_WIFI_SETTINGS, url, 1);
    CHECK(client_read(out, n, data, &dl) == IMPROV_TYPE_RESULT && data[2] == 20 && memcmp(&data[3], url[0], 20) == 0, "T10 adresse rendue");
    char huge[201]; memset(huge, 'x', 200); huge[200] = 0;
    const char *two[] = { huge, huge };
    CHECK(improv_frame_result(out, sizeof out, IMPROV_CMD_DEVICE_INFO, two, 2) == 0, "T10 liste trop longue refusee, pas tronquee");
    CHECK(improv_frame_state(out, 5, IMPROV_STATE_READY) == 0, "T10 tampon trop court refuse");

    printf("%d controle(s), %d echec(s)\n", s_count, s_fail);
    return s_fail == 0 ? 0 : 1;
}
