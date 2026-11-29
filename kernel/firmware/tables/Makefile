target-kernel-firmware-tables += $(O)/kernel/firmware/tables/registry.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/fdt-object.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios-generate.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios-dt.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios-source.c.o
target-flags-kernel-firmware-tables += -DOUTDIR=$(O)

target-kernel-firmware-tables += $(O)/kernel/firmware/tables/boot.c.o
$(O)/kernel/firmware/tables/builtin.a: $(target-kernel-firmware-tables)
target-kernel += $(O)/kernel/firmware/tables/builtin.a
