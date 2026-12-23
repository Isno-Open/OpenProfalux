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
# L'ecran qu'on peut brancher sur le mikroBUS (une Click) : declare a part, parce qu'il se branche sur
# toute carte qui a un mikroBUS. gen_board.py croise ses roles avec les broches du mikroBUS de la carte.
set(DISPLAY_JSON "${CMAKE_CURRENT_LIST_DIR}/../../boards/mikrobus/oled-c.json")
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
                            "${DISPLAY_JSON}"
                    RESULT_VARIABLE r)
    if(NOT r EQUAL 0)
        message(FATAL_ERROR "gen_board.py a refuse ${BOARD_JSON}")
    endif()
    # Le meme chemin, ecrit pareil, que celui donne a OpenIsnoClick (../CMakeLists.txt) : ninja refuse deux ecritures.
    get_filename_component(BOARD_JSON "${BOARD_JSON}" ABSOLUTE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BOARD_JSON}" "${DISPLAY_JSON}" "${CMAKE_CURRENT_LIST_DIR}/../../tools/gen_board.py")
    # rx_frames.h : depuis le catalogue des protocoles et la carte, le plan de l'ecoute permanente
    # (decodeurs par radio, reglage d'ecoute) et la plus courte trame de la radio 0, dont rx_dma.h
    # deduit le decoupage DMA. Engendre a cote de board_pins.h.
    set(RX_PROFILES_JSON "${CMAKE_CURRENT_LIST_DIR}/web/profiles.json")
    execute_process(COMMAND python3 "${CMAKE_CURRENT_LIST_DIR}/../../tools/gen_rx_frames.py" "${RX_PROFILES_JSON}" "${BOARD_JSON}" "${BOARD_HDR_DIR}/rx_frames.h"
                    RESULT_VARIABLE r)
    if(NOT r EQUAL 0)
        message(FATAL_ERROR "gen_rx_frames.py a refuse ${RX_PROFILES_JSON}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RX_PROFILES_JSON}" "${BOARD_JSON}" "${CMAKE_CURRENT_LIST_DIR}/../../tools/gen_rx_frames.py")
endif()

# L'interface web est embarquee COMPRESSEE (gzip), envoyee telle quelle (Content-Encoding: gzip, voir
# send_asset). Les .gz sont engendres a la configuration dans le dossier de construction, comme
# board_pins.h ; modifier un fichier de l'interface relance la configuration, donc la compression.
#
# index.html, app.js et style.css sont CONSTRUITS depuis ui/ (Vue + Vite) par tools/build_ui.sh, dans
# ui/dist : rien d'engendre n'est commis. profiles.json (lu aussi par le plugin cloud et les bancs) et le
# manifeste restent des sources dans web/.
set(UI_DIST "${CMAKE_CURRENT_LIST_DIR}/../../ui/dist")
set(WEB_SRCS "${UI_DIST}/index.html"
             "${UI_DIST}/style.css"
             "${UI_DIST}/app.js"
             "${CMAKE_CURRENT_LIST_DIR}/web/manifest.webmanifest"
             "${CMAKE_CURRENT_LIST_DIR}/web/profiles.json")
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
        "cc1101_modem.c"
        "rx_stream.c"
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
        "remote_battery.c"
        "cfg_store.c"
        "launcher_wifi.c"
        "status_led.c"
        "status_led_target.c"
        "cfg_model.c"
        "keeloq.c"
        "keeloq_decode.c"
        "somfy_rts.c"
        "somfy_tx.c"
        "came_tx.c"
        "came_frame.c"
        "rx_decoders.c"
        "mdns_name.c"
        "captive_dns.c"
        "enrol_gate.c"
        "enrol_remote.c"
        "pfx_buttons.c"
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
        "io/iohome_frame.cpp"
        "io/iohome_crypto.cpp"
        "io/io_radio.c"
        "io/io_unframer.c"
        "io/io_framer.c"
        "io/io_send.cpp"
        "io/io_store.c"
        "io/io_backup.c"
        "io/io_trace.c"
        "io/io_pair.cpp"
        "click.c"
        "display.c"
        "display_view.c"
        "display_png.c"
        "font5x7.c"
    INCLUDE_DIRS "." "io" "${BOARD_HDR_DIR}"
    EMBED_FILES
        "${WEB_GZ_DIR}/index.html.gz"
        "${WEB_GZ_DIR}/style.css.gz"
        "${WEB_GZ_DIR}/app.js.gz"
        "${WEB_GZ_DIR}/manifest.webmanifest.gz"
        "${WEB_GZ_DIR}/profiles.json.gz"
        "web/icon-192.png"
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
        esp_driver_ledc   # LED d'etat RGB (status_led_target.c)
        esp_lcd              # ecran du mikroBUS : esp_lcd_panel_io_spi gere CS et D/C (display.c)
        openisnoclick        # carte Click du mikroBUS (sous-module click/)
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
