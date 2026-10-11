/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_RESOURCE_H
#define KERNEL_FIRMWARE_ACPI_RESOURCE_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct acpi_resources acpi_resources;

typedef enum acpi_resource_address_type{
	ACPI_RESOURCE_MEMORY,
	ACPI_RESOURCE_IO,
	ACPI_RESOURCE_BUS,
}acpi_resource_address_type;

typedef enum acpi_resource_interrupt_mode{
	ACPI_RESOURCE_IRQ_LEVEL,
	ACPI_RESOURCE_IRQ_EDGE,
}acpi_resource_interrupt_mode;

typedef enum acpi_resource_interrupt_polarity{
	ACPI_RESOURCE_IRQ_HIGH,
	ACPI_RESOURCE_IRQ_LOW,
}acpi_resource_interrupt_polarity;

/* Private construction buffer; the owner serializes operations/lifetime. */
extern acpi_resources*acpi_resources_create(size_t capacity);
extern void acpi_resources_destroy(acpi_resources*resources);
extern int acpi_resources_memory32(acpi_resources*resources,uint32_t base,uint32_t size,bool writable);
extern int acpi_resources_address(
	acpi_resources*resources,acpi_resource_address_type type,bool producer,
	uint64_t minimum,uint64_t maximum,uint64_t translation,uint64_t length,uint8_t type_flags
);
extern int acpi_resources_interrupt(
	acpi_resources*resources,uint32_t gsi,acpi_resource_interrupt_mode mode,
	acpi_resource_interrupt_polarity polarity,bool shared
);
/* EndTag seals the buffer. Failed operations preserve its bytes and length. */
extern int acpi_resources_finish(acpi_resources*resources);
extern const void*acpi_resources_data(const acpi_resources*resources,size_t*size);

#endif
