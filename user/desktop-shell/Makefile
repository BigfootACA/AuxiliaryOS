target-user-desktop-shell-core += $(O)/user/desktop-shell/model.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/layout.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/render.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/input.c.o

target-user-desktop-shell-selftest += $(O)/user/desktop-shell/tests/selftest.c.o
target-user-desktop-shell-selftest += $(target-user-desktop-shell-core)
target-user-desktop-shell-selftest += $(O)/user/gui/builtin.a

$(O)/user/desktop-shell-selftest.elf: $(target-user-desktop-shell-selftest)

desktop-shell-selftest: $(O)/user/desktop-shell-selftest.elf
.PHONY: desktop-shell-selftest
