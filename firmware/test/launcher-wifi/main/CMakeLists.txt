# launcher_wifi.c est compile TEL QUEL depuis le firmware : c'est lui qu'on teste.
idf_component_register(SRCS "test_main.c"
                            "../../../main/launcher_wifi.c"
                       INCLUDE_DIRS "." "../../../main"
                       REQUIRES nvs_flash esp_partition)
