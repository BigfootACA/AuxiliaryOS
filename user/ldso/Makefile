# Minimal static dynamic linker, linked at the kernel's ELF_INTERP_BIAS.

target-user-ldso += $(O)/user/ldso/main.c.o
target-user-ldso += $(O)/user/ldso/load.c.o
target-user-ldso += $(O)/user/ldso/reloc.c.o
target-user-ldso += $(O)/user/ldso/runtime.c.o
target-user-ldso += $(O)/user/ldso/util.c.o
target-user-ldso += $(O)/user/libc/$(ARCH).S.o

target-flags-user-ldso += -DUSER -I$(TOPDIR)/user/ldso -fno-lto -fno-stack-protector \
	-fno-pic -fno-pie -fplt -fno-zero-initialized-in-bss

ifeq ($(ARCH),arm)
ldso-text-segment := 0x20000000
else
ldso-text-segment := 0x20000000
endif

$(O)/user/ldso.elf: $(target-user-ldso)
	@mkdir -p $$(dirname $@)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) \
		$(default-ccflags) \
		$(default-cflags) \
		-static -no-pie -fno-pic -fplt \
		-fno-lto \
		-fno-stack-protector \
		-fno-zero-initialized-in-bss \
		-Wl,--no-undefined \
		-Wl,--no-dynamic-linker \
		-Wl,-z,max-page-size=4096 \
		-Wl,-z,common-page-size=4096 \
		-Wl,-Ttext-segment=$(ldso-text-segment) \
		-Wl,-e,ldso_start \
		$^ \
		$(default-libs) \
		-o $@

target-user += $(O)/user/ldso.stripped.elf
