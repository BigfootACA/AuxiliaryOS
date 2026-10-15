ifeq ($(ARCH),arm64)
target-user-kvm-test += $(O)/user/kvm-test/main.c.o
target-user-kvm-test += $(O)/user/kvm-test/power.c.o
target-user-kvm-test += $(O)/user/kvm-test/interrupt.c.o
target-user-kvm-test += $(O)/user/kvm-test/vgic.c.o
target-user-kvm-test += $(O)/user/kvm-test/cpu.c.o
target-user-kvm-test += $(O)/user/kvm-test/cpu-guest.S.o
target-user-kvm-test += $(O)/user/kvm-test/vgic-guest.S.o
target-user-kvm-test += $(O)/user/kvm-test/guest.S.o
$(O)/user/kvm-test.elf: $(target-user-kvm-test)
target-user += $(O)/user/kvm-test.stripped.elf
endif
