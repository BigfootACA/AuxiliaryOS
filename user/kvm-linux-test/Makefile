ifeq ($(ARCH),arm64)
target-user-kvm-linux-test += $(O)/user/kvm-linux-test/main.c.o
target-user-kvm-linux-test += $(O)/user/kvm-linux-test/loader.c.o
target-user-kvm-linux-test += $(O)/user/kvm-linux-test/machine.c.o
target-user-kvm-linux-test += $(O)/user/kvm-linux-test/vcpu.c.o
target-user-kvm-linux-test += $(O)/user/kvm-linux-test/uart.c.o
$(O)/user/kvm-linux-test.elf: $(target-user-kvm-linux-test) $(O)/libs/libfdt/builtin.a
target-user += $(O)/user/kvm-linux-test.stripped.elf
endif
