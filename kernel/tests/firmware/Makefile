target-kernel-tests-firmware += $(O)/kernel/tests/firmware/machine-description-selftest.c.o
target-kernel-tests-firmware += $(O)/kernel/tests/firmware/described-supply-selftest.c.o
target-kernel-tests-firmware += $(O)/kernel/tests/firmware/embedded-description-selftest.c.o
target-kernel-tests-firmware += $(O)/kernel/tests/firmware/acpi/aml-fixture.c.o
$(O)/kernel/tests/firmware/acpi/aml-fixture.c.o: \
		$(TOPDIR)/kernel/tests/firmware/acpi/aml-fixture.c $(O)/include/config.h
	@mkdir -p $(@D)
	@echo "  CC      kernel/tests/firmware/acpi/aml-fixture.c"
	$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -c $< -o $@
	@echo "$<" "$@" "$(CC)" >> $(O)/commands.lst
