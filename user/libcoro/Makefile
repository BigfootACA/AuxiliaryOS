target-user-libcoro += $(O)/user/libcoro/context.c.o
target-user-libcoro += $(O)/user/libcoro/scheduler.c.o
target-user-libcoro += $(O)/user/libcoro/io.c.o
target-user-libcoro += $(O)/user/libcoro/fault.c.o
target-user-libcoro += $(O)/user/libcoro/bus.c.o
target-user-libcoro += $(O)/user/libcoro/diagnostics.c.o
target-user-libcoro += $(O)/user/libcoro/sync.c.o
target-user-libcoro += $(O)/user/libcoro/pool.c.o
target-user-libcoro += $(O)/user/libcoro/poller.c.o
target-user-libcoro += $(O)/user/libcoro/poll.c.o
target-user-libcoro += $(O)/user/libcoro/epoll.c.o
target-user-libcoro += $(O)/user/libcoro/process.c.o
target-user-libcoro += $(O)/user/libcoro/http.c.o
target-user-libcoro += $(O)/user/libcoro/blocking.c.o
target-user-libcoro += $(O)/user/libcoro/$(ARCH).S.o
target-flags-user-libcoro += -fPIC -fno-lto -Wno-undef
$(O)/user/libcoro.so: $(target-user-libcoro) $(O)/user/libc.so
target-flags-user-libcoro.so += -Wl,-soname,libcoro.so
target-user += $(O)/user/libcoro.stripped.so

target-user-coro-selftest += $(O)/user/libcoro/tests/context.c.o
target-user-coro-selftest += $(O)/user/libcoro/tests/native-abi.c.o
target-user-coro-selftest += $(O)/user/libcoro/tests/altstack.c.o
target-user-coro-selftest += $(O)/user/libcoro/tests/scheduler.c.o
target-user-coro-selftest += $(O)/user/libcoro/tests/bus-sync.c.o
target-user-coro-selftest += $(O)/user/libcoro/tests/process-file.c.o
target-user-coro-selftest += $(O)/user/libcoro/tests/http.c.o
target-user-coro-selftest += $(O)/user/libcoro/tests/$(ARCH).S.o
$(O)/user/coro-selftest.elf: $(target-user-coro-selftest) $(O)/user/libcoro.so
coro-selftest: $(O)/user/coro-selftest.elf
.PHONY: coro-selftest
