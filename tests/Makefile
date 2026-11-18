# Host-side tests for the portable core (no 3DS toolchain needed).  Usage:  make -C tests test
# If AddressSanitizer crashes at start-up (DEADLYSIGNAL, seen in some Docker/WSL setups), run it
# without sanitizers:  make -C tests test SAN=
CC    ?= cc
ROOT  := $(abspath ..)
CORE  := $(ROOT)/src/core
CJSON := $(ROOT)/third_party/cjson
BUILD := build
SAN   := -fsanitize=address,undefined -fno-sanitize-recover=all
DEFS  := -DCJSON_NESTING_LIMIT=32 -DBB_FIXTURE_DIR=\"$(ROOT)/tests/fixtures\"
TESTS := test_core_basics test_files_library test_json_config test_api_transfer

.PHONY: test clean
test: $(TESTS)

$(TESTS): %: unit/%.c
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -O1 -g $(SAN) $(DEFS) -I$(CORE) -I$(CJSON) $< $(wildcard $(CORE)/*.c) $(CJSON)/cJSON.c -lm -o $(BUILD)/$@
	./$(BUILD)/$@

clean:
	rm -rf $(BUILD)
