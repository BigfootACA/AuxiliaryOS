/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_SET_H
#define KERNEL_FIRMWARE_ACPI_SET_H

#include<stdint.h>
#include<stddef.h>
#include<kernel/firmware/acpi.h>

typedef struct acpi_set_builder acpi_set_builder;
typedef uint32_t acpi_table_token;
#define ACPI_TABLE_TOKEN_NONE ((acpi_table_token)0)

typedef struct acpi_table_identity{
	char oem_id[6];
	char oem_table_id[8];
	uint32_t oem_revision;
	char creator_id[4];
	uint32_t creator_revision;
}acpi_table_identity;

typedef enum acpi_table_link{
	ACPI_TABLE_LINK_DSDT,
	ACPI_TABLE_LINK_FACS,
	ACPI_TABLE_LINK_BGRT_IMAGE,
}acpi_table_link;

/* Builders own copies of all input bytes. Mutations/finish are serialized;
 * the caller must exclude destruction while another operation is running. */
extern acpi_set_builder*acpi_set_create(const acpi_table_identity*identity);
extern void acpi_set_default_identity(acpi_table_identity*identity);
extern void acpi_set_destroy(acpi_set_builder*builder);
/* Payload excludes the common description header; DSDT is a nested table. */
extern int acpi_set_add_table(
	acpi_set_builder*builder,const char signature[4],uint8_t revision,
	const void*payload,size_t size,acpi_table_token*token
);
/* FACS contains its own signature/length and has no description checksum. */
extern int acpi_set_add_facs(acpi_set_builder*builder,const void*data,size_t size,acpi_table_token*token);
extern int acpi_set_add_asset(acpi_set_builder*builder,const void*data,size_t size,acpi_table_token*token);
extern int acpi_set_link(acpi_set_builder*builder,acpi_table_token origin,acpi_table_link link,acpi_table_token target);
/* Returns a complete independently owned snapshot, without changing a registry. */
extern acpi_snapshot*acpi_set_finish(acpi_set_builder*builder);

#endif
