# Minimal static dynamic linker, linked at the kernel's ELF_INTERP_BIAS.

target-user-ldso += $(O)/user/ldso/main.c.o
target-user-ldso += $(O)/user/ldso/load.c.o
target-user-ldso += $(O)/user/ldso/reloc.c.o
target-user-ldso += $(O)/user/ldso/runtime.c.o
target-user-ldso += $(O)/user/ldso/util.c.o
user-ldso-arch-dir := $(ARCH)
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
user-ldso-arch-dir := riscv
endif
target-user-ldso += $(O)/user/libc/$(user-ldso-arch-dir).S.o

target-flags-user-ldso += -DUSER -I$(TOPDIR)/user/ldso -fno-lto -fno-stack-protector \
	-fno-pic -fno-pie $(call gcc-only,-fplt) -fno-zero-initialized-in-bss

ifeq ($(ARCH),arm)
ldso-text-segment := 0x20000000
else
ldso-text-segment := 0x20000000
endif
ifneq ($(filter arm arm64 x86_64 riscv64 riscv32,$(ARCH)),)
ifeq ($(cc-family),clang)
ldso-address-flags := -Wl,--image-base=$(ldso-text-segment)
else
ldso-address-flags := -Wl,-Ttext-segment=$(ldso-text-segment)
endif
else
ldso-address-flags := -Wl,-Ttext-segment=$(ldso-text-segment)
endif
ldso-link-flags := $(call gcc-only,-no-pie)

$(O)/user/ldso.elf: $(target-user-ldso)
	@mkdir -p $$(dirname $@)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) \
		$(default-ccflags) \
		$(default-cflags) \
		-static $(ldso-link-flags) -fno-pic $(call gcc-only,-fplt) \
		-fno-lto \
		-fno-stack-protector \
		-fno-zero-initialized-in-bss \
		-Wl,--no-undefined \
		-Wl,--no-dynamic-linker \
		-Wl,-z,max-page-size=4096 \
		-Wl,-z,common-page-size=4096 \
		$(ldso-address-flags) \
		-Wl,-e,ldso_entry \
		$^ \
		$(default-libs) \
		-o $@

target-user += $(O)/user/ldso.stripped.elf

target-user-dlopen-dep += $(O)/user/ldso/tests/plugin-dep.c.o
target-flags-user-libdlopen-dep.so += -Wl,-soname,libdlopen-dep.so
$(O)/user/libdlopen-dep.so: $(target-user-dlopen-dep)

target-user-dlopen-scope-leaf += $(O)/user/ldso/tests/scope-leaf.c.o
target-flags-user-libdlopen-scope-leaf.so += -Wl,-soname,libdlopen-scope-leaf.so
$(O)/user/libdlopen-scope-leaf.so: $(target-user-dlopen-scope-leaf)

target-user-dlopen-scope-mid += $(O)/user/ldso/tests/scope-mid.c.o
target-user-dlopen-scope-mid += $(O)/user/libdlopen-scope-leaf.so
target-flags-user-libdlopen-scope-mid.so += -Wl,-soname,libdlopen-scope-mid.so
$(O)/user/libdlopen-scope-mid.so: $(target-user-dlopen-scope-mid)

target-user-dlopen-scope-root += $(O)/user/ldso/tests/scope-root.c.o
target-user-dlopen-scope-root += $(O)/user/libdlopen-scope-mid.so
target-flags-user-libdlopen-scope-root.so += -Wl,-soname,libdlopen-scope-root.so
$(O)/user/libdlopen-scope-root.so: $(target-user-dlopen-scope-root)

target-user-dlopen-order-first += $(O)/user/ldso/tests/order-first.c.o
target-flags-user-libdlopen-order-first.so += -Wl,-soname,libdlopen-order-first.so
$(O)/user/libdlopen-order-first.so: $(target-user-dlopen-order-first)

target-user-dlopen-order-second += $(O)/user/ldso/tests/order-second.c.o
target-flags-user-libdlopen-order-second.so += -Wl,-soname,libdlopen-order-second.so
$(O)/user/libdlopen-order-second.so: $(target-user-dlopen-order-second)

target-user-dlopen-order-root += $(O)/user/ldso/tests/order-root.c.o
target-user-dlopen-order-root += $(O)/user/libdlopen-order-first.so
target-user-dlopen-order-root += $(O)/user/libdlopen-order-second.so
target-flags-user-libdlopen-order-root.so += -Wl,-soname,libdlopen-order-root.so
target-flags-user-libdlopen-order-root.so += -Wl,--no-as-needed
$(O)/user/libdlopen-order-root.so: $(target-user-dlopen-order-root)

target-user-dlopen-shared-dep += $(O)/user/ldso/tests/shared-dep.c.o
target-flags-user-libdlopen-shared-dep.so += -Wl,-soname,libdlopen-shared-dep.so
$(O)/user/libdlopen-shared-dep.so: $(target-user-dlopen-shared-dep)

target-user-dlopen-shared-a += $(O)/user/ldso/tests/shared-a.c.o
target-user-dlopen-shared-a += $(O)/user/libdlopen-shared-dep.so
target-flags-user-libdlopen-shared-a.so += -Wl,-soname,libdlopen-shared-a.so
$(O)/user/libdlopen-shared-a.so: $(target-user-dlopen-shared-a)

target-user-dlopen-shared-b += $(O)/user/ldso/tests/shared-b.c.o
target-user-dlopen-shared-b += $(O)/user/libdlopen-shared-dep.so
target-flags-user-libdlopen-shared-b.so += -Wl,-soname,libdlopen-shared-b.so
$(O)/user/libdlopen-shared-b.so: $(target-user-dlopen-shared-b)

target-user-dlopen-plugin += $(O)/user/ldso/tests/plugin.c.o
target-user-dlopen-plugin += $(O)/user/libdlopen-dep.so
target-flags-user-libdlopen-plugin.so += -Wl,-soname,libdlopen-plugin.so
target-flags-user-libdlopen-plugin.so += -Wl,-rpath,\$$ORIGIN/dlopen
target-flags-user-libdlopen-plugin.so += -Wl,-init,plugin_legacy_init
target-flags-user-libdlopen-plugin.so += -Wl,-fini,plugin_legacy_fini
$(O)/user/libdlopen-plugin.so: $(target-user-dlopen-plugin)

target-user-dlopen-user += $(O)/user/ldso/tests/user-plugin.c.o
target-flags-user-libdlopen-user.so += -Wl,-soname,libdlopen-user.so
$(O)/user/libdlopen-user.so: $(target-user-dlopen-user)

target-user-dlopen-tls += $(O)/user/ldso/tests/tls-plugin.c.o
target-flags-user-libdlopen-tls.so += -Wl,-soname,libdlopen-tls.so
target-flags-user-libdlopen-tls.so += -Wl,--unresolved-symbols=ignore-all
$(O)/user/libdlopen-tls.so: $(target-user-dlopen-tls)

target-user-dlopen-bad += $(O)/user/ldso/tests/bad-plugin.c.o
target-user-dlopen-bad += $(O)/user/libdlopen-dep.so
target-flags-user-libdlopen-bad.so += -Wl,-soname,libdlopen-bad.so
target-flags-user-libdlopen-bad.so += -Wl,--unresolved-symbols=ignore-all
$(O)/user/libdlopen-bad.so: $(target-user-dlopen-bad)

target-user += $(O)/user/libdlopen-dep.so $(O)/user/libdlopen-plugin.so
target-user += $(O)/user/libdlopen-user.so $(O)/user/libdlopen-tls.so
target-user += $(O)/user/libdlopen-bad.so
target-user += $(O)/user/libdlopen-scope-leaf.so
target-user += $(O)/user/libdlopen-scope-mid.so
target-user += $(O)/user/libdlopen-scope-root.so
target-user += $(O)/user/libdlopen-order-first.so
target-user += $(O)/user/libdlopen-order-second.so
target-user += $(O)/user/libdlopen-order-root.so
target-user += $(O)/user/libdlopen-shared-dep.so
target-user += $(O)/user/libdlopen-shared-a.so
target-user += $(O)/user/libdlopen-shared-b.so

target-user-dlopen-selftest += $(O)/user/ldso/tests/selftest.c.o
target-user-dlopen-selftest += $(O)/user/ldso/tests/reloc-selftest.c.o

target-user-undefined-link += $(O)/user/ldso/tests/undefined-link.c.o
$(O)/user/undefined-link.elf: $(target-user-undefined-link)

.PHONY: check-user-undefined
check-user-undefined: $(O)/user/start.c.o $(O)/user/libc.so $(target-user-undefined-link)
	@python3 $(TOPDIR)/utils/check-user-undefined.py $(O) $(ARCH)
