# Host tests for the portable engine. Run with:  make -C tests test
CC      ?= cc
SAN     ?= -fsanitize=address,undefined -fno-sanitize-recover=undefined
CFLAGS  ?= -std=c11 -D_POSIX_C_SOURCE=200809L -g -O1 -Wall -Wextra -Wshadow -I../include $(SAN)
SRC_ENG  = ../source/cs_util.c ../source/cs_scan.c ../source/cs_cheats.c ../source/cs_app.c
SRC_TEST = harness.c test_main.c test_values.c test_scan.c test_cheats.c test_app.c

BUILD ?= /tmp/cs_tests_build

all: $(BUILD)/test_main $(BUILD)/json_corpus

$(BUILD)/test_main: $(SRC_ENG) $(SRC_TEST) harness.h ../include/cs_core.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRC_ENG) $(SRC_TEST)

$(BUILD)/json_corpus: $(SRC_ENG) json_corpus.c ../include/cs_core.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRC_ENG) json_corpus.c

test: $(BUILD)/test_main
	$(BUILD)/test_main

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
