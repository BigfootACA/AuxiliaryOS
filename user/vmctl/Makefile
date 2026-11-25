# SPDX-License-Identifier: LGPL-3.0-or-later
target-user-vmctl-core += $(O)/user/vmctl/client.c.o
target-user-vmctl += $(O)/user/vmctl/main.c.o
target-user-vmctl += $(target-user-vmctl-core)
target-user-vmctl += $(O)/user/busctl/value.c.o
target-user-vmctl += $(O)/user/libcjson.so
target-flags-user-vmctl += -I$(TOPDIR)/libs/cjson/upstream

$(O)/user/vmctl.elf: $(target-user-vmctl)
target-user += $(O)/user/vmctl.stripped.elf
vmctl: $(O)/user/vmctl.elf
.PHONY: vmctl

target-user-vmctl-selftest += $(O)/user/vmctl/tests/selftest.c.o
target-user-vmctl-selftest += $(target-user-vmctl-core)
target-user-vmctl-selftest += $(O)/user/busctl/value.c.o
target-user-vmctl-selftest += $(O)/user/libcjson.so
target-flags-user-vmctl-selftest += -I$(TOPDIR)/libs/cjson/upstream

$(O)/user/vmctl-selftest.elf: $(target-user-vmctl-selftest)
vmctl-selftest: $(O)/user/vmctl-selftest.elf
.PHONY: vmctl-selftest
