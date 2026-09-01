target-user-terminal-core += $(O)/user/terminal/screen.c.o
target-user-terminal-core += $(O)/user/terminal/selection.c.o
target-user-terminal-core += $(O)/user/terminal/clipboard.c.o
target-user-terminal-core += $(O)/user/terminal/search.c.o
target-user-terminal-core += $(O)/user/terminal/keyboard.c.o
target-user-terminal-core += $(O)/user/terminal/pointer.c.o
target-user-terminal-core += $(O)/user/terminal/backend-posix.c.o
target-user-terminal-core += $(O)/user/terminal/application.c.o
target-user-terminal-core += $(O)/user/terminal/accessibility.c.o

target-user-terminal += $(O)/user/terminal/main.c.o
target-user-terminal += $(target-user-terminal-core)
target-user-terminal += $(O)/user/gui/wm-client.c.o
target-user-terminal += $(O)/user/gui/builtin.a
target-user-terminal += $(O)/user/liblvgl.so

$(O)/user/terminal.elf: $(target-user-terminal)
target-user += $(O)/user/terminal.stripped.elf

target-user-terminal-selftest += $(O)/user/terminal/tests/selftest.c.o
target-user-terminal-selftest += $(target-user-terminal-core)
target-user-terminal-selftest += $(O)/user/gui/builtin.a
target-user-terminal-selftest += $(O)/user/liblvgl.so

$(O)/user/terminal-selftest.elf: $(target-user-terminal-selftest)

terminal-selftest: $(O)/user/terminal-selftest.elf
.PHONY: terminal-selftest
