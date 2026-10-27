# SPDX-License-Identifier: LGPL-3.0-or-later
include $(TOPDIR)/libs/wamr/sources.mk
ifneq ($(filter arm64 x86_64,$(ARCH)),)
script-wasm := wasm
script-wasm-libs := $(O)/libs/wamr.a
target-libs-wamr := $(addprefix $(O)/libs/wamr/,$(addsuffix .o,$(wamr-sources)))
wamr-native-arch := $(if $(filter arm64,$(ARCH)),aarch64,em64)
target-libs-wamr += $(O)/libs/wamr/upstream/core/iwasm/common/arch/invokeNative_$(wamr-native-arch).s.o
target-flags-libs-wamr += -DUSER -fPIC -fno-lto -ffunction-sections -fdata-sections \
	-std=gnu11 -Wno-error -Wno-unused-parameter -Wno-error=stack-usage=4096 \
	$(addprefix -I$(TOPDIR)/libs/wamr/,$(wamr-includes)) \
	-I$(TOPDIR)/libs/script-math/include \
	-include $(TOPDIR)/libs/script-math/include/math-extra.h \
	-include $(TOPDIR)/libs/wamr/config.h
$(target-libs-wamr): $(TOPDIR)/libs/wamr/config.h $(TOPDIR)/libs/wamr/platform_internal.h \
	$(TOPDIR)/libs/wamr/sources.mk $(TOPDIR)/libs/wamr/Makefile
$(O)/libs/wamr.a: $(target-libs-wamr)
endif
.PHONY: wasm-selftest
wasm-selftest:
	$(MAKE) -f $(TOPDIR)/libs/wamr/tests/Makefile TOPDIR=$(TOPDIR) \
		O=$(O)/wasm-selftest test
