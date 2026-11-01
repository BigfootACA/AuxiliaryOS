acpi-test-dir := $(O)/kernel/tests/task/acpi-instance
acpi-test-input := interpreter region namespace
acpi-test-objects := $(addprefix $(acpi-test-dir)/,$(addsuffix .c.o,$(acpi-test-input)))
acpi-test-objects += $(acpi-test-dir)/fwnode.c.o
acpi-test-objects += $(patsubst $(O)/libs/acpica/%,$(acpi-test-dir)/%,\
	$(filter $(O)/libs/acpica/osl-%.c.o,$(target-libs-acpica)))
acpi-test-upstream := $(filter-out $(O)/libs/acpica/osl-%.c.o,$(target-libs-acpica))

$(acpi-test-dir)/osl-%.c.o: libs/acpica/osl-%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) \
		$(acpica-common-flags) -fno-lto -Wno-unused-function \
		-Wno-unused-parameter -Wno-unused-but-set-variable -MMD -c $< -o $@

$(acpi-test-dir)/fwnode.c.o: kernel/drivers/base/fwnode/acpi.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) \
		$(acpica-common-flags) -fno-lto -Wno-unused-function \
		-Wno-unused-parameter -Wno-unused-but-set-variable -MMD -c $< -o $@

$(acpi-test-dir)/%.c.o: kernel/firmware/acpi/input/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) \
		$(acpica-common-flags) -fno-lto -DACPI_TEST_INSTANCE \
		-Wno-unused-parameter -Wno-unused-function -Wno-unused-but-set-variable \
		-MMD -c $< -o $@

$(acpi-test-dir)/instance.o: $(acpi-test-objects) $(acpi-test-upstream)
	$(LD) -r -o $@ $^

$(acpi-test-dir)/symbols: $(acpi-test-dir)/instance.o
	$(NM) -g --defined-only -j $< | LC_ALL=C sort -u | \
		awk '{print $$1,"selftest_"$$1}' >$@

$(acpi-test-dir)/rename.h: $(acpi-test-dir)/symbols
	awk '{print "#define",$$1,$$2}' $< >$@

$(acpi-test-dir)/isolated.o: $(acpi-test-dir)/instance.o $(acpi-test-dir)/symbols
	$(OBJCOPY) --redefine-syms=$(acpi-test-dir)/symbols $< $@

$(O)/kernel/tests/task/acpi-interpreter-selftest.c.o \
$(O)/kernel/tests/task/acpi-dt-roundtrip-selftest.c.o: $(acpi-test-dir)/rename.h
target-flags-kernel-tests-task-acpi-interpreter-selftest.c.o += \
	$(acpica-common-flags) -include $(acpi-test-dir)/rename.h \
	-Wno-unused-parameter -Wno-unused-function -Wno-unused-but-set-variable
target-flags-kernel-tests-task-acpi-dt-roundtrip-selftest.c.o += \
	-include $(acpi-test-dir)/rename.h
target-kernel-tests-task += $(acpi-test-dir)/isolated.o
