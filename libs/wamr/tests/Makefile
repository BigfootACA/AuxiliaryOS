# SPDX-License-Identifier: LGPL-3.0-or-later
TOPDIR ?= $(CURDIR)
O ?= $(TOPDIR)/build-wasm-selftest
HOSTCC ?= cc
WASM_CC ?= clang
HOST_ARCH ?= $(shell uname -m)
wamr-native-arch := $(if $(filter aarch64 arm64,$(HOST_ARCH)),aarch64,em64)
include $(TOPDIR)/libs/wamr/sources.mk
src := $(TOPDIR)/libs/wamr
incs := $(addprefix -I$(src)/,$(wamr-includes))
flags := -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter \
	-ffunction-sections -fdata-sections -include $(src)/config.h $(incs)
# WAMR decodes unaligned operands; disable only that UBSan check.
sanitize ?= -fsanitize=address,undefined -fno-sanitize=alignment -fno-omit-frame-pointer
objects := $(addprefix $(O)/,$(addsuffix .o,$(wamr-sources)))
objects += $(O)/invokeNative.o
$(O)/%.c.o: $(src)/%.c $(src)/config.h $(src)/platform_internal.h
	@mkdir -p $(@D)
	$(HOSTCC) $(flags) $(sanitize) -c $< -o $@
$(O)/invokeNative.o: $(src)/upstream/core/iwasm/common/arch/invokeNative_$(wamr-native-arch).s
	@mkdir -p $(@D)
	$(HOSTCC) -c $< -o $@
$(O)/fixtures/.stamp: $(src)/tests/fixtures.py
	python3 $< $(O)/fixtures
$(O)/selftest: $(src)/tests/selftest.c $(src)/slice.c $(src)/slice.h \
	$(filter-out $(O)/slice.c.o,$(objects))
	$(HOSTCC) $(flags) $(sanitize) $(filter-out $(src)/slice.c,$(filter %.c %.o,$^)) \
		-Wl,--gc-sections -lm -pthread -o $@
$(O)/script: $(src)/tests/cli.c $(objects) $(TOPDIR)/user/script/main.c \
	$(TOPDIR)/user/script/wasm.c $(TOPDIR)/user/script/script.h
	$(HOSTCC) $(flags) $(sanitize) -DSCRIPT_WASM -I$(src)/tests/host \
		-I$(TOPDIR)/libs $(src)/tests/cli.c $(objects) \
		-Wl,--gc-sections -lm -pthread -o $@
$(O)/fixtures/clang-ok.wasm: $(src)/tests/fixture.c $(O)/fixtures/.stamp
	$(WASM_CC) --target=wasm32 -O2 -nostdlib -Wl,--no-entry -Wl,--export=script_main \
		-Wl,--max-memory=33554432 $< -o $@
$(O)/fixtures/clang-loop.wasm: $(src)/tests/fixture.c $(O)/fixtures/.stamp
	$(WASM_CC) --target=wasm32 -O2 -nostdlib -DWASM_LOOP -Wl,--no-entry \
		-Wl,--export=script_main -Wl,--max-memory=33554432 $< -o $@
.PHONY: test
test: $(O)/selftest $(O)/script $(O)/fixtures/clang-ok.wasm $(O)/fixtures/clang-loop.wasm
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 timeout 30 $(O)/selftest $(O)/fixtures
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 python3 $(src)/tests/cli.py $(O)/script $(O)/fixtures
