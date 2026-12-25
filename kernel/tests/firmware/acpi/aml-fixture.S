/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* aml-fixture.aml is aml-fixture.asl compiled: utils/regen-acpi-fixture.sh */

	.section .rodata.acpi_aml_fixture,"a",%progbits
	.balign 8
	.global acpi_aml_fixture
	.type acpi_aml_fixture,%object
acpi_aml_fixture:
	.incbin "kernel/tests/firmware/acpi/aml-fixture.aml"
	.global acpi_aml_fixture_end
acpi_aml_fixture_end:
	.size acpi_aml_fixture,acpi_aml_fixture_end-acpi_aml_fixture
	.section .note.GNU-stack,"",%progbits
