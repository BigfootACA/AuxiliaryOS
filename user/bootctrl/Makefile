target-user-bootctrl += $(O)/user/bootctrl/main.c.o $(O)/user/libgpt.so
$(O)/user/bootctrl.elf: $(target-user-bootctrl)

target-user-bootctrl-selftest += $(O)/user/bootctrl/tests/selftest.c.o $(O)/user/libgpt/gpt.c.o
target-flags-user-bootctrl-selftest.elf += -Wl,--wrap=pwrite -Wl,--wrap=pread
$(O)/user/bootctrl-selftest.elf: $(target-user-bootctrl-selftest)
