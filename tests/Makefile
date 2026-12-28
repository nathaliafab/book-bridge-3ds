# Host-side tests for the portable core (no 3DS toolchain needed).  Usage:  make -C tests test
# If AddressSanitizer crashes at start-up (DEADLYSIGNAL, seen in some Docker/WSL setups), run it
# without sanitizers:  make -C tests test SAN=
CC    ?= cc
ROOT  := $(abspath ..)
CORE  := $(ROOT)/src/core
CJSON := $(ROOT)/third_party/cjson
QUIRC := $(ROOT)/third_party/quirc
STB   := $(ROOT)/third_party/stb
BUILD := build
SAN   := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-sanitize=nonnull-attribute  # quirc v1.2 memcpy(NULL, 0)
DEFS  := -DCJSON_NESTING_LIMIT=32 -DBB_FIXTURE_DIR=\"$(ROOT)/tests/fixtures\"
VENDOR_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(notdir $(CJSON)/cJSON.c $(wildcard $(QUIRC)/*.c)))
TESTS := test_core_basics test_files_library test_json_config test_api_transfer test_qr test_progress test_epub_meta test_release

.PHONY: test clean
test: $(TESTS)

# vendored code is built apart, without warnings
vpath %.c $(CJSON) $(QUIRC)
$(BUILD)/%.o: %.c
	@mkdir -p $(BUILD)
	$(CC) -w -std=c11 -O1 -g $(SAN) $(DEFS) -I$(CJSON) -I$(QUIRC) -c $< -o $@

$(TESTS): %: unit/%.c $(VENDOR_OBJ)
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -O1 -g $(SAN) $(DEFS) -I$(CORE) -I$(CJSON) -I$(QUIRC) -I$(STB) $< $(wildcard $(CORE)/*.c) $(VENDOR_OBJ) -lm -lz -o $(BUILD)/$@
	./$(BUILD)/$@

clean:
	rm -rf $(BUILD)
