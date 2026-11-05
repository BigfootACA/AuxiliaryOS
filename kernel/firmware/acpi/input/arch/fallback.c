// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <kernel/core/driver.h>
#include <kernel/firmware/acpi-input.h>

device *acpi_serial_device(void)
{
	return NULL;
}

int acpi_platform_create(void)
{
	return ENOTSUP;
}

int acpi_platform_probe_cpus(void)
{
	return ENOTSUP;
}
