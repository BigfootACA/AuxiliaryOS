target-user-regedit-core += $(O)/user/regedit/core.c.o
target-flags-user-regedit += -I$(TOPDIR)/libs/hivex/include

target-user-regedit += $(O)/user/regedit/main.c.o $(O)/user/regedit/dispatch.c.o
target-user-regedit += $(O)/user/bcdedit/main.c.o $(O)/user/multicall.c.o
target-user-regedit += $(target-user-regedit-core) $(target-user-bcdedit)
target-user-regedit += $(O)/user/libhivex.so
$(O)/user/regedit.elf: $(target-user-regedit)
target-user += $(O)/user/regedit.stripped.elf

target-user-regedit-selftest += $(O)/user/regedit/tests/selftest.c.o
target-user-regedit-selftest += $(target-user-regedit-core)
target-user-regedit-selftest += $(O)/user/gui/tests/hive-fixture.c.o
target-user-regedit-selftest += $(O)/user/libhivex.so
target-flags-user-regedit-tests-selftest.c.o += \
	-I$(TOPDIR)/libs/hivex/include -I$(TOPDIR)/libs/hivex/lib \
	-I$(TOPDIR)/libs/hivex/compat
target-flags-user-gui-tests-hive-fixture.c.o += -I$(TOPDIR)/libs/hivex/include
$(O)/user/regedit-selftest.elf: $(target-user-regedit-selftest)
target-user += $(O)/user/regedit-selftest.stripped.elf

target-user-hive-parsing += $(O)/user/regedit/tests/hive-parsing.c.o
target-user-hive-parsing += $(O)/user/gui/tests/hive-fixture.c.o
target-user-hive-parsing += $(O)/user/libhivex.so
target-flags-user-regedit-tests-hive-parsing.c.o += \
	-I$(TOPDIR)/libs/hivex/include -I$(TOPDIR)/libs/hivex/lib \
	-I$(TOPDIR)/libs/hivex/compat
$(O)/user/hive-parsing.elf: $(target-user-hive-parsing)
target-user += $(O)/user/hive-parsing.stripped.elf

regedit-selftest: $(O)/user/regedit-selftest.elf
.PHONY: regedit-selftest
