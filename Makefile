O             ?= $(PWD)
override O     := $(abspath $(O))
build-dir-real  := $(shell realpath -m -- "$(O)")
TOPDIR         := $(CURDIR)
output-link    = @:
MAKEFLAGS      += -r
guard-output   = @out=$$(realpath -m -- "$@");case "$$out" in "$(build-dir-real)"/*) ;; *) echo "refusing output outside O: $@" >&2; exit 1;; esac
.DELETE_ON_ERROR:
top-makefile   := $(lastword $(MAKEFILE_LIST))
ARCH          ?= arm64
OPTIMIZE      ?= 2
ifeq ($(ARCH),arm)
CROSS_COMPILE ?= arm-none-eabi-
QEMU          ?= qemu-system-arm
else ifeq ($(ARCH),x86_64)
QEMU          ?= qemu-system-x86_64
else ifeq ($(ARCH),riscv64)
QEMU          ?= qemu-system-riscv64
else ifeq ($(ARCH),riscv32)
QEMU          ?= qemu-system-riscv32
else
CROSS_COMPILE ?= aarch64-linux-gnu-
QEMU          ?= qemu-system-aarch64
endif
HOSTCC        ?= gcc
HOSTCXX       ?= g++
AS             = $(CROSS_COMPILE)as
AR             = $(CROSS_COMPILE)ar
CC             = $(CROSS_COMPILE)gcc
CXX            = $(CROSS_COMPILE)g++
CPP            = $(CROSS_COMPILE)gcc -E
CCLD           = $(CROSS_COMPILE)g++
NM             = $(CROSS_COMPILE)nm
OBJCOPY        = $(CROSS_COMPILE)objcopy
OBJDUMP        = $(CROSS_COMPILE)objdump
RANLIB         = $(CROSS_COMPILE)ranlib
STRIP          = $(CROSS_COMPILE)strip
LD             = $(CROSS_COMPILE)ld
ifeq ($(ARCH),x86_64)
CC             = clang --target=x86_64-linux-gnu -fuse-ld=lld -Wno-unused-command-line-argument
CXX            = clang++ --target=x86_64-linux-gnu -Wno-unused-command-line-argument
CPP            = $(CC) -E
CCLD           = $(CXX) -fuse-ld=lld
AS             = $(CC) -c
AR             = llvm-ar
NM             = llvm-nm
OBJCOPY        = llvm-objcopy
OBJDUMP        = llvm-objdump
RANLIB         = llvm-ranlib
STRIP          = llvm-strip
LD             = ld.lld
else ifneq ($(filter riscv64 riscv32,$(ARCH)),)
AS             = clang --target=$(ARCH)
AR             = llvm-ar
CC             = clang --target=$(ARCH)
CXX            = clang++ --target=$(ARCH) -fuse-ld=lld -Wno-unused-command-line-argument
CPP            = $(CC) -E
CCLD           = $(CXX) -fuse-ld=lld
NM             = llvm-nm
OBJCOPY        = llvm-objcopy
OBJDUMP        = llvm-objdump
RANLIB         = llvm-ranlib
STRIP          = llvm-strip
LD             = ld.lld
endif
toolchain-info-mk := $(O)/.toolchain-info.mk
toolchain-info-goal := $(filter-out clean %defconfig menuconfig oldconfig \
	olddefconfig savedefconfig toolchain-versions,$(or $(MAKECMDGOALS),all))
ifneq ($(strip $(toolchain-info-goal)),)
-include $(toolchain-info-mk)
endif
LINK          ?= linux
.DEFAULT_GOAL := all
include $(TOPDIR)/scripts/Makefile.compiler
include $(TOPDIR)/scripts/Makefile.warn

# GCC arm64 is opt-in for LTO, and arm32 disables LTO in kernel/arch/arm/Makefile.
# Keep the existing ThinLTO default for Clang and the other targets.
LTO           ?= $(if $(and $(filter arm arm64,$(ARCH)),$(filter gcc,$(cc-family))),0,1)
LTO_JOBS      ?= 8
gcc-only      = $(if $(filter gcc,$(cc-family)),$(1))
clang-only    = $(if $(filter clang,$(cc-family)),$(1))
ifeq ($(cc-family),clang)
CPP            = $(CC) -E
endif
# GCC cannot consume the LLVM tools and linker selected for the default
# Clang targets, so use the binutils that match the compiler instead.
ifeq ($(cc-family),gcc)
AS             = $(CROSS_COMPILE)as
AR             = $(CROSS_COMPILE)ar
NM             = $(CROSS_COMPILE)nm
OBJCOPY        = $(CROSS_COMPILE)objcopy
OBJDUMP        = $(CROSS_COMPILE)objdump
RANLIB         = $(CROSS_COMPILE)ranlib
STRIP          = $(CROSS_COMPILE)strip
CCLD           = $(CROSS_COMPILE)g++
LD             = $(CROSS_COMPILE)ld
endif
ifneq ($(filter 0 1,$(LTO)),$(LTO))
$(error LTO must be 0 or 1 (got $(LTO)))
endif
ifneq ($(shell test '$(LTO_JOBS)' -ge 1 2>/dev/null && test '$(LTO_JOBS)' -le 8 2>/dev/null && printf yes),yes)
$(error LTO_JOBS must be a decimal value from 1 to 8 (got $(LTO_JOBS)))
endif
default-ldflags = $(LDFLAGS) -EL -z noexecstack
default-cflags = $(CFLAGS) \
	-std=gnu23 \
	-Wall -Wextra -Werror \
	-Wno-sign-compare \
	-Wno-type-limits \
	-Wno-unused-label \
	$(native-c-warnflags) \
	-fshort-wchar
default-cxxflags = $(CXXFLAGS) \
	-std=gnu++20 \
	-Wall -Wextra -Werror \
	-Wno-sign-compare \
	-Wno-type-limits \
	-Wno-unused-label \
	$(native-cxx-warnflags) \
	-fno-exceptions -fno-rtti \
	-fshort-wchar
include-arch-dir := $(ARCH)
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
include-arch-dir := riscv
endif
default-incs := $(INCS) \
	-include $(O)/include/generated/autoconf.h \
	-I$(O)/include \
	-I$(TOPDIR)/include \
	-I$(TOPDIR)/include/stdc \
	-I$(TOPDIR)/include/arch \
	-I$(TOPDIR)/include/arch/$(include-arch-dir) \
	-I$(TOPDIR)/libs
default-ccflags := $(CCFLAGS) \
	-g -fno-pie -fno-pic \
	-nostdlib -nostdinc \
	-ffreestanding -fno-common \
	-fno-unwind-tables \
	-fno-asynchronous-unwind-tables \
	-fstack-protector-strong
ifeq ($(ARCH),x86_64)
default-ccflags += -fno-plt
endif
ifneq ($(filter x86_64 riscv64 riscv32,$(ARCH)),)
stack-limit = -Wframe-larger-than=$(1)
stack-warning-only = $(call gcc-only,-Wno-error=frame-larger-than=) \
	$(call clang-only,-Wno-error=frame-larger-than)
no-loop-vectorize = $(call gcc-only,-fno-tree-loop-vectorize) \
	$(call clang-only,-fno-vectorize -fno-slp-vectorize)
stack-unlimited = -Wno-frame-larger-than
default-ccflags += -Wframe-larger-than=4096
default-ccflags += -fPIC
default-cflags += \
	$(call clang-only,-Wno-tautological-constant-out-of-range-compare)
default-cxxflags += \
	$(call clang-only,-Wno-tautological-constant-out-of-range-compare)
else
stack-limit = $(call gcc-only,-Werror=stack-usage=$(1)) \
	$(call clang-only,-Wframe-larger-than=$(1))
stack-warning-only = $(call gcc-only,-Wno-error=stack-usage=4096) \
	$(call clang-only,-Wno-error=frame-larger-than)
no-loop-vectorize = $(call gcc-only,-fno-tree-loop-vectorize) \
	$(call clang-only,-fno-vectorize -fno-slp-vectorize)
stack-unlimited = $(call gcc-only,-Wno-stack-usage) \
	$(call clang-only,-Wno-frame-larger-than)
default-ccflags += \
	$(call gcc-only,-Werror=stack-usage=4096)
endif
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
default-ccflags += $(call clang-only,-Wno-error=atomic-alignment \
	-Wno-error=unused-command-line-argument \
	-Wno-error=pointer-to-int-cast \
	-Wno-error=unknown-attributes \
	-Wno-error=empty-body \
	-Wno-error=implicit-const-int-float-conversion)
endif
default-ldflags = $(LDFLAGS) \
	-nostartfiles \
	-Wl,--no-undefined \
	-Wl,--no-dynamic-linker \
	-Wl,-Bsymbolic
default-libs := $(LIBS)

# Clang installations do not always ship compiler-rt for the target, while
# GCC only provides libgcc.  Resolve the archive the compiler can use once
# per build instead of assuming one runtime for every compiler.
ifeq ($(cc-family),clang)
runtime-lib = $(shell \
	lib=$$($(CC) $(default-ccflags) \
		--rtlib=compiler-rt --print-libgcc-file-name 2>/dev/null); \
	[ -f "$$lib" ] || lib=$$($(CC) $(default-ccflags) \
		--rtlib=libgcc --print-libgcc-file-name 2>/dev/null); \
	[ -f "$$lib" ] && printf '%s\n' "$$lib")
else
runtime-lib = $(shell $(CC) $(default-ccflags) \
	--print-libgcc-file-name 2>/dev/null)
endif

default-qemu-flags := $(QEMU_FLAGS)
arch-link-dir := $(ARCH)
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
arch-link-dir := riscv
endif
LDS = $(O)/kernel/arch/$(arch-link-dir)/link/$(LINK)/kernel.lds
export ARCH
export TOPDIR
export O
toolchain-only-goal := $(filter toolchain-versions toolchain-check compiler-policy,$(MAKECMDGOALS))
toolchain-stamp := $(O)/.toolchain-check
toolchain-input := $(O)/.toolchain-input
toolchain-info-mk := $(O)/.toolchain-info.mk

$(toolchain-input): .FORCE $(TOPDIR)/scripts/toolchain-input.sh
	@mkdir -p $(@D)
	@{ \
		printf '%s\n' 'ARCH=$(ARCH)|LTO=$(LTO)|OPTIMIZE=$(OPTIMIZE)|LTO_JOBS=$(LTO_JOBS)'; \
		printf '%s\n' 'CC=$(CC)' 'CXX=$(CXX)' 'CCLD=$(CCLD)' \
			'AS=$(AS)' 'AR=$(AR)' 'RANLIB=$(RANLIB)' 'NM=$(NM)' 'LD=$(LD)'; \
		sh $(TOPDIR)/scripts/toolchain-input.sh \
			"$(CC)" "$(CXX)" "$(CCLD)" "$(AS)" "$(AR)" \
			"$(RANLIB)" "$(NM)" "$(LD)"; \
	} >$@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(toolchain-stamp): $(toolchain-input)
	@mkdir -p $(@D)
	@$(TOPDIR)/scripts/probe-toolchain.sh "$(O)" "$(ARCH)" "$(CC)" "$(CXX)" \
		"$(CCLD)" "$(AS)" "$(AR)" "$(RANLIB)" "$(NM)" "$(LD)" "$(LTO)" \
		"$(OPTIMIZE)" "$(LTO_JOBS)" > $@.new
	@mv -f $@.new $@

$(toolchain-info-mk): $(toolchain-stamp)
	@{ printf '%s\n' '# generated from .toolchain-info'; \
		awk -F= '/^(HALF_FLOAT_STUBS|LTO_COMPILE_FLAGS|LTO_LINK_FLAGS|LTO_PLUGIN|AR_PLUGIN_FLAGS|RANLIB_PLUGIN_FLAGS|NM_PLUGIN_FLAGS)=/ { key=$$1; sub(/^[^=]*=/, ""); printf "TOOLCHAIN_%s := %s\n", key, $$0 }' \
			$(O)/.toolchain-info; } >$@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

.PHONY: toolchain-check
toolchain-check: $(toolchain-stamp)
	@cat $(O)/.toolchain-info

.PHONY: compiler-policy
compiler-policy: $(toolchain-stamp)
	@printf 'CC_FAMILY=%s\nC_FLAGS=%s\nCXX_FLAGS=%s\n' \
		'$(cc-family)' '$(native-c-warnflags)' '$(native-cxx-warnflags)'
	@printf 'POLICY_SHA256=%s\n' \
		'$(shell sha256sum $(TOPDIR)/scripts/Makefile.warn | cut -d" " -f1)'

all: $(O)/kernel.kern.gz $(O)/kernel.kern $(O)/initramfs.cpio \
	$(O)/test-initramfs.cpio $(O)/compile_commands.json \
	mac-policy-production-selftest | $(O)/.data-tables

# Data belongs in files, not in C arrays; the files that changed since the last
# time are looked at.
$(O)/.data-tables: .FORCE
	@mkdir -p $(@D)
	@python3 -B $(TOPDIR)/utils/check-data-tables.py --stamp $@

.PHONY: test-libgpt
test-libgpt:
	$(MAKE) -f user/libgpt/tests/native.mk O=$(O) test

# Do not parse headers from a different source tree before the source stamp
# can rebuild their objects.  The object names remain available below so the
# stamp still schedules every object represented by a stale depfile.
build-source-recorded-topdir := $(shell sed -n 's/^TOPDIR=//p' \
	$(O)/.build-source 2>/dev/null)
build-source-topdir-current := $(if $(filter $(TOPDIR),$(build-source-recorded-topdir)),yes,no)

include $(TOPDIR)/scripts/kconfig.mk
include $(TOPDIR)/libc/Makefile
include $(TOPDIR)/libs/Makefile
include $(TOPDIR)/utils/Makefile
include $(TOPDIR)/user/Makefile
include $(TOPDIR)/apps/Makefile
include $(TOPDIR)/kernel/Makefile
include $(TOPDIR)/initramfs/Makefile
build-object-targets := $(sort $(filter $(O)/%.o,$(foreach name,$(filter target-%,$(.VARIABLES)),$($(name))) \
	$(foreach name,$(module-names),$(module-objects-$(name))) $(module-common-objects)))
declared-archives := $(sort $(filter $(O)/%.a,\
	$(foreach name,$(filter target-%,$(.VARIABLES)),$($(name)))))
# Load every compiler depfile, including objects from direct target rules that
# are not listed in build-object-targets.  Stale files are withheld until the
# source stamp has changed and the corresponding objects have been rebuilt.
build-dependency-files := $(shell test ! -d $(O) || find $(O) -type f -name '*.d' ! -name '*.a.d')
# Read them as one file: make copies MAKEFILE_LIST for every makefile it reads.
# Should merging fail, read them one by one rather than none.
build-included-dependency-files :=
ifeq ($(build-source-topdir-current),yes)
ifneq ($(build-dependency-files),)
build-included-dependency-files := $(shell sh $(TOPDIR)/utils/merge-depfiles.sh '$(O)')
ifeq ($(build-included-dependency-files),)
build-included-dependency-files := $(build-dependency-files)
endif
endif
endif
-include $(build-included-dependency-files)

ifeq (,$(findstring -display,$(default-qemu-flags)))
	ifeq (,$(DISPLAY))
		default-qemu-flags += -display none
	endif
endif

ifeq ($(CONFIG_USE_LIBGCC),y)
	default-libs += $(runtime-lib)
endif

ifdef OPTIMIZE
default-cflags += -O$(OPTIMIZE)
default-cxxflags += -O$(OPTIMIZE)
ifneq ($(OPTIMIZE),0)
ifneq ($(LTO),0)
ifeq ($(cc-family),clang)
default-ldflags += -Wl,--thinlto-jobs=$(LTO_JOBS)
lto-compile-flags = -flto=thin
else
default-ldflags += $(gcc-lto-link-flags)
lto-compile-flags = $(gcc-lto-compile-flags)
endif
else
lto-compile-flags = -fno-lto
endif
else
lto-compile-flags = -fno-lto
endif
else
default-cflags += -O0
default-cxxflags += -O0
lto-compile-flags = -fno-lto
endif
default-cflags += $(lto-compile-flags)
default-cxxflags += $(lto-compile-flags)

ifeq ($(LTO),0)
lto-link-flags = -fno-lto
else ifeq ($(cc-family),gcc)
lto-link-flags = $(gcc-lto-link-flags)
else
lto-link-flags = -flto=thin -Wl,--thinlto-jobs=$(LTO_JOBS)
endif

ifeq ($(cc-family),gcc)
ifeq ($(LTO),1)
lto-plugin = $(or $(TOOLCHAIN_LTO_PLUGIN),$(shell $(CC) -print-file-name=liblto_plugin.so 2>/dev/null))
archive-plugin-flags = $(TOOLCHAIN_AR_PLUGIN_FLAGS)
nm-plugin-flags = $(TOOLCHAIN_NM_PLUGIN_FLAGS)
ranlib-plugin-flags = $(TOOLCHAIN_RANLIB_PLUGIN_FLAGS)
endif
endif

# Assembly, linker-script preprocessing, and DT preprocessing must never carry
# IR-producing options.  C/C++ recipes continue to use default-ccflags.
default-asm-ccflags := $(filter-out -flto -flto=%,$(default-ccflags))

build-options-stamp := $(O)/.build-options
build-options-value = \
	ARCH=$(ARCH)|CROSS_COMPILE=$(CROSS_COMPILE)| \
	CC=$(CC)|CC_FAMILY=$(cc-family)|CC_VERSION=$(cc-version)|CC_VERSION_NUM=$(cc-version-num)| \
	CC_TARGET=$(shell $(CC) -dumpmachine 2>/dev/null)|CXX=$(CXX)|CPP=$(CPP)|AS=$(AS)| \
	AR=$(AR)|RANLIB=$(RANLIB)|NM=$(NM)|LD=$(LD)|CCLD=$(CCLD)|LINK=$(LINK)| \
	OPTIMIZE=$(OPTIMIZE)|LTO=$(LTO)|LTO_JOBS=$(LTO_JOBS)| \
	LTO_MODE=$(if $(filter 0,$(LTO)),none,$(if $(filter gcc,$(cc-family)),gcc,thin))| \
	LTO_PLUGIN=$(lto-plugin)|TOOLCHAIN_ID=$(shell { $(CC) --version 2>/dev/null; $(CXX) --version 2>/dev/null; $(AR) --version 2>/dev/null; $(LD) --version 2>/dev/null; } | sha256sum | cut -c1-64)| \
	POLICY_ID=$(shell sha256sum $(TOPDIR)/Makefile \
		$(TOPDIR)/scripts/Makefile.compiler $(TOPDIR)/scripts/Makefile.warn | \
		sha256sum | cut -c1-64)| \
	CFLAGS=$(default-cflags)|CXXFLAGS=$(default-cxxflags)| \
	CCFLAGS=$(default-ccflags)|INCS=$(default-incs)

build-version-stamp := $(O)/.build-version
build-source-stamp := $(O)/.build-source
build-info-header := $(O)/include/generated/build-info.h
module-vermagic-header := $(O)/include/generated/module-vermagic.h

# A source tree or revision change must not reuse objects whose depfiles name
# another worktree.  Intra-tree edits remain covered by the generated .d files.
build-source-targets := $(sort $(build-object-targets) \
	$(patsubst %.d,%.o,$(build-dependency-files)))
$(build-source-targets): $(build-source-stamp)

$(build-version-stamp): .FORCE
	@mkdir -p $(@D)
	@git describe --tags --always --dirty >$@.new 2>/dev/null || printf '%s\n' trunk >$@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(build-source-stamp): .FORCE
	@mkdir -p $(@D)
	@printf 'TOPDIR=%s\n' '$(TOPDIR)' >$@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(build-options-stamp): .FORCE $(toolchain-stamp)
	@mkdir -p $(@D)
	@printf '%s\n' '$(build-options-value)' | python3 -c \
		'import sys; s=sys.stdin.read().rstrip("\\n"); s=s.replace("%", "%25").replace("|", "%7C").replace("\\r", "%0D").replace("\\n", "%0A"); print(s)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

# Explicit fixture and guest recipes do not use the generic %.c.o rule.  Their
# output lists are collected after the included Makefiles have expanded, with
# implicit patterns excluded so GNU Make never mixes normal and pattern rules.
efi-direct-target-files := $(patsubst $(TOPDIR)/utils/efi-fixtures/%.c,\
	$(O)/utils/efi-fixtures/%.c.o,$(filter-out \
	$(TOPDIR)/utils/efi-fixtures/decompress-host-test.c,\
	$(wildcard $(TOPDIR)/utils/efi-fixtures/*.c)))
efi-direct-target-files += $(patsubst $(TOPDIR)/utils/efi-fixtures/%.S,\
	$(O)/utils/efi-fixtures/%.S.o,$(wildcard $(TOPDIR)/utils/efi-fixtures/*.S))
efi-direct-target-files += $(O)/utils/efi-fixtures/el2-context.elf
efi-direct-target-files += $(foreach name,$(filter efi-%,$(.VARIABLES)),\
	$(foreach target,$($(name)),$(if $(findstring %,$(target)),,$(filter $(O)/utils/efi-fixtures/%,$(target)))))
kvm-linux-target-files := $(O)/utils/kvm-linux/smp-workload.c.o \
	$(O)/utils/kvm-linux/smp-workload.elf
target-preflight-files := $(sort $(build-object-targets) \
	$(efi-direct-target-files) $(kvm-linux-target-files))
$(target-preflight-files): $(toolchain-stamp) $(build-options-stamp) $(build-source-stamp)

$(module-vermagic-header): $(KCONFIG_AUTOCONFIG) $(build-version-stamp) $(build-options-stamp)
	@mkdir -p $(@D)
	@release=$$(cat $(build-version-stamp)); \
	hash=$$(cat $(KCONFIG_AUTOCONFIG) $(build-options-stamp)|sha256sum|cut -c1-16); \
	printf '#define MODULE_VERMAGIC "%s %s"\n' "$$release" "$$hash" >$@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(build-info-header): $(TOPDIR)/utils/gen-build-info-h.sh $(build-version-stamp) $(build-options-stamp)
	@$(TOPDIR)/utils/gen-build-info-h.sh $@

$(O)/%.c.o: %.c $(O)/include/config.h $(build-options-stamp)
	$(guard-output)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD -MP $(default-incs) $(default-ccflags) $(default-cflags) $${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.cpp.o: %.cpp $(O)/include/config.h $(build-options-stamp)
	$(guard-output)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CXX     $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CXX) -MMD -MP $(default-incs) $(default-ccflags) $(default-cxxflags) $${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.S.o: %.S $(O)/include/config.h $(O)/utils/print-folder $(build-options-stamp)
	$(guard-output)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(if $(target-asm-flags-$(var)),$(target-asm-flags-$(var)),$(target-flags-$(var))))";\
	CMD="$(CC) -MMD -MP $(default-incs) $(default-asm-ccflags) $${FLAGS} -D_ASM_FILE -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.s.o: %.s $(build-options-stamp)
	$(guard-output)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  AS      $${DST}";\
	CMD="$(AS) -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.lds: %.lds.S $(O)/include/config.h $(O)/utils/print-folder $(build-options-stamp)
	$(guard-output)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CPP     $${DST}";\
	CMD="$(CPP) -MMD -MP $(default-incs) $(default-asm-ccflags) -D_ASM_FILE $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.a: $(KCONFIG_AUTOCONFIG) $(toolchain-stamp) $(build-options-stamp)
	$(guard-output)
	@[ -n "$(filter %.o %.a,$^)" ]||case " $(declared-archives) " in *" $@ "*) ;; *) echo "refusing empty archive: $@" >&2; exit 1;; esac
	@mkdir -p $(dir $@)
	@echo "  AR      $$(realpath --relative-to=$(O) $@)"
	@rm -f $@
	@$(AR) $(archive-plugin-flags) cDPrST $@ $(filter %.o %.a,$^)
	@$(RANLIB) $(ranlib-plugin-flags) $@

$(O)/%.dtb: %.dts
	$(guard-output)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CPP     $${DST}";\
	CMD="$(CPP) -x assembler-with-cpp -MMD -MP $(default-incs) $(default-asm-ccflags) -D_ASM_FILE $< -o $@.tmp";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst;\
	echo "  DTC     $${DST}";\
	dtc -I dts -O dtb -o $@ $@.tmp

$(O)/%.dtb.o: $(O)/%.dtb $(O)/include/config.h $(build-options-stamp) \
		$(TOPDIR)/$(top-makefile)
	$(guard-output)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	NAME=_binary_$(subst -,_,$(notdir $*))_dtb;\
	SRC=$@.S;\
	{ printf '%s\n' '.section .rodata,"a"' '.balign 8';\
	  printf '.global %s_start\n%s_start:\n' "$${NAME}" "$${NAME}";\
	  printf '.incbin "%s"\n' "$<";\
	  printf '.global %s_end\n%s_end:\n' "$${NAME}" "$${NAME}";\
	} > "$${SRC}";\
	CMD="$(CC) $(default-incs) $(default-asm-ccflags) -D_ASM_FILE -c $${SRC} -o $@";\
	echo "  CC      $${DST}";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst;\
	R=$$?;rm -f "$${SRC}";exit $$R

$(O)/include/config.h: $(TOPDIR)/utils/gen-config-h.sh \
	$(O)/utils/print-folder $(build-options-stamp) $(KCONFIG_AUTOHEADER) \
	| $(build-info-header) $(module-vermagic-header)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  GEN     $${DST}";\
	$(TOPDIR)/utils/gen-config-h.sh $(O)/include/config.h

%.gz: %
	$(guard-output)
	@echo "  GZIP    $$(realpath --relative-to=$(O) $@)"
	@gzip -c < $^ > $@

%.xz: %
	$(guard-output)
	@echo "  XZ      $$(realpath --relative-to=$(O) $@)"
	@xz -z -c -C crc32 < $^ > $@

%.zst: %
	$(guard-output)
	@echo "  ZSTD    $$(realpath --relative-to=$(O) $@)"
	@zstd -c < $^ > $@

%.lz4: %
	$(guard-output)
	@echo "  LZ4     $$(realpath --relative-to=$(O) $@)"
	@lz4 -z -c < $^ > $@

%.cpio: %
	$(guard-output)
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@find $^ | sort | cpio --create --quiet --format=newc > $@

$(O)/commands.lst: $(O)/kernel.a

$(O)/compile_commands.json: $(O)/commands.lst
	@echo "  GEN     $$(realpath --relative-to=$(O) $@)";\
	python3 $(TOPDIR)/utils/gen-compile-commands.py "$(CURDIR)" "$<" > $@.new;\
	mv $@.new $@

compile_commands.json: $(O)/compile_commands.json
	$(output-link)

clean:
	@rm -f $(O)/qcom-remoteproc-fixtures/.stamp $(O)/.deps.mk $(O)/.deps.mk.*
	@find $(O) -type f -name '*.gz' -delete
	@find $(O) -type f -name '*.xz' -delete
	@find $(O) -type f -name '*.lz4' -delete
	@find $(O) -type f -name '*.zst' -delete
	@find $(O) -type f -name '*.dtb' -delete
	@find $(O) -type f -name '*.cpio' -delete
	@find $(O) -type f -name '*.bin' -delete
	@find $(O) -type f -name '*.d' -delete
	@find $(O) -type f -name '*.o' -delete
	@find $(O) -type f -name '*.ko' -delete
	@find $(O) -type f -name '*.a' -delete
	@find $(O) -type f -name '*.elf' -delete
	@find $(O) -type f -name '*.lds' -delete
	@rm -f $(O)/kernel.kern
	@rm -f $(O)/commands.lst
	@rm -f $(O)/include/config.h
	@rm -f $(O)/compile_commands.json

check-acpi-dt-dump:
	@mkdir -p "$(O)"
	@work=$$(mktemp -d "$(O)/acpi-dt-check.XXXXXX");\
	trap 'rm -rf "$$work"' EXIT;\
	dtc -I dts -O dtb -o "$$work/input.dtb" utils/kvm-linux/guest.dts &&\
	CC="$(HOSTCC)" bash utils/acpi-dt-dump.sh "$$work/input.dtb" "$$work/tables" &&\
	test -s "$$work/tables/DSDT.aml"

check-acpi-usb:
	@mkdir -p "$(O)"
	@work=$$(mktemp -d "$(O)/acpi-usb-check.XXXXXX");\
	trap 'rm -rf "$$work"' EXIT;\
	dtc -I dts -O dtb -o "$$work/input.dtb" utils/fixtures/acpi-usb.dts &&\
	CC="$(HOSTCC)" bash utils/acpi-dt-dump.sh "$$work/input.dtb" "$$work/tables" &&\
	dtc -I dts -O dtb -o "$$work/sm8750.dtb" utils/fixtures/acpi-usb-sm8750.dts &&\
	CC="$(HOSTCC)" bash utils/acpi-dt-dump.sh "$$work/sm8750.dtb" "$$work/sm8750" &&\
	dtc -I dts -O dtb -o "$$work/eusb2.dtb" utils/fixtures/acpi-usb-eusb2.dts &&\
	CC="$(HOSTCC)" bash utils/acpi-dt-dump.sh "$$work/eusb2.dtb" "$$work/eusb2" &&\
	python3 utils/check-acpi-usb.py "$$work/tables" "$$work/sm8750" "$$work/eusb2"

cloc:
	cloc include kernel user libc utils

.PHONY: all clean qemu cloc check-acpi-dt-dump check-acpi-usb
.FORCE:

initramfs.cpio: $(O)/initramfs.cpio
	$(output-link)
