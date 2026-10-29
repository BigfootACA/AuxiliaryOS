target-flags-user-bcdedit += -I$(TOPDIR)/user/libbcdedit
target-user-bcdedit += $(O)/user/bcdedit/main.c.o
target-user-bcdedit += $(O)/user/libbcdedit.so
target-user-bcdedit += $(O)/user/libhivex.so

$(O)/user/bcdedit.elf: $(target-user-bcdedit)
target-user += $(O)/user/bcdedit.stripped.elf

target-user-bcdedit-selftest += $(O)/user/bcdedit/tests/selftest.c.o
target-user-bcdedit-selftest += $(O)/user/libbcdedit.so
target-user-bcdedit-selftest += $(O)/user/libhivex.so
target-flags-user-bcdedit-tests-selftest.c.o += -I$(TOPDIR)/libs/hivex/include
$(O)/user/bcdedit-selftest.elf: $(target-user-bcdedit-selftest)
target-user += $(O)/user/bcdedit-selftest.stripped.elf

bcdedit-selftest: $(O)/user/bcdedit-selftest.elf
.PHONY: bcdedit-selftest

target-user-bcdedit-compat-selftest += $(O)/user/bcdedit/tests/compat.c.o
target-user-bcdedit-compat-selftest += $(O)/user/libbcdedit.so $(O)/user/libhivex.so
target-flags-user-bcdedit-tests-compat.c.o += -I$(TOPDIR)/libs/hivex/include
$(O)/user/bcdedit-compat-selftest.elf: $(target-user-bcdedit-compat-selftest)
target-user += $(O)/user/bcdedit-compat-selftest.stripped.elf

bcdedit-compat-selftest: $(O)/user/bcdedit-compat-selftest.stripped.elf
.PHONY: bcdedit-compat-selftest
