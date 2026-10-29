target-user-bluetoothd += $(O)/user/bluetoothd/main.c.o
target-user-bluetoothd += $(O)/user/bluetoothd/daemon.c.o
target-user-bluetoothd += $(O)/user/bluetoothd/store.c.o
target-user-bluetoothd += $(O)/user/libconf.so

target-user-bluetoothd-selftest += $(O)/user/bluetoothd/selftest.c.o
target-user-bluetoothd-selftest += $(O)/user/bluetoothd/store.c.o
$(O)/user/bluetoothd-selftest.elf: $(target-user-bluetoothd-selftest)
bluetoothd-selftest: $(O)/user/bluetoothd-selftest.elf
.PHONY: bluetoothd-selftest

target-user-bluetoothd-secret-selftest += $(O)/user/bluetoothd/secret-selftest.c.o
target-user-bluetoothd-secret-selftest += $(O)/user/bluetoothd/store.c.o
target-user-bluetoothd-secret-selftest += $(O)/user/libconf.so
$(O)/user/bluetoothd-secret-selftest.elf: $(target-user-bluetoothd-secret-selftest)
