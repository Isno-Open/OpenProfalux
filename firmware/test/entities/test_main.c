/* La valeur des entites : chacune d'entities.yaml a une valeur, ou figure dans la liste de celles qui n'en ont pas encore. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "entities.h"
#include "oic.h"   /* engendre depuis entities.yaml et la declaration de la Super */

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail = 1; printf("ECHEC l.%d : ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

/* Declarees, pas encore donnees : une vue qui les montre resterait vide. A vider peu a peu. */
static const char *const NOT_YET[] = {
    "radio.listening", "rx.last.serial", "rx.last.code", "shutter.", "remote.", "schedule.", "network.ssid", "mqtt.", "cloud.", "device.",
};
static entities_state_t s = {
    .box = {
        .net = BOX_NET_CONNECTED, .ip = "192.168.1.42", .host = "openprofalux",
        .has_cmd = true, .cmd_name = "Salon", .action = BOX_ACTION_CLOSE, .cmd_time = 1798000000, .cmd_uptime_s = 100,
        .shutter = { .radio = 0, .closed_pct = 30, .move = BOX_MOVE_CLOSING, .origin = BOX_ORIGIN_TX },
        .frame = { .has = true, .radio = 1, .proto = BOX_PROTO_SOMFY_RTS, .name = "Cuisine", .action = BOX_ACTION_OPEN, .button = 4, .rssi_dbm = -61 },
        .frame_time = 1798000060, .frame_uptime_s = 160,
    },
    .rssi = -55,
    .radios = { { "868", true, -90, true, 868350 }, { "433", true, -80, true, 433920 } }, .radio_count = 2,
};
static bool get(const char *entity, oic_value_t *v) { *v = (oic_value_t){ 0 }; return entities_value(&s, entity, v); }
static float number(const char *entity) { oic_value_t v; return get(entity, &v) ? v.number : NAN; }
static bool says(const char *entity, const char *want) { oic_value_t v; return get(entity, &v) && strcmp(v.text, want) == 0; }
/* Le mot que verra le pilote : le rang, lu dans les `values` declarees. */
static bool word(const char *entity, const char *want) {
    oic_value_t v;
    for (size_t i = 0; i < OIC_FIRMWARE_ENTITY_COUNT; i++) {
        const oic_entity_t *e = &OIC_FIRMWARE_ENTITIES[i];
        if (strcmp(e->name, entity) == 0) return get(entity, &v) && v.number < e->value_count && strcmp(e->values[(int)v.number], want) == 0;
    }
    return false;
}
static bool later(const char *name) {
    for (size_t i = 0; i < sizeof NOT_YET / sizeof NOT_YET[0]; i++) if (strncmp(name, NOT_YET[i], strlen(NOT_YET[i])) == 0) return true;
    return false;
}

int main(void) {
    setenv("TZ", "UTC0", 1);
    for (size_t i = 0; i < OIC_FIRMWARE_ENTITY_COUNT; i++) {
        oic_value_t v;
        const char *name = OIC_FIRMWARE_ENTITIES[i].name;
        const bool given = get(name, &v);
        CHECK(given != later(name), "%s : %s", name, given ? "donnee, a retirer de NOT_YET" : "declaree, mais entities.c ne la donne pas");
    }
    CHECK(OIC_FIRMWARE_ENTITY_COUNT > 0 && strcmp(OIC_FIRMWARE, "openprofalux") == 0, "le nom que cherche le pilote d'un ecran");
    CHECK(number("radio.868.rssi") == -90 && number("radio.433.rssi") == -80 && fabsf(number("radio.433.frequency") - 433.92f) < 0.001f, "chaque radio a son niveau");
    CHECK(says("rx.last.band", "433") && says("order.band", "868"), "chaque bande a sa place");
    CHECK(says("rx.last.shutter", "Cuisine") && says("order.shutter", "Salon"), "les noms");
    CHECK(number("order.opening") == 70, "une ouverture, pas une fermeture : %g", number("order.opening"));
    CHECK(number("rx.last.button") == 4 && number("rx.last.rssi") == -61 && number("network.rssi") == -55, "les nombres");
    CHECK(says("order.time", "04:26") && says("rx.last.time", "04:27"), "l'heure se dit");
    CHECK(number("order.time") == 101 && number("rx.last.time") == 161, "et change a chaque evenement");

    /* L'ordre tel qu'il circule, et le sens du volet. */
    CHECK(box_action_from_cmd(SH_CMD_UP) == BOX_ACTION_OPEN && box_action_from_cmd(SH_CMD_DOWN) == BOX_ACTION_CLOSE
          && box_action_from_cmd(SH_CMD_STOP) == BOX_ACTION_STOP && box_action_from_cmd(SH_CMD_POS) == BOX_ACTION_POSITION, "chaque ordre a son action");
    CHECK(box_action_from_cmd("prog") == BOX_ACTION_NONE && box_action_from_cmd(NULL) == BOX_ACTION_NONE, "une programmation n'est pas un ordre de mouvement");
    CHECK(box_move_from_dir(+1) == BOX_MOVE_OPENING && box_move_from_dir(-1) == BOX_MOVE_CLOSING && box_move_from_dir(0) == BOX_MOVE_STILL, "le sens du volet");

    /* Les rangs suivent les listes d'entities.yaml. */
    static const char *const ACTIONS[] = { "none", "open", "close", "stop", "position" }, *const PROTOCOLS[] = { "none", "keeloq", "somfy_rts", "came_top432" },
                             *const NETS[] = { [BOX_NET_SETUP] = "setup", [BOX_NET_SEARCHING] = "searching", [BOX_NET_CONNECTED] = "connected", [BOX_NET_FALLBACK] = "fallback" };
    static const box_action_t A[] = { BOX_ACTION_NONE, BOX_ACTION_OPEN, BOX_ACTION_CLOSE, BOX_ACTION_STOP, BOX_ACTION_POSITION };
    static const box_proto_t P[] = { BOX_PROTO_NONE, BOX_PROTO_KEELOQ, BOX_PROTO_SOMFY_RTS, BOX_PROTO_CAME_TOP432 };
    for (int i = 0; i < 5; i++) { s.box.action = s.box.frame.action = A[i]; CHECK(word("order.action", ACTIONS[i]) && word("rx.last.action", ACTIONS[i]), "action %s", ACTIONS[i]); }
    for (int i = 0; i < 4; i++) { s.box.frame.proto = P[i]; CHECK(word("rx.last.protocol", PROTOCOLS[i]), "protocole %s", PROTOCOLS[i]); }
    for (int i = 0; i < 4; i++) { s.box.net = (box_net_t)i; CHECK(word("network.state", NETS[i]), "reseau %s", NETS[i]); }
    CHECK(word("order.move", "closing") && word("order.origin", "sent"), "mouvement et origine");
    s.box.shutter.move = BOX_MOVE_OPENING; s.box.shutter.origin = BOX_ORIGIN_RX;
    CHECK(word("order.move", "opening") && word("order.origin", "remote"), "mouvement et origine, l'autre sens");

    /* Ce qui manque se dit, rien n'est invente. */
    s.radios[0].heard = false; s.box.shutter.closed_pct = -1; s.box.shutter.radio = -1; s.box.frame.name[0] = 0; s.box.ip[0] = 0; s.rssi = 0; s.box.cmd_time = 5;
    CHECK(isnan(number("radio.868.rssi")) && !isnan(number("radio.433.rssi")), "une radio qui n'ecoute pas");
    CHECK(isnan(number("order.opening")) && isnan(number("order.band")), "une centrale n'a pas de position");
    CHECK(isnan(number("rx.last.shutter")) && isnan(number("network.address")) && isnan(number("network.rssi")), "textes vides, Wi-Fi absent");
    CHECK(says("order.time", ""), "l'heure ne se dit pas avant que l'horloge soit reglee");
    s.box.frame.has = s.box.has_cmd = false;
    CHECK(isnan(number("rx.last.rssi")) && isnan(number("rx.last.action")) && isnan(number("order.move")), "rien recu, rien commande");
    CHECK(isnan(number("radio.915.rssi")) && isnan(number("nothing")), "entite inconnue");
    if (!s_fail) puts("Entites : OK");
    return s_fail;
}
