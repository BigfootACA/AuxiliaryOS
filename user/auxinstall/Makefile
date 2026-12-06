target-user-auxinstall := \
	$(O)/user/auxinstall/main.c.o \
	$(O)/user/auxinstall/actions.c.o \
	$(O)/user/auxinstall/event-id.c.o \
	$(O)/user/auxinstall/helper.c.o \
	$(O)/user/auxinstall/journal.c.o \
	$(O)/user/auxinstall/mount.c.o \
	$(O)/user/auxinstall/relay.c.o \
	$(O)/user/auxinstall/runtime.c.o \
	$(O)/user/auxinstall/service.c.o \
	$(O)/user/auxinstall/sessions.c.o \
	$(O)/user/auxinstall/trust.c.o \
	$(O)/user/auxinstall/wasm.c.o

target-flags-user-auxinstall += \
	-I$(TOPDIR)/user/auxinstall \
	-I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional \
	-I$(TOPDIR)/libs/wamr \
	-I$(TOPDIR)/libs/wamr/upstream/core/iwasm/include
auxinstall-wamr-flags := \
	$(addprefix -I$(TOPDIR)/libs/wamr/,$(wamr-includes)) \
	-I$(TOPDIR)/kernel/lib/math/include \
	-include $(TOPDIR)/libs/wamr/config.h
target-flags-user-auxinstall-wasm.c.o += $(auxinstall-wamr-flags)
target-flags-user-auxinstall-runtime.c.o += $(auxinstall-wamr-flags)
target-flags-user-auxinstall-tests-wasm.c.o += $(auxinstall-wamr-flags)

auxinstall-libs := $(O)/user/libauxinstall.a \
	$(O)/libs/monocypher/builtin.a $(O)/libs/wamr.a $(O)/user/libmath.a $(O)/user/libc.so
$(O)/user/auxinstall.elf: $(target-user-auxinstall) $(auxinstall-libs)
target-user += $(O)/user/auxinstall.stripped.elf

target-user-auxinstall-helper-selftest := \
	$(O)/user/auxinstall/tests/helper.c.o \
	$(O)/user/auxinstall/actions.c.o \
	$(O)/user/auxinstall/helper.c.o
$(O)/user/auxinstall-helper-selftest.elf: $(target-user-auxinstall-helper-selftest)
auxinstall-helper-selftest: $(O)/user/auxinstall-helper-selftest.elf
.PHONY: auxinstall-helper-selftest

target-user-auxinstall-event-selftest := \
	$(O)/user/auxinstall/tests/events.c.o \
	$(O)/user/auxinstall/event-id.c.o
$(O)/user/auxinstall-events-selftest.elf: $(target-user-auxinstall-event-selftest)
auxinstall-events-selftest: $(O)/user/auxinstall-events-selftest.elf
.PHONY: auxinstall-events-selftest

target-user-auxinstall-trust-selftest := \
	$(O)/user/auxinstall/tests/trust.c.o \
	$(O)/user/auxinstall/trust.c.o
$(O)/user/auxinstall/tests/trust.c.o: $(auxinstall-vector-header)
$(O)/user/auxinstall-trust-selftest.elf: \
	$(target-user-auxinstall-trust-selftest) $(O)/user/libauxinstall.a \
	$(O)/libs/monocypher/builtin.a
auxinstall-trust-selftest: $(O)/user/auxinstall-trust-selftest.elf
.PHONY: auxinstall-trust-selftest

target-user-auxinstall-mount-selftest := \
	$(O)/user/auxinstall/tests/mount.c.o \
	$(O)/user/auxinstall/mount.c.o
$(O)/user/auxinstall-mount-selftest.elf: \
	$(target-user-auxinstall-mount-selftest) $(O)/user/libc.so
auxinstall-mount-selftest: $(O)/user/auxinstall-mount-selftest.elf
.PHONY: auxinstall-mount-selftest

target-user-auxinstall-wasm-selftest := \
	$(O)/user/auxinstall/tests/wasm.c.o \
	$(O)/user/auxinstall/wasm.c.o \
	$(O)/user/auxinstall/runtime.c.o \
	$(O)/user/auxinstall/helper.c.o
$(O)/user/auxinstall-wasm-selftest.elf: \
	$(target-user-auxinstall-wasm-selftest) $(O)/libs/wamr.a $(O)/user/libc.so
auxinstall-wasm-selftest: $(O)/user/auxinstall-wasm-selftest.elf
.PHONY: auxinstall-wasm-selftest

