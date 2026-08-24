target-user-app-launcher += $(O)/user/app-launcher/association.c.o
target-user-app-launcher += $(O)/user/app-launcher/posix-backend.c.o

$(O)/user/app-launcher/builtin.a: $(target-user-app-launcher)

target-user-open += $(O)/user/app-launcher/main.c.o
$(O)/user/open.elf: $(target-user-open) $(O)/user/app-launcher/builtin.a
target-user += $(O)/user/open.stripped.elf

target-user-app-launcher-selftest += $(O)/user/app-launcher/tests/selftest.c.o
$(O)/user/app-launcher-selftest.elf: \
	$(target-user-app-launcher-selftest) \
	$(O)/user/app-launcher/builtin.a

app-launcher-selftest: $(O)/user/app-launcher-selftest.elf
.PHONY: app-launcher-selftest
