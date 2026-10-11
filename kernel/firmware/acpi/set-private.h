/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_SET_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_SET_PRIVATE_H

#include"acpi-private.h"
#include<kernel/firmware/acpi-set.h>
#include<kernel/task/sync.h>

typedef enum acpi_set_item_kind{
	ACPI_SET_DESCRIPTION,
	ACPI_SET_FACS,
	ACPI_SET_ASSET,
}acpi_set_item_kind;

typedef struct acpi_set_item{
	void*bytes;
	size_t size;
	acpi_set_item_kind kind;
	bool root;
	acpi_table_token dsdt;
	acpi_table_token facs;
	acpi_table_token asset;
}acpi_set_item;

struct acpi_set_builder{
	mutex lock;
	acpi_table_identity identity;
	acpi_set_item items[ACPI_NODE_LIMIT-2];
	unsigned count;
	size_t bytes;
};

extern void acpi_set_header(acpi_header*header,const acpi_table_identity*identity,const char signature[4],uint8_t revision,size_t size);
extern acpi_snapshot*acpi_set_assemble_locked(acpi_set_builder*builder);

#endif
