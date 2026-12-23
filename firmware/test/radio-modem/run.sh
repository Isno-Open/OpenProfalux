#!/bin/sh
# Banc radio-modem : engendre la liste des profils, compile, execute. Rend 1 au premier echec.
set -eu
cd "$(dirname "$0")"
python3 gen_profiles.py ../../main/web/profiles.json main/profiles.gen.h
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address -g \
   -I main -I ../../main main/test_main.c ../../main/cc1101_modem.c ../../main/radio_profile.c \
   -o radio_modem_host_test
./radio_modem_host_test
