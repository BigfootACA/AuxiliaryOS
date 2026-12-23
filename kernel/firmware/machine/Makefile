target-kernel-firmware-machine += $(O)/kernel/firmware/machine/validate.c.o
target-kernel-firmware-machine += $(O)/kernel/firmware/machine/core.c.o
target-kernel-firmware-machine += $(O)/kernel/firmware/tables/machine.c.o
target-kernel-firmware-machine += $(O)/kernel/firmware/machine/embedded.S.o
target-flags-kernel-firmware-machine += -DOUTDIR=$(O)

# Build-time checker: the kernel's own structural checks (section 5.1).
$(O)/utils/machine-validate: $(TOPDIR)/utils/machine-validate.c \
	$(TOPDIR)/utils/test-of-host.c $(TOPDIR)/utils/of-host.h \
	$(TOPDIR)/kernel/firmware/machine/validate.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-dt.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-generate.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-schema.h \
	$(TOPDIR)/include/kernel/firmware/machine-description.h
	@mkdir -p $(@D)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -fshort-wchar -ffunction-sections -fdata-sections -Wno-sign-compare -Wno-unused-variable \
		-DMACHINE_DESCRIPTION_HOST -DSMBIOS_HOST -include $(TOPDIR)/utils/of-host.h \
		-idirafter $(TOPDIR)/include -idirafter $(TOPDIR)/include/stdc \
		-idirafter $(TOPDIR)/libs/libfdt/upstream/libfdt \
		-Wall -Wextra -Werror $(filter %.c,$^) -Wl,--gc-sections -lfdt -o $@

machine-description-dtbs := $(patsubst $(TOPDIR)/%.dts,$(O)/%.dtb,$(sort $(wildcard $(TOPDIR)/data/machine/*.dts)))
$(machine-description-dtbs): $(wildcard $(TOPDIR)/data/machine/soc/*.dtsi) \
	$(TOPDIR)/include/dt-bindings/firmware/smbios.h $(O)/utils/machine-validate

$(O)/data/machine/embedded.bin: $(machine-description-dtbs) $(TOPDIR)/kernel/firmware/machine/Makefile
	@mkdir -p $(@D)
	@echo "  PACK    $$(realpath --relative-to=$(O) $@)"
	@set -e; : > $@.tmp; for dtb in $(machine-description-dtbs);do \
		cat $$dtb >> $@.tmp; n=$$(stat -c %s $$dtb); \
		dd if=/dev/zero bs=1 count=$$(((8-n%8)%8)) status=none >> $@.tmp; \
	done; mv $@.tmp $@

# An SMBIOS table unit address is an SMBIOS handle, not a bus register address.
$(O)/data/machine/%.dtb: data/machine/%.dts
	@mkdir -p $(@D)
	@echo "  DTC     $$(realpath --relative-to=$(O) $@)"
	@$(CPP) -x assembler-with-cpp -I$(TOPDIR)/include $< -o $@.tmp
	@dtc -Wno-unit_address_vs_reg -Wno-status_is_string -I dts -O dtb -o $@.dtb.tmp $@.tmp
	@$(O)/utils/machine-validate $@.dtb.tmp
	@mv $@.dtb.tmp $@

$(O)/kernel/firmware/machine/embedded.S.o: $(O)/data/machine/embedded.bin
$(O)/kernel/firmware/machine/builtin.a: $(target-kernel-firmware-machine)
target-kernel += $(O)/kernel/firmware/machine/builtin.a
