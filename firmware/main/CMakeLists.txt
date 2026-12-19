# board_pins.h est ENGENDRE a la configuration depuis boards/${BOARD}.json, dans
# le dossier de construction : rien d'engendre n'est commis, et changer de carte
# c'est changer une variable, pas un fichier source. boards/ et tools/ vivent a
# la racine du depot, partages avec firmware-capture-test/.
#
# ESP-IDF lit ce fichier une premiere fois en « expansion precoce » dans un autre
# processus CMake : on n'engendre qu'a la vraie configuration.
set(BOARD_JSON "${CMAKE_CURRENT_LIST_DIR}/../../boards/${BOARD}.json")
# BOARD_FILE : une carte HORS de boards/, que ni la CI ni les releases ne voient. Sert a la
# carte de simulation QEMU (firmware/test/qemu/board.json), qui ne doit jamais etre publiee.
if(DEFINED BOARD_FILE AND NOT "${BOARD_FILE}" STREQUAL "")
    set(BOARD_JSON "${BOARD_FILE}")
endif()
set(BOARD_HDR_DIR "${CMAKE_BINARY_DIR}/board")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT EXISTS "${BOARD_JSON}")
        # Les cartes connues sont lues dans boards/, comme en CI : la liste ne peut pas retarder.
        file(GLOB cartes RELATIVE "${CMAKE_CURRENT_LIST_DIR}/../../boards" "${CMAKE_CURRENT_LIST_DIR}/../../boards/*.json")
        list(TRANSFORM cartes REPLACE "\\.json$" "")
        list(JOIN cartes " | " cartes)
        message(FATAL_ERROR "carte inconnue : ${BOARD_JSON} n'existe pas (-DBOARD=${cartes})")
    endif()
    file(MAKE_DIRECTORY "${BOARD_HDR_DIR}")
    execute_process(COMMAND python3 "${CMAKE_CURRENT_LIST_DIR}/../../tools/gen_board.py" "${BOARD_JSON}" "${BOARD_HDR_DIR}/board_pins.h"
                    RESULT_VARIABLE r)
    if(NOT r EQUAL 0)
        message(FATAL_ERROR "gen_board.py a refuse ${BOARD_JSON}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BOARD_JSON}" "${CMAKE_CURRENT_LIST_DIR}/../../tools/gen_board.py")
endif()

# L'interface web est embarquee COMPRESSEE (gzip), envoyee telle quelle (Content-Encoding: gzip, voir
# send_asset). Les .gz sont engendres a la configuration dans le dossier de construction, comme
# board_pins.h ; modifier un fichier de l'interface relance la configuration, donc la compression.
#
# index.html, app.js et style.css sont CONSTRUITS depuis ui/ (Vue + Vite) par tools/build_ui.sh, dans
# ui/dist : rien d'engendre n'est commis. profiles.json (lu aussi par le plugin cloud et les bancs) et le
# manifeste restent des sources dans web/.
set(UI_DIST "${CMAKE_CURRENT_LIST_DIR}/../../ui/dist")
# Le catalogue embarque : celui du projet (web/profiles.json) plus les profils proposes, un par fichier dans
# profiles/ a la racine du depot (tools/assemble_profiles.py, docs/PROFILES.md section 8). Engendre ici, jamais commis.
set(CATALOG_SRC "${CMAKE_CURRENT_LIST_DIR}/web/profiles.json")
set(CONTRIB_DIR "${CMAKE_CURRENT_LIST_DIR}/../../profiles")
set(CATALOG_OUT "${CMAKE_BINARY_DIR}/catalog/profiles.json")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    execute_process(COMMAND python3 "${CMAKE_CURRENT_LIST_DIR}/../../tools/assemble_profiles.py" "${CATALOG_SRC}" "${CONTRIB_DIR}" "${CATALOG_OUT}"
                    RESULT_VARIABLE r)
    if(NOT r EQUAL 0)
        message(FATAL_ERROR "assemble_profiles.py n'a pas pu assembler le catalogue")
    endif()
    file(GLOB CONTRIB_FILES "${CONTRIB_DIR}/*.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CATALOG_SRC}" ${CONTRIB_FILES} "${CONTRIB_DIR}"
                 "${CMAKE_CURRENT_LIST_DIR}/../../tools/assemble_profiles.py")
endif()
set(WEB_SRCS "${UI_DIST}/index.html"
             "${UI_DIST}/style.css"
             "${UI_DIST}/app.js"
             "${CMAKE_CURRENT_LIST_DIR}/web/manifest.webmanifest"
             "${CATALOG_OUT}")
set(WEB_GZ_DIR "${CMAKE_BINARY_DIR}/web")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(f ${WEB_SRCS})
        if(NOT EXISTS "${f}")
            message(FATAL_ERROR "Interface web absente : ${f}\n"
                                "Construis-la d'abord, depuis la racine du depot : tools/build_ui.sh "
                                "(npm s'il est installe, sinon Docker). Voir BUILD.md.")
        endif()
    endforeach()
    execute_process(COMMAND python3 "${CMAKE_CURRENT_LIST_DIR}/../../tools/gzip_web.py" "${WEB_GZ_DIR}" ${WEB_SRCS}
                    RESULT_VARIABLE r)
    if(NOT r EQUAL 0)
        message(FATAL_ERROR "gzip_web.py n'a pas pu compresser l'interface web")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${WEB_SRCS} "${CMAKE_CURRENT_LIST_DIR}/../../tools/gzip_web.py")
endif()

idf_component_register(
    SRCS
        "main.c"
        "cc1101.c"
        "wifi_bridge.c"
        "mqtt_bridge.c"
        "mqtt_subs.c"
        "tls_pool.c"
        "tls_budget.c"
        "memprobe.c"
        "github_tag.c"
        "mqtt_tls_policy.c"
        "ha_update.c"
        "shutters.c"
        "catalog.c"
        "modulation.c"
        "fixed_code.c"
        "step_cycle.c"
        "remote_battery.c"
        "cfg_store.c"
        "launcher_wifi.c"
        "cfg_model.c"
        "keeloq.c"
        "keeloq_decode.c"
        "somfy_rts.c"
        "somfy_tx.c"
        "mdns_name.c"
        "captive_dns.c"
        "enrol_gate.c"
        "enrol_tx.c"
        "net_watch.c"
        "freq_sweep.c"
        "rx_confirm.c"
        "pfx_keys.c"
        "pfx_enrol.c"
        "virt_counter.c"
        "web_ui.c"
        "req_guard.c"
        "ota.c"
        "ota_rollback.c"
        "sched.c"
        "sched_task.c"
        "sched_text.c"
        "json_out.c"
        "mqtt_rx.c"
        "cloud_topic.c"
        "cover_attrs.c"
        "cloud_enroll.c"
        "radio.c"
        "rf_capture.c"
        "radio_profile.c"
        "log_ring.c"
        "crash_trace.c"
        "cloud_grant.c"
    INCLUDE_DIRS "." "${BOARD_HDR_DIR}"
    EMBED_FILES
        "${WEB_GZ_DIR}/index.html.gz"
        "${WEB_GZ_DIR}/style.css.gz"
        "${WEB_GZ_DIR}/app.js.gz"
        "${WEB_GZ_DIR}/manifest.webmanifest.gz"
        "${WEB_GZ_DIR}/profiles.json.gz"
        "web/icon-192.png"
    # Le catalogue EN CLAIR, que le firmware lit au demarrage (catalog.c) ; sa copie .gz est servie.
    EMBED_TXTFILES
        "${CATALOG_OUT}"
    REQUIRES
        nvs_flash
        bootloader_support   # bootloader_random_enable : graine des horaires, tiree avant le Wi-Fi (sched_task.c)
        spiffs
        esp_wifi
        esp_netif
        lwip
        esp_eth
        esp_event
        mqtt
        espressif__cjson
        driver
        esp_driver_spi
        esp_driver_gpio
        esp_driver_rmt
        esp_http_server
        app_update
        esp_https_ota
        esp_http_client
        esp-tls
        mbedtls
)
# Trace du dernier plantage (crash_trace.c) : l'editeur de liens fait passer l'appel du gestionnaire de
# panique d'ESP-IDF par __wrap_esp_panic_handler, qui note la trace avant de lui rendre la main.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
