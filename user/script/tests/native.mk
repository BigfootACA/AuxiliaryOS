TOPDIR := $(CURDIR)
O ?= $(TOPDIR)/build-codex/native-tests
NATIVE_CC ?= cc
NATIVE_TARGET ?= ARM64
NATIVE_RUN ?=
include $(TOPDIR)/libs/tinycc/sdk.mk
native-flags := -O2 -g -D_GNU_SOURCE= -DSCRIPT_HOST_TEST -DTCC_TARGET_$(NATIVE_TARGET) \
	-I$(TOPDIR)/libs/tinycc -include $(TOPDIR)/libs/tinycc/compat.h -ffunction-sections -fdata-sections
native-runtime := $(if $(filter ARM64,$(NATIVE_TARGET)),lib-arm64,libtcc1)

all: $(O)/compiler $(O)/execmem $(O)/libtcc1.a
$(O):
	mkdir -p $@
$(O)/compiler: $(TOPDIR)/user/script/tests/compiler.c $(TOPDIR)/libs/tinycc/adapter.c \
	$(TOPDIR)/user/script/execmem.c $(wildcard $(TOPDIR)/libs/tinycc/*.[ch] $(TOPDIR)/libs/tinycc/upstream/*.[ch]) | $(O)
	$(NATIVE_CC) $(native-flags) -Wl,--gc-sections $(TOPDIR)/user/script/tests/compiler.c \
		$(TOPDIR)/libs/tinycc/adapter.c $(TOPDIR)/user/script/execmem.c -lm -o $@
$(O)/execmem: $(TOPDIR)/user/script/tests/execmem.c $(TOPDIR)/user/script/execmem.c | $(O)
	$(NATIVE_CC) -O2 -g -D_GNU_SOURCE -DSCRIPT_HOST_TEST $^ -o $@
$(O)/ldexp: $(TOPDIR)/user/script/tests/ldexp.c $(TOPDIR)/kernel/lib/math/scalbnl.c \
	$(TOPDIR)/user/script/tests/math-host.h | $(O)
	$(NATIVE_CC) -O2 -g -frounding-math -fno-builtin -Dscalbnl=tcc_ldexpl \
		-Dhidden= -iquote $(TOPDIR)/kernel/lib/math/include \
		-include $(TOPDIR)/user/script/tests/math-host.h $(filter %.c,$^) -lm -o $@
$(O)/runtime.o: $(TOPDIR)/libs/tinycc/upstream/lib/$(native-runtime).c $(TOPDIR)/user/script/tests/native.mk | $(O)
	$(NATIVE_CC) -O2 -fPIC -fno-stack-protector -c $< -o $@
$(O)/alloca.o: $(TOPDIR)/libs/tinycc/upstream/lib/alloca.S | $(O)
	$(NATIVE_CC) -DTCC_TARGET_$(NATIVE_TARGET) -c $< -o $@
$(O)/va_list.o: $(TOPDIR)/libs/tinycc/upstream/lib/va_list.c | $(O)
	$(NATIVE_CC) -O2 -fPIC -fno-stack-protector -c $< -o $@
$(O)/libtcc1.a: $(O)/runtime.o $(O)/alloca.o $(if $(filter X86_64,$(NATIVE_TARGET)),$(O)/va_list.o)
	$(AR) $(archive-plugin-flags) rcs $@ $^
$(O)/sdk.stamp: $(script-sdk-headers) $(TOPDIR)/libs/tinycc/sdk.mk | $(O)
	mkdir -p $(O)/include/sys
	cp $(filter-out %/sys/types.h,$(script-sdk-headers)) $(O)/include/
	cp $(TOPDIR)/include/stdc/sys/types.h $(O)/include/sys/
	touch $@
permissions: $(O)/execmem
	$(NATIVE_RUN) $(O)/execmem
compiler-test: $(O)/compiler $(O)/libtcc1.a $(O)/sdk.stamp
	$(NATIVE_RUN) $(O)/compiler $(O)/include \
		$(O)/libtcc1.a $(TOPDIR)/user/script/tests/compiler-script.c
math-test: $(O)/ldexp
	$(NATIVE_RUN) $(O)/ldexp
run: permissions compiler-test math-test
.PHONY: all run permissions compiler-test math-test
