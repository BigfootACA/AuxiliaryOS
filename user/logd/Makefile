target-user-logd += $(O)/user/logd/main.c.o
target-user-logd += $(O)/user/logd/store.c.o
target-user-logd += $(O)/user/logd/server.c.o
target-user-logd += $(O)/user/logd/syslog.c.o
target-user-logd += $(O)/user/libcjson.so
target-flags-user-logd += -I$(TOPDIR)/libs/cjson/upstream
$(O)/user/logd.elf: $(target-user-logd)
target-user += $(O)/user/logd.stripped.elf

target-user-logctl += $(O)/user/logd/logctl.c.o
$(O)/user/logctl.elf: $(target-user-logctl)
target-user += $(O)/user/logctl.stripped.elf

target-user-logcat += $(O)/user/logd/logcat.c.o
target-user-logcat += $(O)/user/logd/format.c.o
$(O)/user/logcat.elf: $(target-user-logcat)
target-user += $(O)/user/logcat.stripped.elf

target-user-logd-selftest += $(O)/user/logd/tests/selftest.c.o
target-user-logd-selftest += $(O)/user/logd/tests/unix-stream.c.o
target-user-logd-selftest += $(O)/user/logd/tests/fair-writers.c.o
target-user-logd-selftest += $(O)/user/logd/tests/service-lines.c.o
target-user-logd-selftest += $(O)/user/logd/tests/ipcbus-stream.c.o
target-user-logd-selftest += $(O)/user/logd/store.c.o
target-user-logd-selftest += $(O)/user/logd/format.c.o
target-user-logd-selftest += $(O)/user/libcjson.so
$(O)/user/logd-selftest.elf: $(target-user-logd-selftest)
logd-selftest: $(O)/user/logd-selftest.elf
.PHONY: logd-selftest
