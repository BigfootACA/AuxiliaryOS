target-user-desktop-session-core += $(O)/user/desktop-session/options.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/outputs.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/supervisor.c.o

target-user-desktop-session += $(O)/user/desktop-session/main.c.o
target-user-desktop-session += $(target-user-desktop-session-core)

$(O)/user/desktop-session.elf: $(target-user-desktop-session)
target-user += $(O)/user/desktop-session.stripped.elf

target-user-desktop-session-selftest += $(O)/user/desktop-session/tests/selftest.c.o
target-user-desktop-session-selftest += $(O)/user/desktop-session/tests/output-selftest.c.o
target-user-desktop-session-selftest += $(target-user-desktop-session-core)

$(O)/user/desktop-session-selftest.elf: $(target-user-desktop-session-selftest)

desktop-session-selftest: $(O)/user/desktop-session-selftest.elf
.PHONY: desktop-session-selftest
