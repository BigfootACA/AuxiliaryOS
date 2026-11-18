target-user-alarmd-core += $(O)/user/alarmd/protocol.c.o
target-user-alarmd-core += $(O)/user/alarmd/rtc.c.o
target-user-alarmd-core += $(O)/user/alarmd/service.c.o

target-user-alarmd += $(O)/user/alarmd/main.c.o
target-user-alarmd += $(target-user-alarmd-core)

$(O)/user/alarmd.elf: $(target-user-alarmd)
target-user += $(O)/user/alarmd.stripped.elf

target-user-alarmd-selftest += $(O)/user/alarmd/tests/selftest.c.o
target-user-alarmd-selftest += $(target-user-alarmd-core)

$(O)/user/alarmd-selftest.elf: $(target-user-alarmd-selftest)

alarmd-selftest: $(O)/user/alarmd-selftest.elf
.PHONY: alarmd-selftest
