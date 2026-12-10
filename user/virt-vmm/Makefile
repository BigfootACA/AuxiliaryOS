ifeq ($(ARCH),arm64)
target-user-virt-vmm += $(O)/user/virt-vmm/main.c.o
target-user-virt-vmm += $(O)/user/virt-vmm/ipcbus.c.o
target-user-virt-vmm += $(O)/user/virt-vmm/guest.S.o
target-user-virt-vmm += $(O)/user/virt-vmm/tiny.S.o
$(O)/user/virt-vmm.elf: $(target-user-virt-vmm) $(O)/libs/libfdt/builtin.a
target-user += $(O)/user/virt-vmm.stripped.elf
endif
