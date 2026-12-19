target-user-libauxmediasession += $(O)/user/media-session/protocol.c.o
target-user-libauxmediasession += $(O)/user/media-session/client.c.o
$(O)/user/libauxmediasession.so: $(target-user-libauxmediasession) $(O)/user/libc.so
target-flags-user-libauxmediasession.so += -Wl,-soname,libauxmediasession.so
target-user += $(O)/user/libauxmediasession.stripped.so

target-user-media-sessiond += $(O)/user/media-session/main.c.o
target-user-media-sessiond += $(O)/user/media-session/daemon.c.o
target-user-media-sessiond += $(O)/user/media-session/input.c.o
target-user-media-sessiond += $(O)/user/libauxmediasession.so
$(O)/user/media-sessiond.elf: $(target-user-media-sessiond)
target-user += $(O)/user/media-sessiond.stripped.elf
media-sessiond: $(O)/user/media-sessiond.elf
.PHONY: media-sessiond

target-user-media-session-selftest += $(O)/user/media-session/selftest.c.o
target-user-media-session-selftest += $(O)/user/media-session/daemon-selftest.c.o
target-user-media-session-selftest += $(O)/user/media-session/input.c.o
target-user-media-session-selftest += $(O)/user/libauxmediasession.so
$(O)/user/media-session-selftest.elf: $(target-user-media-session-selftest)
target-user += $(O)/user/media-session-selftest.stripped.elf
media-session-selftest: $(O)/user/media-session-selftest.elf
.PHONY: media-session-selftest
