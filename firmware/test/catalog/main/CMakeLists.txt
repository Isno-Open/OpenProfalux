# catalog.c est compile TEL QUEL depuis le firmware : c'est lui qu'on teste.
idf_component_register(SRCS "test_main.c" "../../../main/catalog.c" "../../../main/modulation.c" "../../../main/fixed_code.c"
                       INCLUDE_DIRS "." "../../../main"
                       REQUIRES espressif__cjson)
# Le quartz de la radio, tel que la puce le declare : le meme fichier que gen_board.py lit pour le firmware.
file(READ "${CMAKE_CURRENT_LIST_DIR}/../../../../boards/chips/cc1101.json" CHIP_JSON)
string(JSON CC1101_XOSC_KHZ GET "${CHIP_JSON}" xosc_khz)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../../../../boards/chips/cc1101.json")
target_compile_definitions(${COMPONENT_LIB} PRIVATE CC1101_XOSC_KHZ=${CC1101_XOSC_KHZ})
