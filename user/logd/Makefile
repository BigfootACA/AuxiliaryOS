target-user-logd += $(O)/user/logd/main.c.o
target-user-logd += $(O)/user/logd/dispatch.c.o
target-user-logd += $(O)/user/logd/store.c.o
target-user-logd += $(O)/user/logd/server.c.o
target-user-logd += $(O)/user/logd/syslog.c.o
target-user-logd += $(O)/user/logd/format.c.o
target-user-logd += $(O)/user/logd/logctl.c.o
target-user-logd += $(O)/user/logd/logcat.c.o
target-user-logd += $(O)/user/multicall.c.o
target-user-logd += $(O)/user/libcjson.so
target-flags-user-logd += -I$(TOPDIR)/libs/cjson/upstream
$(O)/user/logd.elf: $(target-user-logd)
target-user += $(O)/user/logd.stripped.elf

target-user-logd-selftest += $(O)/user/logd/tests/selftest.c.o
target-user-logd-selftest += $(O)/user/logd/tests/unix-stream.c.o
target-user-logd-selftest += $(O)/user/logd/tests/fair-writers.c.o
target-user-logd-selftest += $(O)/user/logd/tests/service-lines.c.o
target-user-logd-selftest += $(O)/user/logd/tests/ipcbus-stream.c.o
target-user-logd-selftest += $(O)/user/logd/tests/store.c.o
target-user-logd-selftest += $(O)/user/logd/format.c.o
target-user-logd-selftest += $(O)/user/libcjson.so
$(O)/user/logd/tests/store.c.o: $(TOPDIR)/user/logd/store.c
$(O)/user/logd-selftest.elf: $(target-user-logd-selftest)
logd-selftest: $(O)/user/logd-selftest.elf
.PHONY: logd-selftest
