berkeley-softfloat-3-src := $(TOPDIR)/libs/berkeley-softfloat-3/upstream/source
berkeley-softfloat-3-obj := $(O)/libs/berkeley-softfloat-3/upstream/source

ifeq ($(ARCH),arm)
target-flags-libs-berkeley-softfloat-3 += -iquote$(TOPDIR)/libs/berkeley-softfloat-3
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ARM-VFPv2/s_f32UIToCommonNaN.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ARM-VFPv2/s_f64UIToCommonNaN.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ARM-VFPv2/s_commonNaNToF32UI.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ARM-VFPv2/s_commonNaNToF64UI.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ARM-VFPv2/s_propagateNaNF32UI.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ARM-VFPv2/s_propagateNaNF64UI.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ARM-VFPv2/softfloat_raiseFlags.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_add.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_div.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_eq.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_le.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_lt.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_mul.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_sub.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_to_f64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_to_i32_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_to_i64_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_to_ui32_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f32_to_ui64_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_add.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_div.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_eq.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_le.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_lt.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_mul.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_sub.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_to_f32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_to_i32_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_to_i64_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_to_ui32_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/f64_to_ui64_r_minMag.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/i32_to_f32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/i32_to_f64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/i64_to_f32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/i64_to_f64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_addMagsF32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_addMagsF64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_approxRecip32_1.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_approxRecip_1Ks.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_countLeadingZeros32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_countLeadingZeros64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_countLeadingZeros8.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_mul64To128.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_normRoundPackToF32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_normRoundPackToF64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_normSubnormalF32Sig.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_normSubnormalF64Sig.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_roundPackToF32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_roundPackToF64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_shiftRightJam32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_shiftRightJam64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_shortShiftRightJam64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_subMagsF32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/s_subMagsF64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/softfloat_state.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ui32_to_f32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ui32_to_f64.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ui64_to_f32.c.o
target-libs-berkeley-softfloat-3 += $(berkeley-softfloat-3-obj)/ui64_to_f64.c.o
target-libs-berkeley-softfloat-3 += $(O)/libs/berkeley-softfloat-3/arm_sfp.c.o
$(O)/libs/berkeley-softfloat-3/builtin.a: $(target-libs-berkeley-softfloat-3)

softfloat-test-dir := $(O)/libs/berkeley-softfloat-3/tests
softfloat-test-elf := $(softfloat-test-dir)/selftest.elf
softfloat-test-log := $(softfloat-test-dir)/selftest.log
$(softfloat-test-elf): $(TOPDIR)/libs/berkeley-softfloat-3/tests/start.S \
	$(TOPDIR)/libs/berkeley-softfloat-3/tests/selftest.c \
	$(TOPDIR)/libs/berkeley-softfloat-3/tests/aeabi.h \
	$(TOPDIR)/libs/berkeley-softfloat-3/tests/link.ld \
	$(O)/libs/berkeley-softfloat-3/builtin.a
	@mkdir -p $(@D)
	@echo "  LD      $$(realpath --relative-to=$(O) $@)"
	@$(CC) -O2 -std=gnu11 -ffreestanding -fno-builtin -fshort-wchar -marm \
		-mfloat-abi=soft -Wl,-e,_start -Wl,-T,$(TOPDIR)/libs/berkeley-softfloat-3/tests/link.ld \
		-nostdlib -nostartfiles $(TOPDIR)/libs/berkeley-softfloat-3/tests/start.S \
		$(TOPDIR)/libs/berkeley-softfloat-3/tests/selftest.c \
		$(O)/libs/berkeley-softfloat-3/builtin.a -Wl,--start-group -lgcc -Wl,--end-group -o $@
.PHONY: softfloat-selftest
softfloat-selftest: $(softfloat-test-elf)
	@while read -r sym;do \
		$(NM) $(nm-plugin-flags) -g --defined-only $(O)/libs/berkeley-softfloat-3/builtin.a | \
			grep -q " T $${sym}$$" || { echo "missing ABI symbol: $${sym}";exit 1;}; \
	done < $(TOPDIR)/libs/berkeley-softfloat-3/tests/abi-symbols.txt
	@timeout 30 $(QEMU) -M virt -cpu cortex-a15 -nographic -semihosting \
		-kernel $< >$(softfloat-test-log) 2>&1 || { cat $(softfloat-test-log);exit 1; }
	@grep -q '^PASS' $(softfloat-test-log) || { cat $(softfloat-test-log);exit 1; }
	@echo "softfloat selftest: PASS"
target-libs += $(O)/libs/berkeley-softfloat-3/builtin.a
default-incs += -I$(TOPDIR)/libs/berkeley-softfloat-3
default-incs += -I$(berkeley-softfloat-3-src)/include
default-incs += -I$(berkeley-softfloat-3-src)/ARM-VFPv2
endif
