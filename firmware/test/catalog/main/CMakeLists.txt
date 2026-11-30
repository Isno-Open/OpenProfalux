# catalog.c est compile TEL QUEL depuis le firmware : c'est lui qu'on teste.
idf_component_register(SRCS "test_main.c" "../../../main/catalog.c" "../../../main/modulation.c" "../../../main/fixed_code.c"
                       INCLUDE_DIRS "." "../../../main"
                       REQUIRES espressif__cjson)
