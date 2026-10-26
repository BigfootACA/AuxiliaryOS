# TinyCC e23dabed154a8495f3ac1ff3cc9d04fa1c207893, native in-memory compiler.
ifeq ($(ARCH),arm64)
tcc-target := arm64
tcc-target-flag := -DTCC_TARGET_ARM64
else ifeq ($(ARCH),x86_64)
tcc-target := x86_64
tcc-target-flag := -DTCC_TARGET_X86_64
endif
ifneq ($(tcc-target),)
target-flags-libs-tinycc += -DUSER -fPIC -fno-lto -ffunction-sections -fdata-sections \
	-std=gnu11 -Wno-error -Wno-unused-parameter -Wno-error=stack-usage=4096 \
	$(tcc-target-flag) -I$(TOPDIR)/libs/script-math/include \
	-iquote $(TOPDIR)/libs/tinycc -include $(TOPDIR)/libs/tinycc/compat.h
target-flags-libs-tinycc-upstream-lib += -fno-stack-protector
$(O)/libs/tinycc/adapter.c.o: $(wildcard $(TOPDIR)/libs/tinycc/upstream/*.[ch])
$(O)/libs/tinycc.a: $(O)/libs/tinycc/adapter.c.o
tcc-runtime := $(if $(filter arm64,$(tcc-target)),lib-arm64,libtcc1)
tcc-runtime-objects := $(O)/libs/tinycc/upstream/lib/$(tcc-runtime).c.o \
	$(O)/libs/tinycc/upstream/lib/builtin.c.o $(O)/libs/tinycc/upstream/lib/alloca.S.o \
	$(if $(filter x86_64,$(tcc-target)),$(O)/libs/tinycc/upstream/lib/va_list.c.o)
$(tcc-runtime-objects): $(TOPDIR)/libs/tinycc/Makefile $(TOPDIR)/libs/tinycc/compat.h
$(O)/libs/tinycc/libtcc1.a: $(tcc-runtime-objects)
	@rm -f $@
	$(AR) rcs $@ $^
endif
