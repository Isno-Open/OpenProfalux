/* Ce que la carte Click dit a Home Assistant (click_text.c), sur PC. */
#include <stdio.h>
#include <string.h>

#include "click_text.h"

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail = 1; printf("ECHEC l.%d : ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
#define SAME(got, want) CHECK(strcmp(got, want) == 0, "\n  %s\nattendu\n  %s", got, want)

int main(void) {
    click_measure_t m = { .label = "Luminosité", .unit = "lx", .device_class = "illuminance", .state_class = "measurement", .precision = 0, .value = 412.6f };
    char topic[CLICK_TOPIC_MAX], config[CLICK_CONFIG_MAX], text[CLICK_VALUE_MAX], small[20];
    click_slug("click.illuminance", m.slug, sizeof m.slug);
    SAME(m.slug, "illuminance");
    CHECK(click_topic("salon", m.slug, topic, sizeof topic), "topic");
    SAME(topic, "openprofalux/salon/click/illuminance");
    CHECK(click_topic("salon", NULL, topic, sizeof topic), "etat");
    SAME(topic, "openprofalux/salon/click/status");
    CHECK(click_config_topic("Boîtier 2", m.slug, topic, sizeof topic), "decouverte");
    CHECK(strncmp(topic, "homeassistant/sensor/openprofalux_", 34) == 0 && !strpbrk(topic, " î"), "%s", topic);
    CHECK(!click_topic("salon", m.slug, small, sizeof small) && !click_config_topic("salon", m.slug, small, sizeof small), "topic coupe accepte");

    CHECK(click_config("salon", "Salon", "Ambient 6 Click", "MIKROE-3444", &m, config, sizeof config) == strlen(config), "longueur");
    SAME(config, "{\"name\":\"Luminosité\",\"unique_id\":\"openprofalux_salon_click_illuminance\",\"object_id\":\"openprofalux_salon_click_illuminance\","
                 "\"state_topic\":\"openprofalux/salon/click/illuminance\",\"device_class\":\"illuminance\",\"state_class\":\"measurement\",\"unit_of_measurement\":\"lx\","
                 "\"availability_mode\":\"all\",\"availability\":[{\"topic\":\"openprofalux/salon/status\"},{\"topic\":\"openprofalux/salon/click/status\"}],"
                 "\"device\":{\"identifiers\":[\"openprofalux_salon_click\"],\"name\":\"Salon, Ambient 6 Click\",\"manufacturer\":\"MikroElektronika\","
                 "\"model\":\"Ambient 6 Click\",\"model_id\":\"MIKROE-3444\",\"via_device\":\"openprofalux\"}}");
    CHECK(click_config("salon", "Salon", "Ambient 6 Click", "MIKROE-3444", &m, config, 200) == 0, "annonce coupee acceptee");
    /* Une mesure sans classe ni unite : les champs sont absents, pas vides (HA les refuserait). */
    click_measure_t plain = { .slug = "qvar", .label = "Qvar", .diagnostic = true };
    CHECK(click_config("salon", "Salon", "X", "MIKROE-1", &plain, config, sizeof config), "annonce");
    CHECK(!strstr(config, "device_class") && !strstr(config, "unit_of") && !strstr(config, "state_class") && strstr(config, "\"entity_category\":\"diagnostic\""), "%s", config);

    click_value(&m, text, sizeof text);
    SAME(text, "413");
    m.precision = 2; m.value = -12.345f;
    click_value(&m, text, sizeof text);
    SAME(text, "-12.35");

    char list[24] = "";
    CHECK(!click_listed(list, "a") && click_list_add(list, sizeof list, "temperature") && click_list_add(list, sizeof list, "humidity"), "liste");
    SAME(list, "temperature,humidity");
    CHECK(click_list_add(list, sizeof list, "humidity"), "deja la");
    SAME(list, "temperature,humidity");
    CHECK(click_listed(list, "temperature") && click_listed(list, "humidity") && !click_listed(list, "temp") && !click_listed(list, "humidity2"), "recherche");
    CHECK(!click_list_add(list, sizeof list, "pressure"), "liste pleine");
    SAME(list, "temperature,humidity");
    if (!s_fail) puts("click : OK");
    return s_fail;
}
