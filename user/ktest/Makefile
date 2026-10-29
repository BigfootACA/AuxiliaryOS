target-user-ktests += $(O)/user/ktest/dispatch.c.o
target-user-ktests += $(O)/user/multicall.c.o

include $(TOPDIR)/user/ktest/tests.mk

target-user-ktests += $(ktests-aggregates)
target-user-ktests += $(sort $(ktests-external-objs))
target-user-ktests += $(sort $(ktests-libs))
$(O)/user/ktests.elf: $(target-user-ktests)
target-user += $(O)/user/ktests.stripped.elf
ktests: $(O)/user/ktests.elf
.PHONY: ktests
