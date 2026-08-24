target-user-kinit-core += $(O)/user/kinit/supervisor.c.o

target-user-kinit += $(O)/user/kinit/main.c.o
target-user-kinit += $(target-user-kinit-core)

$(O)/user/kinit.elf: $(target-user-kinit)
target-user += $(O)/user/kinit.stripped.elf

target-user-kinit-supervisor-selftest += $(O)/user/kinit/tests/selftest.c.o
target-user-kinit-supervisor-selftest += $(target-user-kinit-core)

$(O)/user/kinit-supervisor-selftest.elf: $(target-user-kinit-supervisor-selftest)

kinit-supervisor-selftest: $(O)/user/kinit-supervisor-selftest.elf
.PHONY: kinit-supervisor-selftest
