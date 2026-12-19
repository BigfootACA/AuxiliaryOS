target-user-ktests += $(O)/user/ktest/dispatch.c.o
target-user-ktests += $(O)/user/ktest/apphost-input.c.o
target-user-ktests += $(O)/user/ktest/desktop-smoke-authorization.c.o
target-user-ktests += $(O)/user/ktest/desktop-test-shell.c.o
target-user-ktests += $(O)/user/ktest/desktop-output-gate.c.o
target-user-ktests += $(O)/user/multicall.c.o

include $(TOPDIR)/user/ktest/tests.mk

target-user-ktests += $(ktests-aggregates)
target-user-ktests += $(sort $(ktests-external-objs))
target-user-ktests += $(ktests-libs)
$(O)/user/ktests.elf: $(target-user-ktests)
target-user += $(O)/user/ktests.stripped.elf
ifeq ($(ARCH),arm64)
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/arm64-context.c.o \
	$(O)/user/ktests/obj/user/ktest/arm64-context.S.o \
	$(O)/user/ktests/obj/user/ktest/arm64-got.c.o
$(O)/user/arm64-state-stress.elf: $(O)/user/ktest/arm64-standalone.c.o \
	$(O)/user/ktest/arm64-context.c.o $(O)/user/ktest/arm64-context.S.o \
	$(O)/user/ktest/arm64-got.c.o
target-user += $(O)/user/arm64-state-stress.stripped.elf
endif
ktests: $(O)/user/ktests.elf
.PHONY: ktests

ifeq ($(TEST_FIXTURES),1)
$(O)/user/mac-exec-probe.elf: $(O)/user/ktest/mac-exec-probe.c.o
endif
$(O)/user/firmware-access.elf: $(O)/user/ktest/firmware-access.c.o
$(O)/user/link-abi.elf: $(O)/user/ktest/link-abi.c.o $(O)/user/ktest/link.c.o
ifeq ($(CONFIG_MODULE_SELFTEST),y)
$(O)/user/module-commands.elf: $(O)/user/ktest/module-commands.c.o $(O)/user/ktools/modules.c.o
endif
