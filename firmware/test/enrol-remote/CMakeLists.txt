# Banc de test de enrol_remote (telecommande d'origine entendue pendant un enrolement), sur PC.
# enrol_remote.c et pfx_buttons.c sont PURS : un simple gcc/clang suffit. Voir README.md.
cmake_minimum_required(VERSION 3.16)
project(enrol_remote_host_test C)

add_executable(enrol_remote_host_test
    main/test_main.c
    ../../main/enrol_remote.c
    ../../main/pfx_buttons.c)
target_include_directories(enrol_remote_host_test PRIVATE main ../../main)
target_compile_options(enrol_remote_host_test PRIVATE
    -std=gnu11 -Wall -Wextra -Wno-unused-parameter
    -fsanitize=address -fno-omit-frame-pointer -g)
target_link_options(enrol_remote_host_test PRIVATE -fsanitize=address)
