target-user-desktop-shell-core += $(O)/user/desktop-shell/model.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/layout.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/render.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/input.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/accessibility.c.o

target-user-desktop-shell += $(O)/user/desktop-shell/main.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/system.c.o
target-user-desktop-shell += $(target-user-desktop-shell-core)
target-user-desktop-shell += $(O)/user/gui/builtin.a

$(O)/user/desktop-shell.elf: $(target-user-desktop-shell)
target-user += $(O)/user/desktop-shell.stripped.elf

target-user-desktop-shell-selftest += $(O)/user/desktop-shell/tests/selftest.c.o
target-user-desktop-shell-selftest += $(target-user-desktop-shell-core)
target-user-desktop-shell-selftest += $(O)/user/gui/builtin.a

$(O)/user/desktop-shell-selftest.elf: $(target-user-desktop-shell-selftest)

desktop-shell-selftest: $(O)/user/desktop-shell-selftest.elf
.PHONY: desktop-shell-selftest

target-user-desktop-shell-accessibility-selftest += \
	$(O)/user/desktop-shell/tests/accessibility-selftest.c.o
target-user-desktop-shell-accessibility-selftest += \
	$(target-user-desktop-shell-core)
target-user-desktop-shell-accessibility-selftest += $(O)/user/gui/builtin.a

$(O)/user/desktop-shell-accessibility-selftest.elf: \
	$(target-user-desktop-shell-accessibility-selftest)

desktop-shell-accessibility-selftest: \
	$(O)/user/desktop-shell-accessibility-selftest.elf
.PHONY: desktop-shell-accessibility-selftest
