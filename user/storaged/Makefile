target-user-storaged-core += $(O)/user/storaged/volume.c.o
target-user-storaged-core += $(O)/user/storaged/policy.c.o
target-user-storaged-core += $(O)/user/storaged/format.c.o
target-user-storaged-core += $(O)/user/storaged/server.c.o
target-user-storaged-core += $(O)/user/storaged/group.c.o
target-user-storaged-core += $(O)/user/toolbox/mount_table.c.o

target-user-storaged += $(O)/user/storaged/main.c.o
target-user-storaged += $(target-user-storaged-core)

$(O)/user/storaged.elf: $(target-user-storaged)
target-user += $(O)/user/storaged.stripped.elf

target-user-storaged-selftest += $(O)/user/storaged/tests/selftest.c.o
target-user-storaged-selftest += $(O)/user/storaged/tests/service.c.o
target-user-storaged-selftest += $(target-user-storaged-core)

$(O)/user/storaged-selftest.elf: $(target-user-storaged-selftest)

storaged-selftest: $(O)/user/storaged-selftest.elf
.PHONY: storaged-selftest

target-user-storaged-usb-test += $(O)/user/storaged/tests/usb.c.o
target-user-storaged-usb-test += $(target-user-storaged-core)

$(O)/user/storaged-usb-test.elf: $(target-user-storaged-usb-test)

storaged-usb-test: $(O)/user/storaged-usb-test.elf
.PHONY: storaged-usb-test
