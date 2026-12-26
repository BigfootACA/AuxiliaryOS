# SPDX-License-Identifier: LGPL-3.0-or-later
include $(TOPDIR)/libs/wamr/sources.mk
ifneq ($(filter arm arm64 x86_64 riscv64 riscv32,$(ARCH)),)
script-wasm := wasm
script-wasm-libs := $(O)/libs/wamr.a
target-libs-wamr := $(addprefix $(O)/libs/wamr/,$(addsuffix .o,$(wamr-sources)))
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
target-libs-wamr += $(O)/libs/wamr/upstream/core/iwasm/common/arch/invokeNative_riscv.S.o
target-asm-flags-libs-wamr += $(if $(filter riscv64,$(ARCH)),-march=rv64gc -mabi=lp64d,-march=rv32gc -mabi=ilp32d)
else ifeq ($(ARCH),arm)
target-libs-wamr += $(O)/libs/wamr/upstream/core/iwasm/common/arch/invokeNative_general.c.o
else
wamr-native-arch := $(if $(filter arm64,$(ARCH)),aarch64,em64)
target-libs-wamr += $(O)/libs/wamr/upstream/core/iwasm/common/arch/invokeNative_$(wamr-native-arch).s.o
endif
target-flags-libs-wamr += -DUSER -fPIC -fno-lto -ffunction-sections -fdata-sections \
	-std=gnu11 -Wno-error -Wno-unused-parameter $(stack-warning-only) \
	$(addprefix -I$(TOPDIR)/libs/wamr/,$(wamr-includes)) \
	-I$(TOPDIR)/kernel/lib/math/include \
	-include $(TOPDIR)/kernel/lib/math/include/math-extra.h \
	-include $(TOPDIR)/libs/wamr/config.h
$(target-libs-wamr): $(TOPDIR)/libs/wamr/config.h $(TOPDIR)/libs/wamr/platform_internal.h \
	$(TOPDIR)/libs/wamr/sources.mk $(TOPDIR)/libs/wamr/Makefile
$(O)/libs/wamr.a: $(target-libs-wamr)
endif
.PHONY: wasm-selftest
wasm-selftest:
	$(MAKE) -f $(TOPDIR)/libs/wamr/tests/Makefile TOPDIR=$(TOPDIR) \
		O=$(O)/wasm-selftest test
