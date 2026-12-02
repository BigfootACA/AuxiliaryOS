target-kernel-firmware-tables += $(O)/kernel/firmware/tables/registry.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/fdt-object.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios-generate.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios-dt.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios-source.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/machine.c.o
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/smbios-embedded.S.o
target-flags-kernel-firmware-tables += -DOUTDIR=$(O)

smbios-description-dtbs := $(patsubst $(TOPDIR)/%.dts,$(O)/%.dtb,$(sort $(wildcard $(TOPDIR)/data/smbios/*.dts)))
$(smbios-description-dtbs): $(wildcard $(TOPDIR)/data/smbios/soc/*.dtsi) $(TOPDIR)/include/dt-bindings/firmware/smbios.h

$(O)/data/smbios/embedded.bin: $(smbios-description-dtbs) $(TOPDIR)/kernel/firmware/tables/Makefile
	@mkdir -p $(@D)
	@echo "  PACK    $$(realpath --relative-to=$(O) $@)"
	@set -e; : > $@.tmp; for dtb in $(smbios-description-dtbs);do \
		cat $$dtb >> $@.tmp; n=$$(stat -c %s $$dtb); \
		dd if=/dev/zero bs=1 count=$$(((8-n%8)%8)) status=none >> $@.tmp; \
	done; mv $@.tmp $@

# A table unit address is an SMBIOS handle, not a bus register address.
$(O)/data/smbios/%.dtb: data/smbios/%.dts
	@mkdir -p $(@D)
	@echo "  DTC     $$(realpath --relative-to=$(O) $@)"
	@$(CPP) -x assembler-with-cpp -I$(TOPDIR)/include $< -o $@.tmp
	@dtc -Wno-unit_address_vs_reg -Wno-status_is_string -I dts -O dtb -o $@ $@.tmp

$(O)/kernel/firmware/tables/smbios-embedded.S.o: $(O)/data/smbios/embedded.bin
target-kernel-firmware-tables += $(O)/kernel/firmware/tables/boot.c.o
$(O)/kernel/firmware/tables/builtin.a: $(target-kernel-firmware-tables)
target-kernel += $(O)/kernel/firmware/tables/builtin.a
