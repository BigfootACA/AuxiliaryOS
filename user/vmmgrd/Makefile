# SPDX-License-Identifier: LGPL-3.0-or-later
target-user-vmmgrd += $(O)/user/vmmgrd/main.c.o
target-user-vmmgrd += $(O)/user/vmmgrd/core.c.o
target-user-vmmgrd += $(O)/user/vmmgrd/bus.c.o
target-user-vmmgrd += $(O)/user/vmmgrd/cgroup.c.o
vmmgrd-runtime-sources := worker native request lifecycle operations
target-user-vmmgrd += $(addprefix $(O)/user/vmmgrd/,$(addsuffix .c.o,$(vmmgrd-runtime-sources)))
target-user-vmmgrd += $(O)/user/vm-host/dtb.c.o $(O)/user/vm-host/error.c.o
target-user-vmmgrd += $(O)/libs/libfdt/builtin.a
$(O)/user/vmmgrd.elf: $(target-user-vmmgrd)
target-user += $(O)/user/vmmgrd.stripped.elf

vmmgrd: $(O)/user/vmmgrd.elf
.PHONY: vmmgrd

target-user-vmmgrd-selftest += $(O)/user/vmmgrd/tests/service.c.o
target-user-vmmgrd-selftest += $(O)/user/vmmgrd/core.c.o
target-user-vmmgrd-selftest += $(O)/user/vmmgrd/bus.c.o
target-user-vmmgrd-selftest += $(filter-out $(O)/user/vmmgrd/main.c.o,$(target-user-vmmgrd))
$(O)/user/vmmgrd-selftest.elf: $(target-user-vmmgrd-selftest)

ifeq ($(CONFIG_SELFTEST),y)
target-user-vmmgrd-owner-selftest += $(O)/user/vmmgrd/tests/owner.c.o
target-user-vmmgrd-owner-selftest += $(O)/user/libc/ipcbus-client.c.o
target-user-vmmgrd-owner-selftest += $(filter-out $(O)/user/vmmgrd/main.c.o,$(target-user-vmmgrd))
target-flags-user-vmmgrd-owner-selftest.elf += -Wl,--wrap=ipcbus_sys_call_async
$(O)/user/vmmgrd-owner-selftest.elf: $(target-user-vmmgrd-owner-selftest)

ifeq ($(ARCH),arm64)
target-user-vmmgrd-runtime-selftest += $(O)/user/vmmgrd/tests/runtime.c.o
target-user-vmmgrd-runtime-selftest += $(O)/user/vmmgrd/tests/guest.S.o
$(O)/user/vmmgrd-runtime-selftest.elf: $(target-user-vmmgrd-runtime-selftest)
endif
endif

vmmgrd-host-test: $(O)/tests/vmmgrd-host
	$<

$(O)/tests/vmmgrd-host: $(TOPDIR)/user/vmmgrd/tests/admission.c \
		$(TOPDIR)/user/vmmgrd/core.c $(TOPDIR)/user/vmmgrd/vmmgrd.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -Wall -Wextra -Werror -pthread -g \
		$(TOPDIR)/user/vmmgrd/tests/admission.c \
		$(TOPDIR)/user/vmmgrd/core.c -o $@
.PHONY: vmmgrd-host-test
