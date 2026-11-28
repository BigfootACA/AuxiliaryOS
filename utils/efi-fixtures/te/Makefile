efi-te-dir := $(O)/utils/efi-fixtures

$(efi-te-dir)/te-native.c.o: $(TOPDIR)/utils/efi-fixtures/te-native.c $(TOPDIR)/include/te.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(efi-te-dir)/te-parent.c.o: $(TOPDIR)/utils/efi-fixtures/te-parent.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(efi-te-dir)/te-native.te: $(efi-te-dir)/te-native.efi $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -t -e UEFI_APPLICATION -o $@ $<

$(efi-te-dir)/te-native.bin.o: $(efi-te-dir)/te-native.te
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

$(efi-te-dir)/te-parent.elf: $(efi-te-dir)/te-parent.c.o $(efi-te-dir)/te-native.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@
