# TinyCC e23dabed154a8495f3ac1ff3cc9d04fa1c207893, native in-memory compiler.
ifeq ($(ARCH),arm64)
tcc-target := arm64
tcc-target-flag := -DTCC_TARGET_ARM64
else ifeq ($(ARCH),x86_64)
tcc-target := x86_64
tcc-target-flag := -DTCC_TARGET_X86_64
endif
ifneq ($(tcc-target),)
target-libs-tinycc := $(O)/libs/tinycc/adapter.c.o
tinycc-src := $(O)/libs/tinycc/src
tinycc-patches := $(sort $(wildcard $(TOPDIR)/libs/tinycc/patches/*.patch))
target-flags-libs-tinycc += -DUSER -fPIC -fno-lto -ffunction-sections -fdata-sections \
	-std=gnu11 -Wno-error -Wno-strict-prototypes -Wno-unused-parameter -Wno-unused-function \
	-Wno-implicit-fallthrough -Wno-missing-field-initializers \
	-Wno-missing-braces -Wno-unused-variable $(stack-unlimited) \
	$(tcc-target-flag) -I$(TOPDIR)/kernel/lib/math/include \
	-iquote $(TOPDIR)/libs/tinycc -include $(TOPDIR)/libs/tinycc/compat.h
# Upstream runtime: libtcc1 redefines WORD_SIZE.
target-flags-libs-tinycc-upstream-lib-libtcc1.c.o += \
	$(call clang-only,-Wno-macro-redefined)
target-flags-libs-tinycc-upstream-lib-builtin.c.o += \
	$(call clang-only,-Wno-attribute-alias)
target-flags-libs-tinycc-upstream-lib += -fno-stack-protector
target-flags-libs-tinycc-builtin.c.o += -fno-stack-protector
$(tinycc-src)/.stamp: $(TOPDIR)/libs/tinycc/Makefile $(TOPDIR)/libs/tinycc/adapter.c \
	$(TOPDIR)/libs/tinycc/compat.h $(tinycc-patches) \
	$(wildcard $(TOPDIR)/libs/tinycc/upstream/*.[ch]) \
	$(wildcard $(TOPDIR)/libs/tinycc/upstream/lib/*.[ch])
	$(guard-output)
	@rm -rf $(tinycc-src)
	@mkdir -p $(tinycc-src)/upstream
	@if [ ! -f $(TOPDIR)/libs/tinycc/upstream/tccgen.c ];then \
		echo "TinyCC upstream is not initialized; run git submodule update --init libs/tinycc/upstream" >&2; \
		exit 1; \
	fi
	@cp $(TOPDIR)/libs/tinycc/adapter.c $(TOPDIR)/libs/tinycc/compat.h $(tinycc-src)/
	@cp -a $(TOPDIR)/libs/tinycc/upstream/. $(tinycc-src)/upstream/
	@for p in $(tinycc-patches);do \
		if ! patch -s --forward --batch -d $(tinycc-src) -p1 <$$p;then \
			patch -s --reverse --batch --dry-run -d $(tinycc-src) -p1 <$$p || { \
				echo "TinyCC patch failed: $$p" >&2; exit 1; \
			}; \
		fi; \
	done
	@touch $@
$(tinycc-src)/adapter.c: $(tinycc-src)/.stamp ;
$(tinycc-src)/upstream/%: $(tinycc-src)/.stamp ;
$(target-libs-tinycc): $(tinycc-src)/adapter.c $(O)/include/config.h $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) $${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst
$(O)/libs/tinycc.a: $(target-libs-tinycc)
$(O)/libs/tinycc/builtin.c.o: $(tinycc-src)/upstream/lib/builtin.c $(O)/include/config.h $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) $${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst
tcc-runtime := $(if $(filter arm64,$(tcc-target)),lib-arm64,libtcc1)
tcc-runtime-objects := $(O)/libs/tinycc/upstream/lib/$(tcc-runtime).c.o \
	$(O)/libs/tinycc/builtin.c.o $(O)/libs/tinycc/upstream/lib/alloca.S.o \
	$(if $(filter x86_64,$(tcc-target)),$(O)/libs/tinycc/upstream/lib/va_list.c.o)
$(tcc-runtime-objects): $(TOPDIR)/libs/tinycc/Makefile $(TOPDIR)/libs/tinycc/compat.h
$(O)/libs/tinycc/libtcc1.a: $(tcc-runtime-objects)
	@rm -f $@
	$(AR) $(archive-plugin-flags) rcs $@ $^
endif
