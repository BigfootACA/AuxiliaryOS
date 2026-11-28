efi-timer-dir := $(O)/utils/efi-fixtures

$(efi-timer-dir)/timer-arch-peer.c.o: $(TOPDIR)/utils/efi-fixtures/timer-arch-peer.c $(TOPDIR)/utils/efi-fixtures/timer-arch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(efi-timer-dir)/timer-arch-driver.c.o: $(TOPDIR)/utils/efi-fixtures/timer-arch-driver.c $(TOPDIR)/utils/efi-fixtures/timer-arch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(efi-timer-dir)/timer-arch-driver.efi: $(efi-timer-dir)/timer-arch-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(efi-timer-dir)/timer-arch-driver.bin.o: $(efi-timer-dir)/timer-arch-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

$(efi-timer-dir)/timer-arch-probe.c.o: $(TOPDIR)/utils/efi-fixtures/timer-arch-probe.c $(TOPDIR)/utils/efi-fixtures/timer-arch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(efi-timer-dir)/timer-arch-fault.c.o: $(TOPDIR)/utils/efi-fixtures/timer-arch-probe.c $(TOPDIR)/utils/efi-fixtures/timer-arch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_TIMER_FAULT -c $< -o $@

efi-timer-probes := $(efi-timer-dir)/timer-arch-probe.elf $(efi-timer-dir)/timer-arch-fault.elf
$(efi-timer-probes): $(efi-timer-dir)/%.elf: $(efi-timer-dir)/%.c.o $(efi-timer-dir)/timer-arch-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@
