ifeq ($(ARCH),arm64)
target-user-kvm-test += $(O)/user/kvm-test/main.c.o
target-user-kvm-test += $(O)/user/kvm-test/power.c.o
target-user-kvm-test += $(O)/user/kvm-test/interrupt.c.o
target-user-kvm-test += $(O)/user/kvm-test/vgic.c.o
target-user-kvm-test += $(O)/user/kvm-test/cpu.c.o
target-user-kvm-test += $(O)/user/kvm-test/cpu-guest.S.o
target-user-kvm-test += $(O)/user/kvm-test/vgic-guest.S.o
target-user-kvm-test += $(O)/user/kvm-test/guest.S.o
target-user-mmap-pinned-selftest += $(O)/user/kvm-test/mmap.c.o
$(O)/user/mmap-pinned-selftest.elf: $(target-user-mmap-pinned-selftest)
mmap-pinned-selftest: $(O)/user/mmap-pinned-selftest.elf
.PHONY: mmap-pinned-selftest
endif
