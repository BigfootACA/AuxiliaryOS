EDK2_DIR ?= /home/bigfoot/code/edk2
EFI_GENFW ?= $(EDK2_DIR)/BaseTools/Source/C/bin/GenFw
efi-fixture-flags := -std=gnu23 -ffreestanding -fshort-wchar -nostdinc -flto -O2 -fno-pic -fno-pie -fno-stack-protector \
	-fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -ffixed-x18 \
	-I$(TOPDIR)/include -I$(TOPDIR)/include/stdc -Wall -Wextra -Werror

$(O)/utils/efi-fixtures/probe.c.o: $(TOPDIR)/utils/efi-fixtures/probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/fault.c.o: $(TOPDIR)/utils/efi-fixtures/probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_PROBE_FAULT -Wno-unused-function -Wno-unused-variable -c $< -o $@

$(O)/utils/efi-fixtures/error.c.o: $(TOPDIR)/utils/efi-fixtures/probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_PROBE_ERROR -Wno-unused-function -Wno-unused-variable -c $< -o $@

$(O)/utils/efi-fixtures/hold.c.o: $(TOPDIR)/utils/efi-fixtures/probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_PROBE_HOLD -Wno-unused-function -Wno-unused-variable -c $< -o $@

$(O)/utils/efi-fixtures/args.c.o: $(TOPDIR)/utils/efi-fixtures/probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_PROBE_ARGS -c $< -o $@

$(O)/utils/efi-fixtures/runtime.c.o: $(TOPDIR)/utils/efi-fixtures/runtime.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/rtc.c.o: $(TOPDIR)/utils/efi-fixtures/rtc.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/callback.c.o: $(TOPDIR)/utils/efi-fixtures/callback.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/callback-fault.c.o: $(TOPDIR)/utils/efi-fixtures/callback.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_CALLBACK_FAULT -Wno-unused-function -Wno-unused-variable -c $< -o $@

$(O)/utils/efi-fixtures/protocol.c.o: $(TOPDIR)/utils/efi-fixtures/protocol.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) -flto=jobserver -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $< -o $@

$(O)/utils/efi-fixtures/%.efi: $(O)/utils/efi-fixtures/%.elf
	$(EFI_GENFW) -e UEFI_APPLICATION -o $@ $<
