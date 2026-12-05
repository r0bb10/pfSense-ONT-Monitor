ZIG ?= zig
OUT ?= ../build/ont
VERSION ?= dev
export BUILD_VERSION := $(value VERSION)
TARGET = arm-linux-gnueabi.2.26
CFLAGS = -Os -Wall -Wextra -Werror
HARDENING = -fstack-protector-strong -fPIE -pie -Wl,-z,relro,-z,now,-z,noexecstack

.DELETE_ON_ERROR:
.PHONY: all clean FORCE
all: $(OUT)/metrics $(OUT)/hardware

$(OUT):
	mkdir -p "$@"

$(OUT)/version.h: FORCE | $(OUT)
	@case "$$BUILD_VERSION" in \
		''|*[!0-9A-Za-z._+-]*) printf '%s\n' 'Invalid ONT build version.' >&2; exit 2 ;; \
	esac
	@set -e; tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; \
		test "$${#BUILD_VERSION}" -le 64 || { printf '%s\n' 'ONT build version exceeds 64 characters.' >&2; exit 2; }; \
		printf '#define ONT_BUILD_VERSION "%s"\n' "$$BUILD_VERSION" > "$$tmp"; \
		if ! cmp -s "$$tmp" "$@"; then mv -f "$$tmp" "$@"; fi

$(OUT)/metrics: LIBS = -lm -ldl
$(OUT)/%: %.c f6005-v3.h $(OUT)/version.h Makefile | $(OUT)
	$(ZIG) cc -target $(TARGET) -mcpu=cortex_a53 -std=gnu11 $(CPPFLAGS) $(CFLAGS) \
		-include "$(OUT)/version.h" $(HARDENING) -ffunction-sections -fdata-sections \
		-Wl,--gc-sections,--as-needed -s "$<" $(LIBS) -o "$@"

clean:
	rm -f "$(OUT)/metrics" "$(OUT)/hardware" "$(OUT)/version.h"
