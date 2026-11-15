ifeq ($(ARCH),arm64)
target-user-vm-host-selftest += $(O)/user/vm-host/tests/main.c.o
target-user-vm-host-selftest += $(O)/user/vm-host/tests/selftest.c.o
target-user-vm-host-selftest += $(O)/user/vm-host/json.c.o
target-user-vm-host-selftest += $(O)/user/vm-host/error.c.o
target-user-vm-host-selftest += $(O)/user/vm-host/layout.c.o
target-user-vm-host-selftest += $(O)/user/vm-host/dtb.c.o
target-user-vm-host-selftest += $(O)/user/libcjson.so
target-flags-user-vm-host += -I$(TOPDIR)/libs/cjson/upstream
$(O)/user/vm-host-selftest.elf: $(target-user-vm-host-selftest) $(O)/libs/libfdt/builtin.a
endif
