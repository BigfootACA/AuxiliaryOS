ifeq ($(ARCH),arm64)
target-user-kvm-linux-test += $(O)/user/kvm-linux-test/main.c.o
$(O)/user/kvm-linux-test.elf: $(target-user-kvm-linux-test)
target-user += $(O)/user/kvm-linux-test.stripped.elf
endif
