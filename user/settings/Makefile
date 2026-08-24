target-user-settings-core += $(O)/user/settings/model.c.o
target-user-settings-core += $(O)/user/settings/backend-posix.c.o
target-user-settings-core += $(O)/user/settings/render.c.o
target-user-settings-core += $(O)/user/settings/input.c.o
target-user-settings-core += $(O)/user/settings/application.c.o
target-user-settings-core += $(O)/user/settings/accessibility.c.o

target-user-settings += $(O)/user/settings/main.c.o
target-user-settings += $(target-user-settings-core)
target-user-settings += $(O)/user/gui/builtin.a

$(O)/user/settings.elf: $(target-user-settings)
target-user += $(O)/user/settings.stripped.elf

target-user-settings-selftest += $(O)/user/settings/tests/selftest.c.o
target-user-settings-selftest += $(target-user-settings-core)
target-user-settings-selftest += $(O)/user/gui/builtin.a

$(O)/user/settings-selftest.elf: $(target-user-settings-selftest)

settings-selftest: $(O)/user/settings-selftest.elf
.PHONY: settings-selftest
