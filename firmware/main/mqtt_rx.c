/* mqtt_rx : voir mqtt_rx.h. */
#include "mqtt_rx.h"

#include <stdlib.h>
#include <string.h>

void mqtt_rx_release(mqtt_rx_t *a) {
    if (!a) return;
    free(a->buf); free(a->topic);
    a->buf = NULL; a->topic = NULL; a->total = a->got = 0; a->skipping = false;
}

mqtt_rx_rc_t mqtt_rx_feed(mqtt_rx_t *a, const char *topic, int tlen, const char *data, int dlen,
                          int offset, int total, int max) {
    if (!a || dlen < 0 || offset < 0 || total < 0) return MQTT_RX_DROP;
    if (offset == 0 && dlen == total) {   /* un seul morceau : rien a garder (un eventuel reste orphelin part) */
        mqtt_rx_release(a);
        return MQTT_RX_PASS;
    }
    if (offset == 0) {                    /* premier morceau d'un message decoupe : il porte le topic */
        mqtt_rx_release(a);
        if (!topic || tlen <= 0 || tlen >= MQTT_RX_TOPIC_LEN || total > max || dlen > total) { a->skipping = true; return MQTT_RX_DROP; }
        a->buf = malloc((size_t)total + 1);
        a->topic = malloc((size_t)tlen + 1);
        if (!a->buf || !a->topic) { mqtt_rx_release(a); a->skipping = true; return MQTT_RX_DROP; }
        memcpy(a->topic, topic, (size_t)tlen); a->topic[tlen] = '\0';
        a->total = total;
    } else if (a->skipping || !a->buf || offset != a->got || total != a->total) {
        /* suite d'un message ignore, ou morceau sans debut ni ordre attendu : on n'invente rien */
        if (!a->skipping) mqtt_rx_release(a);
        return MQTT_RX_DROP;
    }
    if (dlen > a->total - a->got) { mqtt_rx_release(a); return MQTT_RX_DROP; }
    memcpy(a->buf + a->got, data, (size_t)dlen);
    a->got += dlen;
    if (a->got < a->total) return MQTT_RX_WAIT;
    a->buf[a->total] = '\0';
    return MQTT_RX_DONE;
}
