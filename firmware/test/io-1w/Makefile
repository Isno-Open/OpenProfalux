CXX ?= c++
CC ?= cc
IO = ../../main/io
BUILD ?= ../../build-host-io-1w
FLAGS = -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-omit-frame-pointer -Istubs -I$(IO) -I../../main

.PHONY: test
test:
	mkdir -p $(BUILD)
	$(CC) -std=c11 $(FLAGS) -c $(IO)/io_store.c -o $(BUILD)/io_store.o
	$(CC) -std=c11 $(FLAGS) -c ../../main/keeloq.c -o $(BUILD)/keeloq.o
	$(CC) -std=c11 $(FLAGS) -c $(IO)/io_framer.c -o $(BUILD)/io_framer.o
	$(CXX) -std=c++17 $(FLAGS) test_main.cpp $(IO)/iohome_frame.cpp $(IO)/io_send.cpp $(IO)/io_pair.cpp $(BUILD)/keeloq.o $(BUILD)/io_store.o $(BUILD)/io_framer.o -o $(BUILD)/test_io
	$(BUILD)/test_io
