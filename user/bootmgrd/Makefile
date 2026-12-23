target-user-bootmgrd-core += $(O)/user/bootmgrd/server.c.o
target-user-bootmgrd-core += $(O)/user/bootmgrd/efi.c.o
target-user-bootmgrd-core += $(O)/user/bootmgrd/boot.c.o
target-user-bootmgrd-core += $(O)/user/bootmgrd/dma.c.o
target-user-bootmgrd-core += $(O)/user/bootmgrd/bootdebug.c.o
target-user-bootmgrd-core += $(O)/user/libbcdedit.so
target-user-bootmgrd-core += $(O)/user/libhivex.so
target-user-bootmgrd-core += $(O)/user/bootmgrd/items.c.o
target-user-bootmgrd-core += $(O)/user/bootmgrd/item-linux.c.o
target-user-bootmgrd-core += $(O)/user/boot-linux/boot.c.o
target-user-bootmgrd-core += $(O)/user/boot-linux/config.c.o
target-user-bootmgrd-core += $(O)/user/boot-linux/checks.c.o
target-user-bootmgrd-core += $(target-user-boot-linux-kexec)
target-user-bootmgrd-core += $(O)/user/efi/client.c.o
target-user-bootmgrd-core += $(target-user-bootmenu-core)
target-user-bootmgrd-core += $(O)/user/bootmenu/boot-item-list.c.o
target-user-bootmgrd-core += $(O)/user/bootmenu/boot-item-store.c.o
target-user-bootmgrd-core += $(O)/user/libconf.so

target-user-bootmgrd += $(O)/user/bootmgrd/main.c.o
target-user-bootmgrd += $(target-user-bootmgrd-core)
ifeq ($(TEST_FIXTURES),1)
target-user-bootmgrd += $(O)/user/bootmgrd/tests/firmware.c.o
target-user-bootmgrd += $(O)/user/bootmgrd/tests/shutdown.c.o
target-flags-user-bootmgrd += -DBOOTMGRD_TEST_FIXTURES
endif

$(O)/user/bootmgrd.elf: $(target-user-bootmgrd)

target-user-bootmgrd-selftest += $(O)/user/bootmgrd/tests/selftest.c.o
target-user-bootmgrd-selftest += $(target-user-bootmgrd-core)

$(O)/user/bootmgrd-selftest.elf: $(target-user-bootmgrd-selftest)

bootmgrd-selftest: $(O)/user/bootmgrd-selftest.elf
.PHONY: bootmgrd-selftest

target-user-bootmgrd-shutdown-test += $(O)/user/bootmgrd/tests/reset-run.c.o

$(O)/user/bootmgrd-shutdown-test.elf: $(target-user-bootmgrd-shutdown-test)

target-user-bootmgrd-startup-test += $(O)/user/bootmgrd/tests/startup.c.o
target-user-bootmgrd-startup-test += $(target-user-bootmgrd-core)
target-flags-user-bootmgrd-startup-test.elf += -Wl,--wrap=ipcbus_create_method
$(O)/user/bootmgrd-startup-test.elf: $(target-user-bootmgrd-startup-test)

target-user-bootmgrd-efi-error-test += $(O)/user/bootmgrd/tests/writer-error.c.o
target-user-bootmgrd-efi-error-test += $(O)/user/bootmgrd/efi.c.o
target-flags-user-bootmgrd-efi-error-test.elf += -Wl,--wrap=ipcbus_write_map_end
$(O)/user/bootmgrd-efi-error-test.elf: $(target-user-bootmgrd-efi-error-test)

target-user-bootmgrd-firmware-test += $(O)/user/bootmgrd/tests/firmware-run.c.o
$(O)/user/bootmgrd-firmware-test.elf: $(target-user-bootmgrd-firmware-test)
