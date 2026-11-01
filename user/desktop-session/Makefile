target-user-desktop-session-core += $(O)/user/desktop-session/options.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/outputs.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/supervisor.c.o

target-user-desktop-session += $(O)/user/desktop-session/main.c.o
target-user-desktop-session += $(target-user-desktop-session-core)

$(O)/user/desktop-session.elf: $(target-user-desktop-session)

target-user-desktop-session-selftest += $(O)/user/desktop-session/tests/selftest.c.o
target-user-desktop-session-selftest += $(O)/user/desktop-session/tests/output-selftest.c.o
target-user-desktop-session-selftest += $(target-user-desktop-session-core)

$(O)/user/desktop-session-selftest.elf: $(target-user-desktop-session-selftest)

target-user-desktop-output-gate += $(O)/user/desktop-session/tests/output-gate.c.o
$(O)/user/desktop-output-gate.elf: $(target-user-desktop-output-gate)

desktop-session-selftest: $(O)/user/desktop-session-selftest.elf
.PHONY: desktop-session-selftest
