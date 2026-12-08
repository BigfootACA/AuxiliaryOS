target-user-bootctrl += $(O)/user/bootctrl/main.c.o $(O)/user/libbootctrl.so \
	$(O)/user/libgpt.so $(O)/user/libauxslot.a $(O)/user/libinstall.so \
	$(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a
target-flags-user-bootctrl += -I$(TOPDIR)/user/bootctrl -I$(TOPDIR)/user/libgpt \
	-I$(TOPDIR)/user/libinstall
$(O)/user/bootctrl.elf: $(target-user-bootctrl)

target-libs-bootctrl := $(O)/user/bootctrl/bootctrl.c.o
target-flags-user-libbootctrl += -fPIC -I$(TOPDIR)/user/libgpt
target-flags-user-libbootctrl.so += -Wl,-soname,libbootctrl.so -Wl,--hash-style=sysv
$(O)/user/libbootctrl.so: $(target-libs-bootctrl) $(O)/user/libgpt.so $(O)/user/libc.so
target-user += $(O)/user/libbootctrl.stripped.so

target-user-bootctrl-selftest += $(O)/user/bootctrl/tests/selftest.c.o $(O)/user/bootctrl/bootctrl.c.o $(O)/user/libgpt/gpt.c.o $(O)/user/libgpt.so $(O)/user/libauxslot.a $(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a
target-flags-user-bootctrl-selftest += -I$(TOPDIR)/user/bootctrl -I$(TOPDIR)/user/libgpt
target-flags-user-bootctrl-selftest.elf += -Wl,--wrap=pwrite -Wl,--wrap=pread
$(O)/user/bootctrl-selftest.elf: $(target-user-bootctrl-selftest)
