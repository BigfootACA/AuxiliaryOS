EDK2_DIR ?= /home/bigfoot/code/edk2
efi-basetools := $(O)/host/edk2-basetools/$(shell uname -m)
efi-basetools-stamp := $(efi-basetools)/stamp

.PHONY: efi-basetools-force
$(efi-basetools-stamp): efi-basetools-force
	@HOSTCC="$(HOSTCC)" HOSTCXX="$(HOSTCXX)" bash $(TOPDIR)/utils/build-edk2-basetools.sh \
		"$(O)" "$(EDK2_DIR)" >/dev/null

$(O)/utils/efi-fixtures/network-packet-host-test: $(TOPDIR)/utils/efi-fixtures/network-packet-host-test.c \
	$(TOPDIR)/kernel/uefi/providers/network/packet.c $(TOPDIR)/kernel/uefi/providers/network/packet.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-omit-frame-pointer $(filter %.c,$^) -o $@

.PHONY: efi-network-packet-host-test
efi-network-packet-host-test: $(O)/utils/efi-fixtures/network-packet-host-test
	$<
EFI_GENFW ?= $(EDK2_DIR)/BaseTools/Source/C/bin/GenFw
efi-fixture-flags = -std=gnu23 -ffreestanding -fshort-wchar -nostdinc $(lto-compile-flags) -O2 -fno-pic -fno-pie -fno-stack-protector \
	-fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -ffixed-x18 \
	-I$(TOPDIR)/include -I$(TOPDIR)/include/stdc -I$(TOPDIR)/include/arch/arm64 -DPAGE_SIZE_BITS=12 \
	-Wall -Wextra -Werror $(native-c-warnflags) -MMD -MP

$(O)/utils/efi-fixtures/vm-exit.c.o: $(TOPDIR)/utils/efi-fixtures/vm-exit.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/vm-media.c.o: $(TOPDIR)/utils/efi-fixtures/vm-media.c \
	$(TOPDIR)/include/efi/protocols/block_io.h $(TOPDIR)/include/efi/protocols/loaded_image.h \
	$(TOPDIR)/include/efi/protocols/simple_filesystem.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/vm-spin.c.o: $(TOPDIR)/utils/efi-fixtures/vm-exit.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_VM_SPIN=1 -c $< -o $@

$(O)/utils/efi-fixtures/vm-foreign.c.o: $(TOPDIR)/utils/efi-fixtures/vm-exit.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_VM_FOREIGN=1 -c $< -o $@

$(O)/utils/efi-fixtures/vm-attributes.c.o: $(TOPDIR)/utils/efi-fixtures/vm-exit.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_VM_ATTRIBUTES=1 -c $< -o $@

$(O)/utils/efi-fixtures/vm-provider-exit.c.o: $(TOPDIR)/utils/efi-fixtures/vm-exit.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_VM_PROVIDER_EXIT=1 -DEFI_VM_PROVIDER_CALLS=1 -c $< -o $@

$(O)/utils/efi-fixtures/vm-provider-flood.c.o: $(TOPDIR)/utils/efi-fixtures/vm-exit.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_VM_PROVIDER_EXIT=1 -DEFI_VM_PROVIDER_FLOOD=1 -DEFI_VM_PROVIDER_CALLS=16 -c $< -o $@

$(O)/utils/efi-fixtures/vm-provider-bad.c.o: $(TOPDIR)/utils/efi-fixtures/vm-exit.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_VM_PROVIDER_EXIT=1 -DEFI_VM_PROVIDER_BAD_CONTRACT=1 -c $< -o $@

$(O)/utils/efi-fixtures/device-path-probe.c.o: $(TOPDIR)/utils/efi-fixtures/device-path-probe.c \
	$(TOPDIR)/include/efi/protocols/device_path_utils.h $(TOPDIR)/include/efi/protocols/device_path_to_text.h \
	$(TOPDIR)/include/efi/protocols/device_path_from_text.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

include $(TOPDIR)/utils/efi-fixtures/dxe/Makefile
include $(TOPDIR)/utils/efi-fixtures/te/Makefile
include $(TOPDIR)/utils/efi-fixtures/timer/Makefile

$(O)/utils/efi-fixtures/net-probe.c.o: $(TOPDIR)/utils/efi-fixtures/net-probe.c $(TOPDIR)/include/efi/protocols/simple_network.h \
	$(TOPDIR)/include/efi/protocols/ip6_config.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/metronome-probe.c.o: $(TOPDIR)/utils/efi-fixtures/metronome-probe.c $(TOPDIR)/utils/efi-fixtures/metronome-contract.h $(TOPDIR)/include/efi/protocols/timestamp.h $(TOPDIR)/include/efi/protocols/reset_notification.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/metronome-hold.c.o: $(TOPDIR)/utils/efi-fixtures/metronome-probe.c $(TOPDIR)/utils/efi-fixtures/metronome-contract.h $(TOPDIR)/include/efi/protocols/timestamp.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_METRONOME_HOLD -c $< -o $@

$(O)/utils/efi-fixtures/reset-action.c.o: $(TOPDIR)/utils/efi-fixtures/reset-action.c $(TOPDIR)/include/efi/protocols/reset_notification.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/cold.c.o: $(TOPDIR)/utils/efi-fixtures/reset.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_TEST_RESET_TYPE=RESET_COLD -c $< -o $@

$(O)/utils/efi-fixtures/mp-probe-1.c.o: $(TOPDIR)/utils/efi-fixtures/mp-probe.c $(TOPDIR)/include/efi/protocols/mp_services.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -mno-outline-atomics -DEFI_MP_EXPECTED_CPUS=1 -c $< -o $@

$(O)/utils/efi-fixtures/mp-probe-4.c.o: $(TOPDIR)/utils/efi-fixtures/mp-probe.c $(TOPDIR)/include/efi/protocols/mp_services.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -mno-outline-atomics -DEFI_MP_EXPECTED_CPUS=4 -c $< -o $@

$(O)/utils/efi-fixtures/mp-ready.c.o: $(TOPDIR)/utils/efi-fixtures/mp-probe.c $(TOPDIR)/include/efi/protocols/mp_services.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -mno-outline-atomics -DEFI_MP_EXPECTED_CPUS=1 -DEFI_MP_READY_ONLY -c $< -o $@

$(O)/utils/efi-fixtures/nv-fault.c.o: $(TOPDIR)/utils/efi-fixtures/nv-fault.c $(TOPDIR)/utils/efi-fixtures/nv-fault.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/nv-spin.c.o: $(TOPDIR)/utils/efi-fixtures/nv-fault.c $(TOPDIR)/utils/efi-fixtures/nv-fault.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_NV_FIXTURE_KIND=NV_FIXTURE_SPIN -c $< -o $@

$(O)/utils/efi-fixtures/nv-readonly.c.o: $(TOPDIR)/utils/efi-fixtures/nv-fault.c $(TOPDIR)/utils/efi-fixtures/nv-fault.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_NV_FIXTURE_KIND=NV_FIXTURE_READONLY -c $< -o $@

$(O)/utils/efi-fixtures/nv-vector.c.o: $(TOPDIR)/utils/efi-fixtures/nv-fault.c $(TOPDIR)/utils/efi-fixtures/nv-fault.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_NV_FIXTURE_KIND=NV_FIXTURE_VECTOR -c $< -o $@

$(O)/utils/efi-fixtures/nv-foreign.c.o: $(TOPDIR)/utils/efi-fixtures/nv-fault.c $(TOPDIR)/utils/efi-fixtures/nv-fault.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_NV_FIXTURE_KIND=NV_FIXTURE_FOREIGN -c $< -o $@

$(O)/utils/efi-fixtures/nv-fault.S.o: $(TOPDIR)/utils/efi-fixtures/nv-fault.S $(TOPDIR)/utils/efi-fixtures/nv-fault.h
	@mkdir -p $(@D)
	$(CC) -D_ASM_FILE -ffreestanding -nostdlib -fno-pic -fno-pie -c $< -o $@

efi-nv-fixture-names := nv-fault nv-spin nv-readonly nv-vector nv-foreign
$(addprefix $(O)/utils/efi-fixtures/,$(addsuffix .c.o,$(efi-nv-fixture-names))): $(TOPDIR)/utils/efi-fixtures/el1-contract.h
efi-nv-fixture-targets := $(addprefix $(O)/utils/efi-fixtures/,$(addsuffix .elf,$(efi-nv-fixture-names)))
$(efi-nv-fixture-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/nv-fault.S.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/el2-context.c.o: $(TOPDIR)/utils/efi-fixtures/el2-context.c $(TOPDIR)/utils/efi-fixtures/el2-context.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/el2-context.S.o: $(TOPDIR)/utils/efi-fixtures/el2-context.S $(TOPDIR)/utils/efi-fixtures/el2-context.h
	@mkdir -p $(@D)
	$(CC) -D_ASM_FILE -ffreestanding -nostdlib -fno-pic -fno-pie -c $< -o $@

$(O)/utils/efi-fixtures/el2-context.elf: $(O)/utils/efi-fixtures/el2-context.c.o \
	$(O)/utils/efi-fixtures/el2-context.S.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/el1-bridge.c.o: $(TOPDIR)/utils/efi-fixtures/el1-bridge.c $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/el1-spin.c.o: $(TOPDIR)/utils/efi-fixtures/el1-bridge.c $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EL1_BRIDGE_KIND=BRIDGE_SPIN -c $< -o $@

$(O)/utils/efi-fixtures/el1-readonly-fault.c.o: $(TOPDIR)/utils/efi-fixtures/el1-bridge.c $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EL1_BRIDGE_KIND=BRIDGE_READONLY_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/el1-foreign-fault.c.o: $(TOPDIR)/utils/efi-fixtures/el1-bridge.c $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EL1_BRIDGE_KIND=BRIDGE_FOREIGN_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/el1-vector-fault.c.o: $(TOPDIR)/utils/efi-fixtures/el1-bridge.c $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EL1_BRIDGE_KIND=BRIDGE_VECTOR_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/el1-large-memory.c.o: $(TOPDIR)/utils/efi-fixtures/el1-large-memory.c $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/map-walk-bench.c.o: $(TOPDIR)/utils/efi-fixtures/map-walk-bench.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/compare-bench.c.o: $(TOPDIR)/utils/efi-fixtures/compare-bench.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/compare-block.c.o: $(TOPDIR)/libc/memory/memcmp.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -D__memcmp_fallback=efi_compare_block -c $< -o $@

efi-compare-bench-objects := $(O)/utils/efi-fixtures/compare-bench.c.o $(O)/utils/efi-fixtures/compare-block.c.o

$(O)/utils/efi-fixtures/compare-bench.elf: $(efi-compare-bench-objects) $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/watchdog-probe.c.o: $(TOPDIR)/utils/efi-fixtures/watchdog-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/watchdog-cancel.c.o: $(TOPDIR)/utils/efi-fixtures/watchdog-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_WATCHDOG_PROBE_KIND=WATCHDOG_PROBE_CANCEL -c $< -o $@

$(O)/utils/efi-fixtures/watchdog-bad-data.c.o: $(TOPDIR)/utils/efi-fixtures/watchdog-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_WATCHDOG_PROBE_KIND=WATCHDOG_PROBE_BAD_DATA -c $< -o $@

$(O)/utils/efi-fixtures/fv-child.c.o: $(TOPDIR)/utils/efi-fixtures/fv-child.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/fv2-hook.c.o: $(TOPDIR)/utils/efi-fixtures/fv2-hook.c $(TOPDIR)/utils/efi-fixtures/fv2-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/fv2-probe.c.o: $(TOPDIR)/utils/efi-fixtures/fv2-probe.c $(TOPDIR)/utils/efi-fixtures/fv2-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/fv2-fault.c.o: $(TOPDIR)/utils/efi-fixtures/fv2-probe.c $(TOPDIR)/utils/efi-fixtures/fv2-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_FV2_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/fv2-hook.efi: $(O)/utils/efi-fixtures/fv2-hook.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/fv2-hook.bin.o: $(O)/utils/efi-fixtures/fv2-hook.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

efi-fv2-fixture-targets := $(O)/utils/efi-fixtures/fv2-probe.elf $(O)/utils/efi-fixtures/fv2-fault.elf
$(efi-fv2-fixture-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/fv2-hook.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/cache-probe.c.o: $(TOPDIR)/utils/efi-fixtures/cache-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/mmu-probe.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-probe.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/cached-register-probe.c.o: $(TOPDIR)/utils/efi-fixtures/cached-register-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/cached-register.S.o: $(TOPDIR)/utils/efi-fixtures/cached-register.S
	@mkdir -p $(@D)
	$(CC) -D_ASM_FILE -ffreestanding -nostdlib -fno-pic -fno-pie -c $< -o $@

$(O)/utils/efi-fixtures/cached-register-probe.elf: $(O)/utils/efi-fixtures/cached-register-probe.c.o \
	$(O)/utils/efi-fixtures/cached-register.S.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/upper-memory-bench.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_BENCHMARK -c $< -o $@

$(O)/utils/efi-fixtures/upper-tlbi-bench.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_TLBI_BENCHMARK -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-index-probe.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_INDEX_STRESS -c $< -o $@

$(O)/utils/efi-fixtures/lower-index-probe.c.o: $(TOPDIR)/utils/efi-fixtures/lower-index-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/upper-sparse-bench.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_SPARSE_INVALIDATION_BENCHMARK -c $< -o $@

$(O)/utils/efi-fixtures/firmware-walk-bench.c.o: $(TOPDIR)/utils/efi-fixtures/firmware-walk-bench.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-write-fault.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_WRITE_DENIED -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-foreign-fault.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_FOREIGN_BACKING -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-free.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_RELEASED_BACKING -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-upper-write-fault.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_UPPER_WRITE_DENIED -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-upper-foreign-fault.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_UPPER_FOREIGN_BACKING -c $< -o $@

$(O)/utils/efi-fixtures/native-alias-upper-free.c.o: $(TOPDIR)/utils/efi-fixtures/native-alias-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_ALIAS_PROBE_KIND=ALIAS_PROBE_UPPER_RELEASED_BACKING -c $< -o $@

efi-mmu-handoff-stems := mmu-handoff mmu-handoff-off mmu-hvc-handoff mmu-hvc-handoff-off \
	framebuffer-handoff framebuffer-handoff-off framebuffer-switch-handoff framebuffer-switch-handoff-off
efi-mmu-handoff-objects := $(addprefix $(O)/utils/efi-fixtures/,$(addsuffix .c.o,$(efi-mmu-handoff-stems)))
efi-mmu-handoff-images := $(addprefix $(O)/utils/efi-fixtures/,$(addsuffix .elf,$(efi-mmu-handoff-stems)))
$(efi-mmu-handoff-objects): $(TOPDIR)/utils/efi-fixtures/mmu-clock.h $(TOPDIR)/utils/efi-fixtures/mmu-p0.h
$(efi-mmu-handoff-images): $(O)/utils/efi-fixtures/mmu-clock.c.o

$(O)/utils/efi-fixtures/mmu-clock.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-clock.c $(TOPDIR)/utils/efi-fixtures/mmu-clock.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/mmu-handoff.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/mmu-handoff-off.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_MMU_OFF -c $< -o $@

$(O)/utils/efi-fixtures/runtime-fault-handoff.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_RUNTIME_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/runtime-fault-handoff.elf: $(O)/utils/efi-fixtures/runtime-fault-handoff.c.o \
	$(O)/utils/efi-fixtures/mmu-clock.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/runtime-fault-handoff.efi: $(O)/utils/efi-fixtures/runtime-fault-handoff.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_APPLICATION -o $@ $<

$(O)/utils/efi-fixtures/mmu-hvc-handoff.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c $(TOPDIR)/utils/efi-fixtures/mmu-hvc.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_HVC -c $< -o $@

$(O)/utils/efi-fixtures/mmu-hvc-handoff-off.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c $(TOPDIR)/utils/efi-fixtures/mmu-hvc.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_HVC -DEFI_HANDOFF_MMU_OFF -c $< -o $@

$(O)/utils/efi-fixtures/mmu-hvc.S.o: $(TOPDIR)/utils/efi-fixtures/mmu-hvc.S $(TOPDIR)/utils/efi-fixtures/mmu-hvc.h
	@mkdir -p $(@D)
	$(CC) -D_ASM_FILE -ffreestanding -nostdlib -fno-pic -fno-pie -c $< -o $@

efi-mmu-hvc-fixtures := $(O)/utils/efi-fixtures/mmu-hvc-handoff.elf $(O)/utils/efi-fixtures/mmu-hvc-handoff-off.elf
$(efi-mmu-hvc-fixtures): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/mmu-hvc.S.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/framebuffer-handoff.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_FRAMEBUFFER -c $< -o $@

$(O)/utils/efi-fixtures/framebuffer-handoff-off.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_FRAMEBUFFER -DEFI_HANDOFF_MMU_OFF -c $< -o $@

$(O)/utils/efi-fixtures/framebuffer-switch-handoff.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_FRAMEBUFFER -DEFI_HANDOFF_SWITCH_REGIMES -c $< -o $@

$(O)/utils/efi-fixtures/framebuffer-switch-handoff-off.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-handoff.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HANDOFF_FRAMEBUFFER -DEFI_HANDOFF_SWITCH_REGIMES -DEFI_HANDOFF_MMU_OFF -c $< -o $@

$(O)/utils/efi-fixtures/mmu-fault.c.o: $(TOPDIR)/utils/efi-fixtures/mmu-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MMU_UNSAFE_ROOT -c $< -o $@

$(O)/utils/efi-fixtures/exception-probe.c.o: $(TOPDIR)/utils/efi-fixtures/exception-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/pmu-probe.c.o: $(TOPDIR)/utils/efi-fixtures/pmu-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/memory-growth-probe.c.o: $(TOPDIR)/utils/efi-fixtures/memory-growth-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/pmu-fault.c.o: $(TOPDIR)/utils/efi-fixtures/pmu-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_PMU_IRQ_FAULT -Wno-unused-function -c $< -o $@

$(O)/utils/efi-fixtures/exception-vector-fault.c.o: $(TOPDIR)/utils/efi-fixtures/exception-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EXCEPTION_PROBE_KIND=EXCEPTION_PROBE_FOREIGN_VECTOR -c $< -o $@

$(O)/utils/efi-fixtures/exception-return-fault.c.o: $(TOPDIR)/utils/efi-fixtures/exception-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EXCEPTION_PROBE_KIND=EXCEPTION_PROBE_BAD_RETURN -c $< -o $@

$(O)/utils/efi-fixtures/exception-handler.S.o: $(TOPDIR)/utils/efi-fixtures/exception-handler.S
	@mkdir -p $(@D)
	$(CC) -D_ASM_FILE -ffreestanding -nostdlib -fno-pic -fno-pie -c $< -o $@

efi-exception-fixtures := $(O)/utils/efi-fixtures/exception-probe.elf $(O)/utils/efi-fixtures/exception-vector-fault.elf \
	$(O)/utils/efi-fixtures/exception-return-fault.elf
$(efi-exception-fixtures): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/exception-handler.S.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/boot-exit-probe.c.o: $(TOPDIR)/utils/efi-fixtures/boot-exit-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/cache-fault.c.o: $(TOPDIR)/utils/efi-fixtures/cache-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_CACHE_OPERAND_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/fv-child.pe32.sec: $(O)/utils/efi-fixtures/fv-child.efi $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_PE32 -o $@ $<

$(O)/utils/efi-fixtures/fv-child.compression.sec: $(O)/utils/efi-fixtures/fv-child.pe32.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_COMPRESSION -c PI_NONE -o $@ $<

$(O)/utils/efi-fixtures/fv-child.ui.sec: $(O)/utils/efi-fixtures/fv-child.efi $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_USER_INTERFACE -n 'Firmware volume fixture' -o $@

$(O)/utils/efi-fixtures/fv-child.ffs: $(O)/utils/efi-fixtures/fv-child.compression.sec $(O)/utils/efi-fixtures/fv-child.ui.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_APPLICATION -g 103c17ea-9e53-42be-aba7-f15384a6a739 -s \
		-i $(O)/utils/efi-fixtures/fv-child.compression.sec -i $(O)/utils/efi-fixtures/fv-child.ui.sec -o $@

$(O)/utils/efi-fixtures/fv-sample.fv: $(O)/utils/efi-fixtures/fv-child.ffs $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFv" -b 0x1000 -n 16 -g 8c8ce578-8a3d-4f1c-9935-896185c32dd3 \
		--FvNameGuid d29e730c-cf34-44fb-9c79-1090e6927576 -F FALSE -f $< -o $@

$(O)/utils/efi-fixtures/codec-reference.bin: $(O)/utils/efi-fixtures/fv-sample.fv
	cp $< $@

$(O)/utils/efi-fixtures/codec-uefi.bin: $(O)/utils/efi-fixtures/codec-reference.bin $(efi-basetools-stamp)
	"$(efi-basetools)/bin/TianoCompress" -e --uefi $< -o $@

$(O)/utils/efi-fixtures/codec-tiano.bin: $(O)/utils/efi-fixtures/codec-reference.bin $(efi-basetools-stamp)
	"$(efi-basetools)/bin/TianoCompress" -e $< -o $@

$(O)/utils/efi-fixtures/extract-standard.sec: $(O)/utils/efi-fixtures/fv-child.pe32.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_COMPRESSION -c PI_STD -o $@ $<

$(O)/utils/efi-fixtures/extract-crc.sec: $(O)/utils/efi-fixtures/extract-standard.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_GUID_DEFINED -o $@ $< $<

$(O)/utils/efi-fixtures/extract-tiano.bin: $(O)/utils/efi-fixtures/fv-child.pe32.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/TianoCompress" -e $< -o $@

$(O)/utils/efi-fixtures/extract-tiano.sec: $(O)/utils/efi-fixtures/extract-tiano.bin $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_GUID_DEFINED -g a31280ad-481e-41b6-95e8-127f4c984779 \
		-r PROCESSING_REQUIRED -o $@ $<

$(O)/utils/efi-fixtures/extract-custom.sec: $(O)/utils/efi-fixtures/fv-child.pe32.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenSec" -s EFI_SECTION_GUID_DEFINED -g 9396acbc-ef4f-40d4-a43a-d0c7a3ddb5e1 \
		-r PROCESSING_REQUIRED -r AUTH_STATUS_VALID -o $@ $<

$(O)/utils/efi-fixtures/extract-standard.ffs: $(O)/utils/efi-fixtures/extract-standard.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_APPLICATION -g 2b85345a-79bd-46b4-80ca-50404fd7ec11 -s -i $< -o $@

$(O)/utils/efi-fixtures/extract-crc.ffs: $(O)/utils/efi-fixtures/extract-crc.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_APPLICATION -g 2b85345a-79bd-46b4-80ca-50404fd7ec12 -s -i $< -o $@

$(O)/utils/efi-fixtures/extract-tiano.ffs: $(O)/utils/efi-fixtures/extract-tiano.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_APPLICATION -g 2b85345a-79bd-46b4-80ca-50404fd7ec13 -s -i $< -o $@

$(O)/utils/efi-fixtures/extract-custom.ffs: $(O)/utils/efi-fixtures/extract-custom.sec $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFfs" -t EFI_FV_FILETYPE_APPLICATION -g 2b85345a-79bd-46b4-80ca-50404fd7ec14 -s -i $< -o $@

efi-extract-ffs := $(addprefix $(O)/utils/efi-fixtures/extract-,$(addsuffix .ffs,standard crc tiano custom))
$(O)/utils/efi-fixtures/fv-extract.fv: $(efi-extract-ffs) $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFv" -b 0x1000 -n 16 -g 8c8ce578-8a3d-4f1c-9935-896185c32dd3 \
		--FvNameGuid 7eb5a8b2-4432-49b7-a283-9bbf9f4720be -F FALSE $(foreach f,$(filter %.ffs,$^),-f $(f)) -o $@

$(O)/utils/efi-fixtures/extraction-driver.c.o: $(TOPDIR)/utils/efi-fixtures/extraction-driver.c $(TOPDIR)/utils/efi-fixtures/extraction-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/extraction-probe.c.o: $(TOPDIR)/utils/efi-fixtures/extraction-probe.c $(TOPDIR)/utils/efi-fixtures/extraction-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/extraction-fault.c.o: $(TOPDIR)/utils/efi-fixtures/extraction-probe.c $(TOPDIR)/utils/efi-fixtures/extraction-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EXTRACTION_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/extraction-removed.c.o: $(TOPDIR)/utils/efi-fixtures/extraction-probe.c $(TOPDIR)/utils/efi-fixtures/extraction-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EXTRACTION_REMOVE -c $< -o $@

$(O)/utils/efi-fixtures/extraction-driver.efi: $(O)/utils/efi-fixtures/extraction-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/extraction-driver.bin.o: $(O)/utils/efi-fixtures/extraction-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

efi-extract-blob-names := codec-reference.bin codec-uefi.bin extract-crc.sec
efi-extract-blob-targets := $(addprefix $(O)/utils/efi-fixtures/,$(addsuffix .o,$(efi-extract-blob-names)))
$(efi-extract-blob-targets): $(O)/utils/efi-fixtures/%.o: $(O)/utils/efi-fixtures/%
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

efi-extract-native-targets := $(addprefix $(O)/utils/efi-fixtures/,$(addsuffix .elf,extraction-probe extraction-fault extraction-removed))
$(efi-extract-native-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/extraction-driver.bin.o $(efi-extract-blob-targets) $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

uefi-decompress-host-flags := -std=gnu23 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
uefi-decompress-host-objects := $(addprefix $(O)/utils/efi-fixtures/host-,$(addsuffix .c.o,bitstream huffman decode))
$(O)/utils/efi-fixtures/decompress-host-test.c.o: $(TOPDIR)/utils/efi-fixtures/decompress-host-test.c $(TOPDIR)/include/uefi-decompress.h
	@mkdir -p $(@D)
	$(HOSTCC) $(uefi-decompress-host-flags) -I$(TOPDIR)/include -c $< -o $@

$(uefi-decompress-host-objects): $(O)/utils/efi-fixtures/host-%.c.o: $(TOPDIR)/kernel/lib/uefi-decompress/%.c \
	$(TOPDIR)/kernel/lib/uefi-decompress/decompress-private.h $(TOPDIR)/include/uefi-decompress.h
	@mkdir -p $(@D)
	$(HOSTCC) $(uefi-decompress-host-flags) -I$(TOPDIR)/include -c $< -o $@

$(O)/utils/efi-fixtures/decompress-host-test: $(O)/utils/efi-fixtures/decompress-host-test.c.o $(uefi-decompress-host-objects)
	+$(HOSTCC) -fsanitize=address,undefined $^ -o $@

$(O)/utils/efi-fixtures/hii-database-probe.c.o: $(TOPDIR)/utils/efi-fixtures/hii-database-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/hii-string-probe.c.o: $(TOPDIR)/utils/efi-fixtures/hii-string-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/font-package-probe.c.o: $(TOPDIR)/utils/efi-fixtures/font-package-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/ifr-variable-probe.c.o: $(TOPDIR)/utils/efi-fixtures/ifr-variable-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/form-browser-probe.c.o: $(TOPDIR)/utils/efi-fixtures/form-browser-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/form-browser-callback-probe.c.o: $(TOPDIR)/utils/efi-fixtures/form-browser-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DFORM_BROWSER_CALLBACK_PROBE -c $< -o $@

$(O)/utils/efi-fixtures/font-render-probe.c.o: $(TOPDIR)/utils/efi-fixtures/font-render-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/font-render-fault.c.o: $(TOPDIR)/utils/efi-fixtures/font-render-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_FONT_GOP_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/font-generator-driver.c.o: $(TOPDIR)/utils/efi-fixtures/font-generator-driver.c \
	$(TOPDIR)/utils/efi-fixtures/font-generator-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/font-generator-driver.efi: $(O)/utils/efi-fixtures/font-generator-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/font-generator-driver.bin.o: $(O)/utils/efi-fixtures/font-generator-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 font-generator-driver.efi font-generator-driver.bin.o

$(O)/utils/efi-fixtures/font-ex-probe.c.o: $(TOPDIR)/utils/efi-fixtures/font-ex-probe.c $(TOPDIR)/utils/efi-fixtures/font-generator-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/font-ex-fault.c.o: $(TOPDIR)/utils/efi-fixtures/font-ex-probe.c $(TOPDIR)/utils/efi-fixtures/font-generator-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_FONT_EX_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/font-ex-image-fault.c.o: $(TOPDIR)/utils/efi-fixtures/font-ex-probe.c $(TOPDIR)/utils/efi-fixtures/font-generator-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_FONT_EX_IMAGE_FAULT -c $< -o $@

efi-font-ex-targets := $(O)/utils/efi-fixtures/font-ex-probe.elf $(O)/utils/efi-fixtures/font-ex-fault.elf $(O)/utils/efi-fixtures/font-ex-image-fault.elf
$(efi-font-ex-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/font-generator-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/config-access-driver.c.o: $(TOPDIR)/utils/efi-fixtures/config-access-driver.c \
	$(TOPDIR)/utils/efi-fixtures/config-access-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/config-access-driver.efi: $(O)/utils/efi-fixtures/config-access-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/config-access-driver.bin.o: $(O)/utils/efi-fixtures/config-access-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 config-access-driver.efi config-access-driver.bin.o

$(O)/utils/efi-fixtures/config-routing-probe.c.o: $(TOPDIR)/utils/efi-fixtures/config-routing-probe.c \
	$(TOPDIR)/utils/efi-fixtures/config-access-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/config-routing-fault.c.o: $(TOPDIR)/utils/efi-fixtures/config-routing-probe.c \
	$(TOPDIR)/utils/efi-fixtures/config-access-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_CONFIG_ACCESS_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/config-routing-route-fault.c.o: $(TOPDIR)/utils/efi-fixtures/config-routing-probe.c \
	$(TOPDIR)/utils/efi-fixtures/config-access-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_CONFIG_ROUTE_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/config-browser-probe.c.o: $(TOPDIR)/utils/efi-fixtures/config-browser-probe.c \
	$(TOPDIR)/utils/efi-fixtures/config-access-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

efi-config-routing-targets := $(O)/utils/efi-fixtures/config-routing-probe.elf $(O)/utils/efi-fixtures/config-routing-fault.elf \
	$(O)/utils/efi-fixtures/config-routing-route-fault.elf
$(efi-config-routing-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/config-access-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/config-browser-probe.elf: $(O)/utils/efi-fixtures/config-browser-probe.c.o \
	$(O)/utils/efi-fixtures/config-access-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) -flto=jobserver -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/config-browser-probe.efi: $(O)/utils/efi-fixtures/config-browser-probe.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e BS_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/hii-image-probe.c.o: $(TOPDIR)/utils/efi-fixtures/hii-image-probe.c \
	$(TOPDIR)/utils/efi-fixtures/image-codec-data.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/hii-image-fault.c.o: $(TOPDIR)/utils/efi-fixtures/hii-image-probe.c \
	$(TOPDIR)/utils/efi-fixtures/image-codec-data.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HII_IMAGE_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/hii-image-gop-fault.c.o: $(TOPDIR)/utils/efi-fixtures/hii-image-probe.c \
	$(TOPDIR)/utils/efi-fixtures/image-codec-data.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HII_GOP_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/image-codec-data.S.o: \
	$(TOPDIR)/utils/efi-fixtures/images/rgb.png \
	$(TOPDIR)/utils/efi-fixtures/images/baseline.jpg
$(O)/utils/efi-fixtures/image-ex-data.S.o: \
	$(TOPDIR)/utils/efi-fixtures/images/alpha.png \
	$(TOPDIR)/utils/efi-fixtures/images/progressive.jpg
$(O)/utils/efi-fixtures/hii-image-probe.elf $(O)/utils/efi-fixtures/hii-image-fault.elf \
$(O)/utils/efi-fixtures/hii-image-gop-fault.elf: $(O)/utils/efi-fixtures/image-codec-data.S.o

$(O)/utils/efi-fixtures/image-decoder-driver.c.o: $(TOPDIR)/utils/efi-fixtures/image-decoder-driver.c \
	$(TOPDIR)/utils/efi-fixtures/image-decoder-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/image-decoder-driver.efi: $(O)/utils/efi-fixtures/image-decoder-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/image-decoder-driver.bin.o: $(O)/utils/efi-fixtures/image-decoder-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 image-decoder-driver.efi image-decoder-driver.bin.o

$(O)/utils/efi-fixtures/image-ex-probe.c.o: $(TOPDIR)/utils/efi-fixtures/image-ex-probe.c \
	$(TOPDIR)/utils/efi-fixtures/image-decoder-contract.h $(TOPDIR)/utils/efi-fixtures/image-ex-data.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/image-ex-fault.c.o: $(TOPDIR)/utils/efi-fixtures/image-ex-probe.c \
	$(TOPDIR)/utils/efi-fixtures/image-decoder-contract.h $(TOPDIR)/utils/efi-fixtures/image-ex-data.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_IMAGE_EX_FAULT -c $< -o $@

efi-image-ex-targets := $(O)/utils/efi-fixtures/image-ex-probe.elf $(O)/utils/efi-fixtures/image-ex-fault.elf
$(efi-image-ex-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/image-decoder-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds \
	$(O)/utils/efi-fixtures/image-codec-data.S.o $(O)/utils/efi-fixtures/image-ex-data.S.o
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/hii-database-fault.c.o: $(TOPDIR)/utils/efi-fixtures/hii-database-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HII_DATABASE_FAULT -Wno-unused-function -Wno-unused-variable -c $< -o $@

$(O)/utils/efi-fixtures/hii-resource.S.o: $(TOPDIR)/utils/efi-fixtures/hii-resource.S $(TOPDIR)/utils/efi-fixtures/hii-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -D_ASM_FILE -c $< -o $@

$(O)/utils/efi-fixtures/hii-app.c.o: $(TOPDIR)/utils/efi-fixtures/hii-child.c $(TOPDIR)/utils/efi-fixtures/hii-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/hii-driver.c.o: $(TOPDIR)/utils/efi-fixtures/hii-child.c $(TOPDIR)/utils/efi-fixtures/hii-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_HII_FIXTURE_KIND=EFI_HII_FIXTURE_DRIVER -c $< -o $@

$(O)/utils/efi-fixtures/hii-probe.c.o: $(TOPDIR)/utils/efi-fixtures/hii-probe.c $(TOPDIR)/utils/efi-fixtures/hii-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

efi-hii-child-targets := $(O)/utils/efi-fixtures/hii-app.elf $(O)/utils/efi-fixtures/hii-driver.elf
$(efi-hii-child-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/hii-resource.S.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/hii-driver.efi: $(O)/utils/efi-fixtures/hii-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/hii-app.bin.o: $(O)/utils/efi-fixtures/hii-app.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 hii-app.efi hii-app.bin.o

$(O)/utils/efi-fixtures/hii-driver.bin.o: $(O)/utils/efi-fixtures/hii-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 hii-driver.efi hii-driver.bin.o

$(O)/utils/efi-fixtures/hii-probe.elf: $(O)/utils/efi-fixtures/hii-probe.c.o $(O)/utils/efi-fixtures/hii-app.bin.o \
	$(O)/utils/efi-fixtures/hii-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/load-source-child.c.o: $(TOPDIR)/utils/efi-fixtures/load-source-child.c \
	$(TOPDIR)/utils/efi-fixtures/load-source-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/load-source-probe.c.o: $(TOPDIR)/utils/efi-fixtures/load-source-probe.c \
	$(TOPDIR)/utils/efi-fixtures/load-source-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/load-source-fault.c.o: $(TOPDIR)/utils/efi-fixtures/load-source-probe.c \
	$(TOPDIR)/utils/efi-fixtures/load-source-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_SOURCE_PROBE_FAULT -Wno-unused-function -c $< -o $@

$(O)/utils/efi-fixtures/load-source-child.bin.o: $(O)/utils/efi-fixtures/load-source-child.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 load-source-child.efi load-source-child.bin.o

efi-load-source-targets := $(O)/utils/efi-fixtures/load-source-probe.elf $(O)/utils/efi-fixtures/load-source-fault.elf
$(efi-load-source-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/load-source-child.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/edid-driver.c.o: $(TOPDIR)/utils/efi-fixtures/edid-driver.c $(TOPDIR)/utils/efi-fixtures/edid-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -mno-outline-atomics -c $< -o $@

$(O)/utils/efi-fixtures/edid-probe.c.o: $(TOPDIR)/utils/efi-fixtures/edid-probe.c $(TOPDIR)/utils/efi-fixtures/edid-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/edid-unload.c.o: $(TOPDIR)/utils/efi-fixtures/edid-probe.c $(TOPDIR)/utils/efi-fixtures/edid-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_EDID_FIXTURE_UNLOAD -c $< -o $@

$(O)/utils/efi-fixtures/edid-driver.efi: $(O)/utils/efi-fixtures/edid-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/edid-driver.bin.o: $(O)/utils/efi-fixtures/edid-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

$(O)/utils/efi-fixtures/edid-probe.elf: $(O)/utils/efi-fixtures/edid-probe.c.o $(O)/utils/efi-fixtures/edid-driver.bin.o \
	$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/gop-probe.c.o: $(TOPDIR)/utils/efi-fixtures/gop-probe.c \
	$(TOPDIR)/include/efi/protocols/graphics_output.h $(TOPDIR)/include/efi/protocols/edid.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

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

$(O)/utils/efi-fixtures/image-parent.c.o: $(TOPDIR)/utils/efi-fixtures/image-parent.c $(TOPDIR)/utils/efi-fixtures/image-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/image-persist.c.o: $(TOPDIR)/utils/efi-fixtures/image-parent.c $(TOPDIR)/utils/efi-fixtures/image-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_IMAGE_PARENT_MODE=IMAGE_PARENT_PUBLISH -c $< -o $@

$(O)/utils/efi-fixtures/image-consume.c.o: $(TOPDIR)/utils/efi-fixtures/image-parent.c $(TOPDIR)/utils/efi-fixtures/image-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_IMAGE_PARENT_MODE=IMAGE_PARENT_CONSUME -c $< -o $@

$(O)/utils/efi-fixtures/image-child.c.o: $(TOPDIR)/utils/efi-fixtures/image-child.c $(TOPDIR)/utils/efi-fixtures/image-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/image-bs-driver.c.o: $(TOPDIR)/utils/efi-fixtures/image-child.c $(TOPDIR)/utils/efi-fixtures/image-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_IMAGE_CHILD_KIND=IMAGE_FIXTURE_BOOT_DRIVER -c $< -o $@

$(O)/utils/efi-fixtures/image-rt-driver.c.o: $(TOPDIR)/utils/efi-fixtures/image-child.c $(TOPDIR)/utils/efi-fixtures/image-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_IMAGE_CHILD_KIND=IMAGE_FIXTURE_RUNTIME_DRIVER -c $< -o $@

$(O)/utils/efi-fixtures/image-bs-driver.efi: $(O)/utils/efi-fixtures/image-bs-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/image-rt-driver.efi: $(O)/utils/efi-fixtures/image-rt-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e DXE_RUNTIME_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/image-child.bin.o: $(O)/utils/efi-fixtures/image-child.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

$(O)/utils/efi-fixtures/image-bs-driver.bin.o: $(O)/utils/efi-fixtures/image-bs-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

$(O)/utils/efi-fixtures/image-rt-driver.bin.o: $(O)/utils/efi-fixtures/image-rt-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

efi-image-parent-blobs := $(O)/utils/efi-fixtures/image-child.bin.o $(O)/utils/efi-fixtures/image-bs-driver.bin.o \
	$(O)/utils/efi-fixtures/image-rt-driver.bin.o

efi-image-parent-targets := $(O)/utils/efi-fixtures/image-parent.elf $(O)/utils/efi-fixtures/image-persist.elf \
	$(O)/utils/efi-fixtures/image-consume.elf

$(efi-image-parent-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o $(efi-image-parent-blobs) \
	$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/binding-parent.c.o: $(TOPDIR)/utils/efi-fixtures/binding-parent.c $(TOPDIR)/utils/efi-fixtures/binding-parent.h \
	$(TOPDIR)/utils/efi-fixtures/binding-contract.h $(TOPDIR)/include/efi/protocols/driver_supported_efi_version.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/binding-overrides.c.o: $(TOPDIR)/utils/efi-fixtures/binding-overrides.c $(TOPDIR)/utils/efi-fixtures/binding-parent.h \
	$(TOPDIR)/utils/efi-fixtures/binding-contract.h $(TOPDIR)/include/efi/protocols/driver_override.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/binding-mutations.c.o: $(TOPDIR)/utils/efi-fixtures/binding-mutations.c $(TOPDIR)/utils/efi-fixtures/binding-parent.h \
	$(TOPDIR)/utils/efi-fixtures/binding-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/binding-auto.c.o: $(TOPDIR)/utils/efi-fixtures/binding-auto.c $(TOPDIR)/utils/efi-fixtures/binding-parent.h \
	$(TOPDIR)/utils/efi-fixtures/binding-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/binding-driver.c.o: $(TOPDIR)/utils/efi-fixtures/binding-driver.c $(TOPDIR)/utils/efi-fixtures/binding-concurrent.h \
	$(TOPDIR)/utils/efi-fixtures/binding-contract.h $(TOPDIR)/include/efi/protocols/driver_supported_efi_version.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -mno-outline-atomics -c $< -o $@

$(O)/utils/efi-fixtures/binding-driver.efi: $(O)/utils/efi-fixtures/binding-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/binding-driver.bin.o: $(O)/utils/efi-fixtures/binding-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

efi-binding-parent-objects := $(O)/utils/efi-fixtures/binding-parent.c.o $(O)/utils/efi-fixtures/binding-overrides.c.o \
	$(O)/utils/efi-fixtures/binding-mutations.c.o $(O)/utils/efi-fixtures/binding-auto.c.o

$(O)/utils/efi-fixtures/binding-parent.elf: $(efi-binding-parent-objects) $(O)/utils/efi-fixtures/binding-driver.bin.o \
	$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/binding-holder.c.o: $(TOPDIR)/utils/efi-fixtures/binding-concurrent.c $(TOPDIR)/utils/efi-fixtures/binding-concurrent.h \
	$(TOPDIR)/utils/efi-fixtures/binding-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_BINDING_CONCURRENT_MODE=BINDING_CONCURRENT_HOLDER -c $< -o $@

$(O)/utils/efi-fixtures/binding-peer.c.o: $(TOPDIR)/utils/efi-fixtures/binding-concurrent.c $(TOPDIR)/utils/efi-fixtures/binding-concurrent.h \
	$(TOPDIR)/utils/efi-fixtures/binding-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_BINDING_CONCURRENT_MODE=BINDING_CONCURRENT_PEER -c $< -o $@

efi-binding-concurrent-targets := $(O)/utils/efi-fixtures/binding-holder.elf $(O)/utils/efi-fixtures/binding-peer.elf

$(efi-binding-concurrent-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/binding-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/dispatch-driver.c.o: $(TOPDIR)/utils/efi-fixtures/dispatch-driver.c $(TOPDIR)/utils/efi-fixtures/dispatch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/dispatch-producer.c.o: $(TOPDIR)/utils/efi-fixtures/dispatch-producer.c $(TOPDIR)/utils/efi-fixtures/dispatch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_DISPATCH_FIXTURE_MODE=DISPATCH_FIXTURE_PRODUCER -c $< -o $@

$(O)/utils/efi-fixtures/dispatch-consumer.c.o: $(TOPDIR)/utils/efi-fixtures/dispatch-producer.c $(TOPDIR)/utils/efi-fixtures/dispatch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_DISPATCH_FIXTURE_MODE=DISPATCH_FIXTURE_CONSUMER -c $< -o $@

$(O)/utils/efi-fixtures/dispatch-fault-producer.c.o: $(TOPDIR)/utils/efi-fixtures/dispatch-producer.c $(TOPDIR)/utils/efi-fixtures/dispatch-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_DISPATCH_FIXTURE_MODE=DISPATCH_FIXTURE_FAULT_PRODUCER -c $< -o $@

$(O)/utils/efi-fixtures/dispatch-driver.efi: $(O)/utils/efi-fixtures/dispatch-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/dispatch-driver.bin.o: $(O)/utils/efi-fixtures/dispatch-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

efi-dispatch-producer-targets := $(O)/utils/efi-fixtures/dispatch-producer.elf $(O)/utils/efi-fixtures/dispatch-consumer.elf \
	$(O)/utils/efi-fixtures/dispatch-fault-producer.elf

$(efi-dispatch-producer-targets): $(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o \
	$(O)/utils/efi-fixtures/dispatch-driver.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/file-probe.c.o: $(TOPDIR)/utils/efi-fixtures/file-probe.c $(TOPDIR)/utils/efi-fixtures/file-fixture.h \
	$(TOPDIR)/utils/efi-fixtures/file-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/file-operations.c.o: $(TOPDIR)/utils/efi-fixtures/file-operations.c $(TOPDIR)/utils/efi-fixtures/file-fixture.h \
	$(TOPDIR)/utils/efi-fixtures/file-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/file-async.c.o: $(TOPDIR)/utils/efi-fixtures/file-async.c $(TOPDIR)/utils/efi-fixtures/file-fixture.h \
	$(TOPDIR)/utils/efi-fixtures/file-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

efi-file-probe-objects := $(O)/utils/efi-fixtures/file-probe.c.o $(O)/utils/efi-fixtures/file-operations.c.o \
	$(O)/utils/efi-fixtures/file-async.c.o

$(O)/utils/efi-fixtures/file-probe.elf: $(efi-file-probe-objects) $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/block-probe.c.o: $(TOPDIR)/utils/efi-fixtures/block-probe.c $(TOPDIR)/utils/efi-fixtures/block-fixture.h \
	$(TOPDIR)/utils/efi-fixtures/block-contract.h $(TOPDIR)/include/efi/protocols/partition_info.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/block-transfers.c.o: $(TOPDIR)/utils/efi-fixtures/block-transfers.c $(TOPDIR)/utils/efi-fixtures/block-fixture.h \
	$(TOPDIR)/utils/efi-fixtures/block-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/block-tokens.c.o: $(TOPDIR)/utils/efi-fixtures/block-tokens.c $(TOPDIR)/utils/efi-fixtures/block-fixture.h \
	$(TOPDIR)/utils/efi-fixtures/block-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

efi-block-probe-objects := $(O)/utils/efi-fixtures/block-probe.c.o $(O)/utils/efi-fixtures/block-transfers.c.o \
	$(O)/utils/efi-fixtures/block-tokens.c.o

$(O)/utils/efi-fixtures/block-probe.elf: $(efi-block-probe-objects) $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/storage-passthru-probe.c.o: $(TOPDIR)/utils/efi-fixtures/storage-passthru-probe.c \
	$(TOPDIR)/include/efi/protocols/block_io.h \
	$(TOPDIR)/include/efi/protocols/ext_scsi_pass_thru.h $(TOPDIR)/include/efi/protocols/nvm_express_pass_thru.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/storage-passthru-probe.elf: $(O)/utils/efi-fixtures/storage-passthru-probe.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) -flto=jobserver -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 \
		-Wl,-z,common-page-size=4096 -Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/storage-passthru-probe.efi: $(O)/utils/efi-fixtures/storage-passthru-probe.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_APPLICATION -o $@ $<

$(O)/utils/efi-fixtures/discovery-driver.c.o: $(TOPDIR)/utils/efi-fixtures/discovery-driver.c $(TOPDIR)/utils/efi-fixtures/discovery-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/discovery-producer.c.o: $(TOPDIR)/utils/efi-fixtures/discovery-producer.c $(TOPDIR)/utils/efi-fixtures/discovery-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/discovery-consumer.c.o: $(TOPDIR)/utils/efi-fixtures/discovery-consumer.c $(TOPDIR)/utils/efi-fixtures/discovery-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/discovery-driver.efi: $(O)/utils/efi-fixtures/discovery-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/discovery-driver.bin.o: $(O)/utils/efi-fixtures/discovery-driver.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

$(O)/utils/efi-fixtures/discovery-producer.elf: $(O)/utils/efi-fixtures/discovery-producer.c.o $(O)/utils/efi-fixtures/discovery-driver.bin.o \
	$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/console-probe.c.o: $(TOPDIR)/utils/efi-fixtures/console-probe.c $(TOPDIR)/utils/efi-fixtures/console-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/console-output.c.o: $(TOPDIR)/utils/efi-fixtures/console-output.c $(TOPDIR)/utils/efi-fixtures/console-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/console-keynotify.c.o: $(TOPDIR)/utils/efi-fixtures/console-keynotify.c $(TOPDIR)/utils/efi-fixtures/console-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

efi-console-probe-objects := $(O)/utils/efi-fixtures/console-probe.c.o $(O)/utils/efi-fixtures/console-output.c.o \
	$(O)/utils/efi-fixtures/console-keynotify.c.o

$(O)/utils/efi-fixtures/console-probe.elf: $(efi-console-probe-objects) $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/console-redir-probe.c.o: $(TOPDIR)/utils/efi-fixtures/console-redir-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/console-redir-probe.elf: $(O)/utils/efi-fixtures/console-redir-probe.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) -flto=jobserver -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/rng-probe.c.o: $(TOPDIR)/utils/efi-fixtures/rng-probe.c $(TOPDIR)/include/efi/protocols/rng.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/loadfile2-initrd-probe.c.o: $(TOPDIR)/utils/efi-fixtures/loadfile2-initrd-probe.c $(TOPDIR)/include/efi/protocols/load_file.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/loadfile2-initrd-absent.c.o: $(TOPDIR)/utils/efi-fixtures/loadfile2-initrd-probe.c $(TOPDIR)/include/efi/protocols/load_file.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_INITRD_EXPECT_ABSENT -c $< -o $@

$(O)/utils/efi-fixtures/loadfile2-initrd-peer.c.o: $(TOPDIR)/utils/efi-fixtures/loadfile2-initrd-probe.c $(TOPDIR)/include/efi/protocols/load_file.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_INITRD_ALTERNATE -c $< -o $@

$(O)/utils/efi-fixtures/access-probe.c.o: $(TOPDIR)/utils/efi-fixtures/access-probe.c $(TOPDIR)/include/efi/protocols/block_io.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/loadfile2-denied-probe.c.o: $(TOPDIR)/utils/efi-fixtures/loadfile2-denied-probe.c $(TOPDIR)/include/efi/protocols/load_file.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/loadfile2-initrd-probe.elf: $(O)/utils/efi-fixtures/loadfile2-initrd-probe.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) -flto=jobserver -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/loadfile2-nested.c.o: $(TOPDIR)/utils/efi-fixtures/loadfile2-nested.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/loadfile2-initrd-probe.bin.o: $(O)/utils/efi-fixtures/loadfile2-initrd-probe.efi
	cd $(@D) && $(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $(notdir $<) $(notdir $@)

$(O)/utils/efi-fixtures/loadfile2-nested.elf: $(O)/utils/efi-fixtures/loadfile2-nested.c.o \
	$(O)/utils/efi-fixtures/loadfile2-initrd-probe.bin.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) -flto=jobserver -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/smbios-probe.c.o: $(TOPDIR)/utils/efi-fixtures/smbios-probe.c $(TOPDIR)/include/efi/protocols/smbios.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/hash2-probe.c.o: $(TOPDIR)/utils/efi-fixtures/hash2-probe.c $(TOPDIR)/include/efi/protocols/hash2.h \
	$(TOPDIR)/include/efi/protocols/service_binding.h $(TOPDIR)/kernel/tests/fixtures/hash-vectors.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/hash2-probe.elf: $(O)/utils/efi-fixtures/hash2-probe.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/memory-attribute-probe.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-probe.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/memory-attribute-ro-fault.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-probe.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MEMORY_PROBE_MODE=MEMORY_PROBE_RO_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/memory-attribute-nx-fault.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-probe.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MEMORY_PROBE_MODE=MEMORY_PROBE_NX_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/memory-attribute-rp-fault.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-probe.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MEMORY_PROBE_MODE=MEMORY_PROBE_RP_FAULT -c $< -o $@

efi-memory-attribute-fixtures := $(addprefix $(O)/utils/efi-fixtures/,memory-attribute-probe.elf \
	memory-attribute-ro-fault.elf memory-attribute-nx-fault.elf memory-attribute-rp-fault.elf)

$(efi-memory-attribute-fixtures): %.elf: %.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/memory-attribute-context.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-context.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/memory-attribute-context-ro-fault.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-context.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MEMORY_CONTEXT_MODE=MEMORY_CONTEXT_RESTORED_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/memory-attribute-context-fw-fault.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-context.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MEMORY_CONTEXT_MODE=MEMORY_CONTEXT_FIRMWARE_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/memory-attribute-context-foreign-fault.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-context.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MEMORY_CONTEXT_MODE=MEMORY_CONTEXT_FOREIGN_FAULT -c $< -o $@

$(O)/utils/efi-fixtures/memory-attribute-image-ro-fault.c.o: $(TOPDIR)/utils/efi-fixtures/memory-attribute-context.c \
	$(TOPDIR)/include/efi/protocols/memory_attribute.h $(TOPDIR)/utils/efi-fixtures/el1-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_MEMORY_CONTEXT_MODE=MEMORY_CONTEXT_IMAGE_FAULT -c $< -o $@

efi-memory-context-fixtures := $(addprefix $(O)/utils/efi-fixtures/,memory-attribute-context.elf \
	memory-attribute-context-ro-fault.elf memory-attribute-context-fw-fault.elf \
	memory-attribute-context-foreign-fault.elf memory-attribute-image-ro-fault.elf)

$(efi-memory-context-fixtures): %.elf: %.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/rng-absent.c.o: $(TOPDIR)/utils/efi-fixtures/rng-probe.c $(TOPDIR)/include/efi/protocols/rng.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -DEFI_RNG_EXPECT_ABSENT -c $< -o $@

$(O)/utils/efi-fixtures/rng-probe.elf: $(O)/utils/efi-fixtures/rng-probe.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/rng-absent.elf: $(O)/utils/efi-fixtures/rng-absent.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset -Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/serial-probe.c.o: $(TOPDIR)/utils/efi-fixtures/serial-probe.c $(TOPDIR)/utils/efi-fixtures/serial-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/serial-transfers.c.o: $(TOPDIR)/utils/efi-fixtures/serial-transfers.c $(TOPDIR)/utils/efi-fixtures/serial-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

efi-serial-probe-objects := $(O)/utils/efi-fixtures/serial-probe.c.o $(O)/utils/efi-fixtures/serial-transfers.c.o

$(O)/utils/efi-fixtures/serial-probe.elf: $(efi-serial-probe-objects) $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/input-probe.c.o: $(TOPDIR)/utils/efi-fixtures/input-probe.c $(TOPDIR)/utils/efi-fixtures/input-contract.h \
	$(TOPDIR)/include/efi/protocols/input_device_path.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/input-keyboard.c.o: $(TOPDIR)/utils/efi-fixtures/input-keyboard.c $(TOPDIR)/utils/efi-fixtures/input-contract.h \
	$(TOPDIR)/include/efi/protocols/hii_database.h $(TOPDIR)/include/efi/efi_hii.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/input-pointer.c.o: $(TOPDIR)/utils/efi-fixtures/input-pointer.c $(TOPDIR)/utils/efi-fixtures/input-contract.h
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

efi-input-probe-objects := $(O)/utils/efi-fixtures/input-probe.c.o $(O)/utils/efi-fixtures/input-keyboard.c.o \
	$(O)/utils/efi-fixtures/input-pointer.c.o

$(O)/utils/efi-fixtures/input-probe.elf: $(efi-input-probe-objects) $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/%.elf: $(O)/utils/efi-fixtures/%.c.o $(EDK2_DIR)/BaseTools/Scripts/GccBase.lds
	+$(CC) $(lto-link-flags) -ffixed-x18 -nostdlib -no-pie -Wl,-n,--gc-sections,--no-undefined,--entry=efi_entry,--emit-relocs \
		-Wl,-u,memcpy,-u,memset \
		-Wl,--build-id=none -Wl,--defsym=PECOFF_HEADER_SIZE=0x228 -Wl,-z,common-page-size=4096 \
		-Wl,-T,$(EDK2_DIR)/BaseTools/Scripts/GccBase.lds $(filter %.o,$^) -o $@

$(O)/utils/efi-fixtures/%.efi: $(O)/utils/efi-fixtures/%.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_APPLICATION -o $@ $<

$(O)/utils/efi-fixtures/shell-load-driver.c.o: $(TOPDIR)/utils/efi-fixtures/shell-load-driver.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/shell-load-driver.efi: $(O)/utils/efi-fixtures/shell-load-driver.elf $(efi-basetools-stamp)
	"$(efi-basetools)/bin/GenFw" -e UEFI_DRIVER -o $@ $<

$(O)/utils/efi-fixtures/uefi-app-result.c.o: $(TOPDIR)/utils/efi-fixtures/uefi-app-result.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -fno-stack-protector -c $< -o $@

$(O)/utils/efi-fixtures/globals.c.o: $(TOPDIR)/utils/efi-fixtures/globals.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -fno-stack-protector -c $< -o $@

$(O)/utils/efi-fixtures/conin-probe.c.o: $(TOPDIR)/utils/efi-fixtures/conin-probe.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -c $< -o $@

$(O)/utils/efi-fixtures/uefi-app-error.c.o: $(TOPDIR)/utils/efi-fixtures/uefi-app-error.c
	@mkdir -p $(@D)
	$(CC) $(efi-fixture-flags) -fno-stack-protector -c $< -o $@
