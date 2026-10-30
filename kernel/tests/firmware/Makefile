ACPI_FIXTURE_IASL := $(TOPDIR)/libs/acpica/upstream/generate/unix/bin/iasl
ACPI_FIXTURE_SOURCE := $(TOPDIR)/kernel/tests/firmware/acpi/aml-fixture.asl
ACPI_FIXTURE_GENERATED := $(O)/kernel/tests/firmware/acpi/aml-fixture.c

$(ACPI_FIXTURE_IASL):
	$(MAKE) -C $(TOPDIR)/libs/acpica/upstream iasl

$(ACPI_FIXTURE_GENERATED): $(ACPI_FIXTURE_SOURCE) utils/gen-acpi-fixture.py $(ACPI_FIXTURE_IASL)
	@mkdir -p $(@D)
	python3 $(TOPDIR)/utils/gen-acpi-fixture.py --iasl $(ACPI_FIXTURE_IASL) \
		--source $(ACPI_FIXTURE_SOURCE) --output $@ --symbol acpi_aml_fixture

target-kernel-tests-firmware += $(O)/kernel/tests/firmware/acpi/aml-fixture.c.o
$(O)/kernel/tests/firmware/acpi/aml-fixture.c.o: $(ACPI_FIXTURE_GENERATED) $(O)/include/config.h
	@mkdir -p $(@D)
	@echo "  CC      kernel/tests/firmware/acpi/aml-fixture.c"
	$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -c $< -o $@
	@echo "$<" "$@" "$(CC)" >> $(O)/commands.lst
