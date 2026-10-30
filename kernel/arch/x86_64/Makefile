# SPDX-License-Identifier: LGPL-3.0-or-later
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/task.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/switch.S.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/mmu.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/tlb.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/tlb-selftest.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/tlb-probe.S.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/smp.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/smp.S.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/header.S.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/start.S.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/cpu.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/traps.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/entry.S.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/platform.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/acpi.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/power.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/pci.c.o
target-kernel-arch-x86_64 += $(O)/kernel/arch/x86_64/rtc.c.o
required-symbols += x86_efi_head
target-flags-kernel += -fPIE
target-flags-kernel += -fno-omit-frame-pointer
target-flags-libc += -fPIE
default-libs += $(shell $(CC) --rtlib=compiler-rt --print-libgcc-file-name)
$(O)/kernel/arch/x86_64/builtin.a: $(target-kernel-arch-x86_64)
target-kernel-arch += $(O)/kernel/arch/x86_64/builtin.a
default-ccflags += -m64 -mno-red-zone -mstack-protector-guard=global
default-ccflags += -DPAGE_SIZE_BITS=12 -DPHY_ADDR_BITS=48
QEMU_MACHINE ?= q35
QEMU_ACCEL ?= kvm
QEMU_CPU ?= host
QEMU_SMP ?= 1
QEMU_MEMORY ?= 512M
default-qemu-flags += -machine $(QEMU_MACHINE) -accel $(QEMU_ACCEL)
default-qemu-flags += -cpu $(QEMU_CPU) -smp $(QEMU_SMP) -m $(QEMU_MEMORY)

target-flags-utils-x86_64 += -fno-stack-protector -fno-lto -fno-builtin
x86-abi-objects := $(O)/utils/x86_64/abi.c.o $(O)/utils/x86_64/start.S.o \
	$(O)/kernel/arch/x86_64/switch.S.o $(O)/user/libc/x86_64.S.o
$(O)/utils/x86_64/abi.elf: $(x86-abi-objects)
	@echo "  CCLD    utils/x86_64/abi.elf"
	@$(CCLD) $(default-ccflags) -static -no-pie -Wl,-e,_start $^ -o $@

.PHONY: x86_64-abi-selftest
x86_64-abi-selftest: $(O)/utils/x86_64/abi.elf
	qemu-x86_64-static $<
