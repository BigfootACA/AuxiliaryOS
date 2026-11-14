/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_DESCRIPTION_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_DESCRIPTION_PRIVATE_H

#include<kernel/firmware/acpi-description.h>
#include<kernel/task/sync.h>
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define ACPI_OBJECT_LIMIT 4096U

typedef struct acpi_object_entry{
	acpi_object_description object;
	bool assigned;
}acpi_object_entry;

struct acpi_description_builder{
	mutex lock;
	acpi_description_context context;
	acpi_object_entry**entries;
	unsigned count;
	bool sealed;
};

extern int acpi_description_check_object(const acpi_description_builder*builder,acpi_object_token token,const acpi_object_description*object);
extern int acpi_description_check_links(const acpi_description_builder*builder);
/* Orders the platform providers by their declared order. */
extern void acpi_description_sort_providers(acpi_driver_description*providers,size_t count);
#endif
