# CRT entry lives in each dynamic executable, not in libc.so.
LIBC_ARCH_DIR = $(if $(filter riscv64 riscv32,$(ARCH)),riscv,$(ARCH))
target-user-libc-so += $(O)/user/libc/$(LIBC_ARCH_DIR).S.o
target-user-libc-so += $(O)/user/libc/start.c.o
target-user-libc-so += $(O)/user/libc/linux.c.o
target-user-libc-so += $(O)/user/libc/exit.c.o
target-user-libc-so += $(O)/user/libc/abort.c.o
target-user-libc-so += $(O)/user/libc/memory.c.o
target-user-libc-so += $(O)/user/libc/crypt.c.o
target-user-libc-so += $(O)/user/libc/errno.c.o
target-user-libc-so += $(O)/user/libc/print.c.o
target-user-libc-so += $(O)/user/libc/stdio.c.o
target-user-libc-so += $(O)/user/libc/scan.c.o
target-user-libc-so += $(O)/user/libc/math.c.o
target-flags-user-libc-math.c.o += \
	$(if $(filter 1,$(TOOLCHAIN_HALF_FLOAT_STUBS)),-DTOOLCHAIN_HALF_FLOAT_STUBS)
target-user-libc-so += $(O)/user/libc/unistd.c.o
target-user-libc-so += $(O)/user/libc/environment.c.o
target-user-libc-so += $(O)/user/libc/pwd.c.o
target-user-libc-so += $(O)/user/libc/random.c.o
target-user-libc-so += $(O)/user/libc/pty.c.o
target-user-libc-so += $(O)/user/libc/pthread.c.o
target-user-libc-so += $(O)/user/libc/pidfd.c.o
target-user-libc-so += $(O)/user/libc/fs.c.o
target-user-libc-so += $(O)/user/libc/perm.c.o
target-user-libc-so += $(O)/user/libc/events.c.o
target-user-libc-so += $(O)/user/libc/socket.c.o
target-user-libc-so += $(O)/user/libc/inet.c.o
target-user-libc-so += $(O)/user/libc/resolver.c.o
target-user-libc-so += $(O)/user/libc/resolver-bus.c.o
target-user-libc-so += $(O)/user/libc/resolver-wire.c.o
target-user-libc-so += $(O)/user/libc/time.c.o
target-user-libc-so += $(O)/user/libc/tz.c.o
target-user-libc-so += $(O)/user/libc/resource.c.o
target-user-libc-so += $(O)/user/libc/signal.c.o
target-user-libc-so += $(O)/user/libc/poll.c.o
target-user-libc-so += $(O)/user/libc/select.c.o
target-user-libc-so += $(O)/user/libc/epoll.c.o
target-user-libc-so += $(O)/user/libc/mman.c.o
target-user-libc-so += $(O)/user/libc/ipc.c.o
target-user-libc-so += $(O)/user/libc/ipcbus.c.o
target-user-libc-so += $(O)/user/libc/ipcbus-client.c.o
target-user-libc-so += $(O)/user/libc/ipcbus-list.c.o
target-user-libc-so += $(O)/user/libc/log.c.o
target-user-libc-so += $(O)/user/libc/system.c.o
target-user-libc-so += $(O)/user/libc/kexec.c.o
target-user-libc-so += $(O)/user/libc/convert.c.o
target-user-libc-so += $(O)/user/libc/getopt.c.o
target-user-libc-so += $(O)/user/libc/intl.c.o
target-user-libc-so += $(O)/user/libc/main.c.o
target-user-libc-so += $(O)/user/libc/dlfcn.c.o
ifneq ($(filter riscv32,$(ARCH)),)
target-user-libc-so += $(O)/user/libc/riscv32-div64.c.o
target-user-libc-so += $(O)/user/libc/riscv32-atomic.c.o
endif
target-user-libc-so += $(O)/libc/builtin.a
target-user-libc-so += $(O)/libs/stb/builtin.a
ifeq ($(ARCH),arm64)
target-user-sve-selftest += $(O)/user/libc/tests/sve-selftest.c.o
target-user-sve-selftest += $(O)/user/libc/tests/sve-state.S.o
# The string routines start.c picks over the portable fallbacks, and the names bound to them.
target-user-libc-so += $(O)/user/libc/string-aarch64.S.o
target-user-libc-so += $(O)/libs/optimized-routines/builtin.a
endif

# Keep the old list name for any static selftest that still embeds libc objects.
target-user-libc := $(O)/user/start.c.o $(target-user-libc-so)

target-flags-user-libc += -fPIC
# Static libgcc helpers stay hidden behind an LTO shared-library link.
ifneq ($(filter arm arm64,$(ARCH)),)
target-flags-user-libc += -fno-lto
endif
# CRT must be non-LTO so -fno-lto apps (e.g. iperf3) can resolve -e user_start.
target-flags-user-start.c.o += -fPIC -fno-lto

target-flags-user-libc.so += \
	-Wl,-soname,libc.so \
	-Wl,--hash-style=sysv \
	-Wl,--unresolved-symbols=ignore-all

$(O)/user/libc.so: $(target-user-libc-so)
target-user += $(O)/user/libc.stripped.so

libc-undefined-check := $(O)/user/libc.undefined-check
target-user += $(libc-undefined-check)

$(libc-undefined-check): $(O)/user/libc.so
	@echo "  CHECK   $$(realpath --relative-to=$(O) $<) undefined symbols"
	@unexpected="$$($(NM) -D --undefined-only $< | awk '{print $$NF}' | \
		grep -Evx '__ldso_(dl_iterate_phdr|dladdr|dlclose|dlopen|dlsym)')"; \
	if [ -n "$$unexpected" ]; then \
		echo "libc.so: unexpected undefined symbols:" >&2; \
		echo "$$unexpected" >&2; \
		exit 1; \
	fi
	@touch $@

target-user-libc-tz-selftest += $(O)/user/libc/tests/tz-selftest.c.o

$(O)/user/libc-tz-selftest.elf: $(target-user-libc-tz-selftest)

libc-tz-selftest: $(O)/user/libc-tz-selftest.elf
.PHONY: libc-tz-selftest

target-user-libc-string-selftest += $(O)/user/libc/tests/string-selftest.c.o

$(O)/user/libc-string-selftest.elf: $(target-user-libc-string-selftest)

libc-string-selftest: $(O)/user/libc-string-selftest.elf
.PHONY: libc-string-selftest

target-user-mmap-thread-selftest += $(O)/user/libc/tests/mmap-thread-selftest.c.o
$(O)/user/mmap-thread-selftest.elf: $(target-user-mmap-thread-selftest)
mmap-thread-selftest: $(O)/user/mmap-thread-selftest.elf
.PHONY: mmap-thread-selftest

target-user-shmat-thread-selftest += $(O)/user/libc/tests/shmat-thread-selftest.c.o
$(O)/user/shmat-thread-selftest.elf: $(target-user-shmat-thread-selftest)
shmat-thread-selftest: $(O)/user/shmat-thread-selftest.elf
.PHONY: shmat-thread-selftest

target-user-riscv-fork-selftest += $(O)/user/libc/tests/riscv-fork-selftest.c.o
$(O)/user/riscv-fork-selftest.elf: $(target-user-riscv-fork-selftest)
riscv-fork-selftest: $(O)/user/riscv-fork-selftest.elf
.PHONY: riscv-fork-selftest

target-user-ipcbus-death-selftest += $(O)/user/libc/tests/ipcbus-death-selftest.c.o
target-user-ipcbus-death-selftest += $(O)/user/libc/ipcbus-client.c.o
target-flags-user-ipcbus-death-selftest.elf += -Wl,--wrap=ipcbus_sys_call,--wrap=ipcbus_sys_call_async
$(O)/user/ipcbus-death-selftest.elf: $(target-user-ipcbus-death-selftest)
ipcbus-death-selftest: $(O)/user/ipcbus-death-selftest.elf
.PHONY: ipcbus-death-selftest
