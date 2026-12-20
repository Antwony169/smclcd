# Firmware for the Supermicro USB LCD panel (AT89C5131A).
#
#   make            production build (SDCC)  -> build/firmware.hex
#   make DEV=1      development build        -> build-dev/firmware.hex
#   make test       Unity tests on the host (gcc, sanitizers), both flavours
#   make check      format check, cppcheck, MISRA (both flavours), tests
#   make format     apply clang-format to src/ and test/ (not test/unity/)
#
# The code is kept within 16 KB (--code-size), so it also fits an
# AT89C5130A (the chip markings on the panels are painted over).

SDCC     ?= sdcc
PACKIHX  ?= packihx
HOST_CC  ?= gcc
DEV      ?= 0

ifeq ($(DEV),1)
BUILD := build-dev
else
BUILD := build
endif

CFLAGS  := -mmcs51 --model-small --std-sdcc11 --opt-code-size -DFW_DEV=$(DEV)
LDFLAGS := -mmcs51 --model-small --code-size 0x4000 --iram-size 256 --xram-loc 0 --xram-size 0x400
# main first: it holds main() and the interrupt vectors.
SRCS    := src/main.c src/tick.c src/backlight.c src/dimmer.c src/control.c src/clock.c src/bigfont.c src/idle.c src/board.c src/lcd.c src/usb.c \
           src/proto.c src/reports.c src/keys.c
RELS    := $(patsubst src/%.c,$(BUILD)/%.rel,$(SRCS))
HDRS    := $(wildcard src/*.h)

# Host tests: the hardware-independent modules, with fakes for lcd, board and
# backlight.
HOST_CFLAGS := -std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion \
               -Wformat=2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
               -Isrc -Itest -Itest/unity
UNITY_CFLAGS := -std=c11 -g -fsanitize=address,undefined -Itest/unity
TEST_DIR := build-test
TESTS    := test_reports test_keys test_dimmer test_control test_clock test_bigfont test_idle test_proto \
            test_identity
TEST_BINS := $(foreach t,$(TESTS),$(TEST_DIR)/$(t) $(TEST_DIR)/$(t)_dev)

FORMAT_FILES := $(wildcard src/*.c src/*.h test/*.c test/*.h)
CPPCHECK_FILES := $(wildcard src/*.c)

all: $(BUILD)/firmware.hex

$(BUILD):
	mkdir -p $@

$(BUILD)/%.rel: src/%.c $(HDRS) | $(BUILD)
	$(SDCC) $(CFLAGS) -c -o $@ $<

$(BUILD)/firmware.ihx: $(RELS)
	$(SDCC) $(LDFLAGS) -o $@ $(RELS)

$(BUILD)/firmware.hex: $(BUILD)/firmware.ihx
	$(PACKIHX) < $< > $@
	@grep -E "ROM/EPROM/FLASH|^Stack starts" $(BUILD)/firmware.mem | tr -s ' '

# ---- host tests ----

$(TEST_DIR):
	mkdir -p $@

$(TEST_DIR)/unity.o: test/unity/unity.c | $(TEST_DIR)
	$(HOST_CC) $(UNITY_CFLAGS) -c -o $@ $<

$(TEST_DIR)/test_reports: test/test_reports.c src/reports.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ test/test_reports.c src/reports.c $(TEST_DIR)/unity.o
$(TEST_DIR)/test_reports_dev: test/test_reports.c src/reports.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ test/test_reports.c src/reports.c $(TEST_DIR)/unity.o

$(TEST_DIR)/test_keys: test/test_keys.c src/keys.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ test/test_keys.c src/keys.c $(TEST_DIR)/unity.o
$(TEST_DIR)/test_keys_dev: test/test_keys.c src/keys.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ test/test_keys.c src/keys.c $(TEST_DIR)/unity.o

$(TEST_DIR)/test_dimmer: test/test_dimmer.c src/dimmer.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ test/test_dimmer.c src/dimmer.c $(TEST_DIR)/unity.o
$(TEST_DIR)/test_dimmer_dev: test/test_dimmer.c src/dimmer.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ test/test_dimmer.c src/dimmer.c $(TEST_DIR)/unity.o

$(TEST_DIR)/test_control: test/test_control.c src/control.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ test/test_control.c src/control.c $(TEST_DIR)/unity.o
$(TEST_DIR)/test_control_dev: test/test_control.c src/control.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ test/test_control.c src/control.c $(TEST_DIR)/unity.o

$(TEST_DIR)/test_clock: test/test_clock.c src/clock.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ test/test_clock.c src/clock.c $(TEST_DIR)/unity.o
$(TEST_DIR)/test_clock_dev: test/test_clock.c src/clock.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ test/test_clock.c src/clock.c $(TEST_DIR)/unity.o

$(TEST_DIR)/test_bigfont: test/test_bigfont.c src/bigfont.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ test/test_bigfont.c src/bigfont.c $(TEST_DIR)/unity.o
$(TEST_DIR)/test_bigfont_dev: test/test_bigfont.c src/bigfont.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ test/test_bigfont.c src/bigfont.c $(TEST_DIR)/unity.o

$(TEST_DIR)/test_identity: test/test_identity.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ test/test_identity.c $(TEST_DIR)/unity.o
$(TEST_DIR)/test_identity_dev: test/test_identity.c $(HDRS) $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ test/test_identity.c $(TEST_DIR)/unity.o

IDLE_SRCS := test/test_idle.c test/fakes.c src/idle.c src/clock.c src/bigfont.c
$(TEST_DIR)/test_idle: $(IDLE_SRCS) $(HDRS) test/fakes.h $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ $(IDLE_SRCS) $(TEST_DIR)/unity.o
$(TEST_DIR)/test_idle_dev: $(IDLE_SRCS) $(HDRS) test/fakes.h $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ $(IDLE_SRCS) $(TEST_DIR)/unity.o

PROTO_SRCS := test/test_proto.c test/fakes.c src/proto.c src/control.c src/clock.c src/reports.c
$(TEST_DIR)/test_proto: $(PROTO_SRCS) $(HDRS) test/fakes.h $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=0 -o $@ $(PROTO_SRCS) $(TEST_DIR)/unity.o
$(TEST_DIR)/test_proto_dev: $(PROTO_SRCS) $(HDRS) test/fakes.h $(TEST_DIR)/unity.o
	$(HOST_CC) $(HOST_CFLAGS) -DFW_DEV=1 -o $@ $(PROTO_SRCS) $(TEST_DIR)/unity.o

test: $(TEST_BINS)
	@set -e; for t in $(TEST_BINS); do echo "== $$t"; ./$$t; done

# ---- checks ----

format-check:
	clang-format --style=file --dry-run --Werror $(FORMAT_FILES)

format:
	clang-format --style=file -i $(FORMAT_FILES)

# SDCC's keywords are defined away for cppcheck, and test/analysis/ stands in
# for SDCC's chip header (registers as volatile objects). Both flavours are
# checked.
CPPCHECK := cppcheck --enable=warning,style,performance,portability --error-exitcode=1 \
            --inline-suppr --std=c11 --suppress=missingIncludeSystem \
            -D__code= -D__xdata= -D__asm= -D__endasm= -Itest/analysis -Isrc

cppcheck:
	$(CPPCHECK) -DFW_DEV=0 $(CPPCHECK_FILES)
	$(CPPCHECK) -DFW_DEV=1 $(CPPCHECK_FILES)

# MISRA C:2012 check of both flavours; the rules we do not follow are listed,
# with reasons, in docs/MISRA-DEVIATIONS.md and suppressed here.
MISRA_DEVIATIONS := --suppress=misra-c2012-15.5
# Tool setting, not a deviation: cppcheck lists the macros of headers that are
# only included in the other flavour (inside a switched-off #if) and the addon
# then calls them unused (rule 2.5). Each run skips 2.5 in exactly those headers.
MISRA_PROD_ONLY := --suppress=misra-c2012-2.5:src/bootloader.h --suppress=misra-c2012-2.5:src/log_events.h
MISRA_DEV_ONLY  := --suppress=misra-c2012-2.5:src/watchdog.h
misra:
	$(CPPCHECK) --addon=misra $(MISRA_DEVIATIONS) $(MISRA_PROD_ONLY) -DFW_DEV=0 $(CPPCHECK_FILES)
	$(CPPCHECK) --addon=misra $(MISRA_DEVIATIONS) $(MISRA_DEV_ONLY) -DFW_DEV=1 $(CPPCHECK_FILES)

check: format-check cppcheck misra test

clean:
	rm -rf build build-dev $(TEST_DIR)

.PHONY: all test check format format-check cppcheck misra clean
