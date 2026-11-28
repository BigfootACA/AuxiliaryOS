efi-dxe-dir := $(O)/utils/efi-fixtures

$(efi-dxe-dir)/dxe-driver.c.o: $(TOPDIR)/utils/efi-fixtures/dxe-driver.c $(TOPDIR)/utils/efi-fixtures/dxe-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(efi-dxe-dir)/dxe-probe.c.o: $(TOPDIR)/utils/efi-fixtures/dxe-probe.c $(TOPDIR)/utils/efi-fixtures/dxe-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(efi-dxe-dir)/dxe-fault.c.o: $(TOPDIR)/utils/efi-fixtures/dxe-probe.c $(TOPDIR)/utils/efi-fixtures/dxe-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_DXE_FAULT -c $< -o $@

$(efi-dxe-dir)/dxe-driver.efi: $(efi-dxe-dir)/dxe-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(efi-dxe-dir)/dxe-driver.pe32.sec: $(efi-dxe-dir)/dxe-driver.efi $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_PE32 -o $@ $<

$(efi-dxe-dir)/dxe-driver.te: $(efi-dxe-dir)/dxe-driver.efi $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -t -o $@ $<

$(efi-dxe-dir)/dxe-driver.te.sec: $(efi-dxe-dir)/dxe-driver.te $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_TE -o $@ $<

$(efi-dxe-dir)/dxe-te.ffs: $(efi-dxe-dir)/dxe-driver.te.sec $(efi-dxe-dir)/dxe-te.depex.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_DRIVER -g 53a1de00-1111-2222-3344-55667788990c -s \
		-i $(word 1,$^) -i $(word 2,$^) -o $@

$(efi-dxe-dir)/dxe-%.depex.bin: dxe-depex = \006\010
$(efi-dxe-dir)/dxe-consumer.depex.bin: dxe-depex = \002\170\126\064\022\021\021\042\042\063\104\125\146\167\210\231\252\010
$(efi-dxe-dir)/dxe-before.depex.bin: dxe-depex = \000\000\336\241\123\021\021\042\042\063\104\125\146\167\210\231\003\010
$(efi-dxe-dir)/dxe-after.depex.bin: dxe-depex = \001\000\336\241\123\021\021\042\042\063\104\125\146\167\210\231\003\010
$(efi-dxe-dir)/dxe-sor.depex.bin: dxe-depex = \011\006\010
$(efi-dxe-dir)/dxe-apriori.depex.bin: dxe-depex = \007\010
$(efi-dxe-dir)/dxe-%.depex.bin:
	@mkdir -p $(@D)
	printf '%b' '$(dxe-depex)' > $@

$(efi-dxe-dir)/dxe-%.depex.sec: $(efi-dxe-dir)/dxe-%.depex.bin $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_DXE_DEPEX -o $@ $<

$(efi-dxe-dir)/dxe-consumer.ffs: dxe-id = 01
$(efi-dxe-dir)/dxe-before.ffs: dxe-id = 02
$(efi-dxe-dir)/dxe-provider.ffs: dxe-id = 03
$(efi-dxe-dir)/dxe-after.ffs: dxe-id = 04
$(efi-dxe-dir)/dxe-sor.ffs: dxe-id = 05
$(efi-dxe-dir)/dxe-barrier.ffs: dxe-id = 06
$(efi-dxe-dir)/dxe-denied.ffs: dxe-id = 07
$(efi-dxe-dir)/dxe-failure.ffs: dxe-id = 08
$(efi-dxe-dir)/dxe-child.ffs: dxe-id = 09
$(efi-dxe-dir)/dxe-apriori.ffs: dxe-id = 0a
$(efi-dxe-dir)/dxe-%.ffs: $(efi-dxe-dir)/dxe-driver.pe32.sec $(efi-dxe-dir)/dxe-%.depex.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_DRIVER -g 53a1de00-1111-2222-3344-5566778899$(dxe-id) -s \
		-i $(word 1,$^) -i $(word 2,$^) -o $@

$(efi-dxe-dir)/dxe-barrier.ffs: $(efi-dxe-dir)/dxe-driver.pe32.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_DRIVER -g 53a1de00-1111-2222-3344-556677889906 -s -i $< -o $@

$(efi-dxe-dir)/dxe-child.fv: $(efi-dxe-dir)/dxe-child.ffs $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFv" -b 0x1000 -n 16 -g 8c8ce578-8a3d-4f1c-9935-896185c32dd3 \
		--FvNameGuid 8b464d82-a8de-4c52-88da-a20c6a2c3fef -F FALSE -f $< -o $@

$(efi-dxe-dir)/dxe-nested.sec: $(efi-dxe-dir)/dxe-child.fv $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_FIRMWARE_VOLUME_IMAGE -o $@ $<

$(efi-dxe-dir)/dxe-nested.ffs: $(efi-dxe-dir)/dxe-nested.sec $(efi-dxe-dir)/dxe-nested.depex.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_FIRMWARE_VOLUME_IMAGE -g 53a1de00-1111-2222-3344-55667788990b -s \
		-i $(word 1,$^) -i $(word 2,$^) -o $@

$(efi-dxe-dir)/dxe-apriori-list.bin:
	@mkdir -p $(@D)
	printf '%b' '\000\336\241\123\021\021\042\042\063\104\125\146\167\210\231\012' > $@

$(efi-dxe-dir)/dxe-apriori-list.sec: $(efi-dxe-dir)/dxe-apriori-list.bin $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_RAW -o $@ $<

$(efi-dxe-dir)/dxe-apriori-list.ffs: $(efi-dxe-dir)/dxe-apriori-list.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_FREEFORM -g fc510ee7-ffdc-11d4-bd41-0080c73c8881 -s -i $< -o $@

efi-dxe-files := consumer before provider after sor barrier denied failure apriori nested apriori-list te
$(efi-dxe-dir)/dxe-root.fv: $(addprefix $(efi-dxe-dir)/dxe-,$(addsuffix .ffs,$(efi-dxe-files))) $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFv" -b 0x1000 -n 64 -g 8c8ce578-8a3d-4f1c-9935-896185c32dd3 \
		--FvNameGuid e27de531-5ab3-483d-8ba0-c28984734877 -F FALSE $(foreach f,$(filter %.ffs,$^),-f $(f)) -o $@

$(efi-dxe-dir)/dxe-root.bin.o: $(efi-dxe-dir)/dxe-root.fv
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

efi-dxe-probes := $(efi-dxe-dir)/dxe-probe.elf $(efi-dxe-dir)/dxe-fault.elf
$(efi-dxe-probes): $(efi-dxe-dir)/%.elf: $(efi-dxe-dir)/%.c.o $(efi-dxe-dir)/dxe-root.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@
