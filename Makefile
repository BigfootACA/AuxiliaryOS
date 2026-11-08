O             ?= $(PWD)
override O     := $(abspath $(O))
override LINK_OUTPUT = @if [ -e "$@" ]||{ [ -L "$@" ]&&[ "$$(readlink "$@")" = "$(abspath $<)" ];};then :;else ln -sfn "$(abspath $<)" "$@";fi
TOPDIR         = $(PWD)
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
ifeq ($(ARCH),arm64)
BINARY_OBJCOPY_FLAGS = -I binary -O elf64-littleaarch64 -B aarch64 --set-section-alignment .data=8
else ifeq ($(ARCH),arm)
BINARY_OBJCOPY_FLAGS = -I binary -O elf32-littlearm -B arm --set-section-alignment .data=8
else ifeq ($(ARCH),x86_64)
BINARY_OBJCOPY_FLAGS = -I binary -O elf64-x86-64 -B i386:x86-64 --set-section-alignment .data=8
else ifeq ($(ARCH),riscv64)
BINARY_OBJCOPY_FLAGS = -I binary -O elf64-littleriscv -B riscv --set-section-alignment .data=8
else ifeq ($(ARCH),riscv32)
BINARY_OBJCOPY_FLAGS = -I binary -O elf32-littleriscv -B riscv --set-section-alignment .data=8
endif
ifeq ($(ARCH),x86_64)
CC             = clang --target=x86_64-linux-gnu -Wno-unused-command-line-argument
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
CXX            = clang++ --target=$(ARCH) -fuse-ld=lld
CPP            = $(CC) -E
CCLD           = $(CXX) -fuse-ld=lld
NM             = llvm-nm
OBJCOPY        = llvm-objcopy
OBJDUMP        = llvm-objdump
RANLIB         = llvm-ranlib
STRIP          = llvm-strip
LD             = ld.lld
endif
LINK          ?= linux
LTO           ?= 1
LTO_JOBS      ?= 8
cc-version    := $(shell $(CC) --version 2>/dev/null | head -n1)
cc-family     := $(if $(findstring clang,$(cc-version)),clang,gcc)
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
ifneq ($(shell test $(LTO_JOBS) -gt 0 2>/dev/null&&printf yes),yes)
override LTO_JOBS := 8
endif
ifeq ($(shell test $(LTO_JOBS) -gt 8 2>/dev/null&&printf yes),yes)
override LTO_JOBS := 8
endif
default-ldflags := $(LDFLAGS) -EL -z noexecstack
default-cflags := $(CFLAGS) \
	-std=gnu23 \
	-Wall -Wextra -Werror \
	-Wno-sign-compare \
	-Wno-type-limits \
	-Wno-unused-label \
	-fshort-wchar
default-cxxflags := $(CXXFLAGS) \
	-std=gnu++20 \
	-Wall -Wextra -Werror \
	-Wno-sign-compare \
	-Wno-type-limits \
	-Wno-unused-label \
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
	$(call gcc-only,-Werror=stack-usage=4096 -Wno-lto-type-mismatch)
endif
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
default-ccflags += $(call clang-only,-Wno-error=atomic-alignment \
	-Wno-error=unused-command-line-argument \
	-Wno-error=pointer-to-int-cast \
	-Wno-error=unknown-attributes \
	-Wno-error=empty-body \
	-Wno-error=implicit-const-int-float-conversion)
endif
default-ldflags := $(LDFLAGS) \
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

all: $(O)/kernel.kern.gz kernel.kern initramfs.cpio test-initramfs.cpio compile_commands.json

include $(TOPDIR)/scripts/kconfig.mk
include $(TOPDIR)/libc/Makefile
include $(TOPDIR)/libs/Makefile
include $(TOPDIR)/utils/Makefile
include $(TOPDIR)/user/Makefile
include $(TOPDIR)/kernel/Makefile
include $(TOPDIR)/initramfs/Makefile
build-object-targets := $(sort $(filter $(O)/%.o,$(foreach name,$(filter target-%,$(.VARIABLES)),$($(name))) \
	$(foreach name,$(module-names),$(module-objects-$(name))) $(module-common-objects)))
build-dependency-files := $(patsubst %.o,%.d,$(build-object-targets))
-include $(O)/*.d $(build-dependency-files)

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
default-ccflags += -flto=thin
default-ldflags += -Wl,--thinlto-jobs=$(LTO_JOBS)
else
default-ccflags += -flto=$(LTO_JOBS)
endif
endif
endif
else
default-cflags += -O0
default-cxxflags += -O0
endif

build-options-stamp := $(O)/.build-options
build-options-value := \
	ARCH=$(ARCH)|CROSS_COMPILE=$(CROSS_COMPILE)| \
	CC=$(CC)|CC_VERSION=$(cc-version)|CXX=$(CXX)|CPP=$(CPP)|AS=$(AS)|LINK=$(LINK)| \
	OPTIMIZE=$(OPTIMIZE)|LTO=$(LTO)|LTO_JOBS=$(LTO_JOBS)| \
	CFLAGS=$(default-cflags)|CXXFLAGS=$(default-cxxflags)| \
	CCFLAGS=$(default-ccflags)|INCS=$(default-incs)

build-version-stamp := $(O)/.build-version
module-vermagic-header := $(O)/include/generated/module-vermagic.h

$(build-version-stamp): .FORCE
	@mkdir -p $(@D)
	@git describe --tags --always --dirty >$@.new 2>/dev/null || printf '%s\n' trunk >$@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(build-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' '$(build-options-value)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(module-vermagic-header): $(KCONFIG_AUTOCONFIG) $(build-version-stamp) $(build-options-stamp)
	@mkdir -p $(@D)
	@release=$$(cat $(build-version-stamp)); \
	hash=$$(cat $(KCONFIG_AUTOCONFIG) $(build-options-stamp)|sha256sum|cut -c1-16); \
	printf '#define MODULE_VERMAGIC "%s %s"\n' "$$release" "$$hash" >$@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(O)/%.c.o: %.c $(O)/include/config.h $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) $${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.cpp.o: %.cpp $(O)/include/config.h $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CXX     $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CXX) -MMD $(default-incs) $(default-ccflags) $(default-cxxflags) $${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.S.o: %.S $(O)/include/config.h $(O)/utils/print-folder $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $${FLAGS} -D_ASM_FILE -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.s.o: %.s $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  AS      $${DST}";\
	CMD="$(AS) -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.lds: %.lds.S $(O)/include/config.h $(O)/utils/print-folder $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CPP     $${DST}";\
	CMD="$(CPP) -MMD $(default-incs) $(default-ccflags) -D_ASM_FILE $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/%.a: $(KCONFIG_AUTOCONFIG)
	@mkdir -p $(dir $@)
	@echo "  AR      $$(realpath --relative-to=$(O) $@)"
	@rm -f $@
	@$(AR) cDPrST $@ $(filter %.o %.a,$^)
	@$(RANLIB) $@
	@(for i in $(filter %.o %.a,$^);do case $$i in *.a)echo '-include' $$(dirname $$i)/\*.d;;*.o)echo '-include' $${i%.o}.d;;esac;done)>$@.d

$(O)/%.dtb: %.dts
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CPP     $${DST}";\
	CMD="$(CPP) -x assembler-with-cpp -MMD $(default-incs) $(default-ccflags) -D_ASM_FILE $< -o $@.tmp";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst;\
	echo "  DTC     $${DST}";\
	dtc -I dts -O dtb -o $@ $@.tmp

$(O)/include/config.h: $(TOPDIR)/utils/gen-config-h.sh \
	$(O)/utils/print-folder $(build-options-stamp) $(build-version-stamp) \
	$(KCONFIG_AUTOHEADER) $(module-vermagic-header)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  GEN     $${DST}";\
	$(TOPDIR)/utils/gen-config-h.sh $(O)/include/config.h

%.gz: %
	@echo "  GZIP    $$(realpath --relative-to=$(O) $@)"
	@gzip -c < $^ > $@

%.xz: %
	@echo "  XZ      $$(realpath --relative-to=$(O) $@)"
	@xz -z -c -C crc32 < $^ > $@

%.zst: %
	@echo "  ZSTD    $$(realpath --relative-to=$(O) $@)"
	@zstd -c < $^ > $@

%.lz4: %
	@echo "  LZ4     $$(realpath --relative-to=$(O) $@)"
	@lz4 -z -c < $^ > $@

%.cpio: %
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@find $^ | sort | cpio --create --quiet --format=newc > $@

$(O)/commands.lst: $(O)/kernel.a

$(O)/compile_commands.json: $(O)/commands.lst
	@echo "  GEN     $$(realpath --relative-to=$(O) $@)";\
	(_file_next=0;\
	printf '[';\
	awk '{ _entries[$$2]=$$0 } END { for(_entry in _entries)print _entries[_entry] }' "$<"|while read -r _file _out _cmds;do\
		[ -e "$${_file}" ]||continue;\
		[ "$${_file_next}" == 0 ]||printf ',';\
		_file_next=1;\
		printf '\n\t{\n';\
		printf '\t\t"arguments":[';\
		_cmd_next=0;\
		for _cmd in $${_cmds};do\
			[ "$${_cmd_next}" == 0 ]||printf ',';\
			_cmd_next=1;\
			printf '\n\t\t\t"%s"' "$${_cmd}";\
		done;\
		printf '\n\t\t],\n';\
		printf '\t\t"directory":"%s",\n' "$(PWD)";\
		printf '\t\t"file":"%s",\n' "$${_file}";\
		printf '\t\t"output":"%s"\n' "$${_out}";\
		printf '\t}' "$${_out}";\
	done;\
	printf '\n]\n') > $@

compile_commands.json: $(O)/compile_commands.json
	$(LINK_OUTPUT)

clean:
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

cloc:
	cloc include kernel user libc utils

.PHONY: all clean qemu cloc
.FORCE:

initramfs.cpio: $(O)/initramfs.cpio
	$(LINK_OUTPUT)
