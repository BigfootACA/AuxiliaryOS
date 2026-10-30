/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_H
#define KERNEL_FIRMWARE_ACPI_H

#include<stdint.h>
#include<stddef.h>

/* ACPI 6.6 section 5.2; all addresses in published tables are physical. */
typedef struct __attribute__((packed)) acpi_header{
	char signature[4];
	uint32_t length;
	uint8_t revision;
	uint8_t checksum;
	char oem_id[6];
	char oem_table_id[8];
	uint32_t oem_revision;
	char creator_id[4];
	uint32_t creator_revision;
}acpi_header;

typedef struct __attribute__((packed)) acpi_rsdp{
	char signature[8];
	uint8_t checksum;
	char oem_id[6];
	uint8_t revision;
	uint32_t rsdt;
	uint32_t length;
	uint64_t xsdt;
	uint8_t extended_checksum;
	uint8_t reserved[3];
}acpi_rsdp;

typedef enum acpi_region_kind{
	ACPI_REGION_RECLAIM,
	ACPI_REGION_NVS,
	ACPI_REGION_COUNT,
}acpi_region_kind;

typedef enum acpi_table_provenance{
	ACPI_TABLE_INCOMING,
	ACPI_TABLE_GENERATED,
	ACPI_TABLE_PROVENANCE_MAX = UINT32_MAX,
}acpi_table_provenance;

typedef struct acpi_region{
	void*data;
	size_t size;
	uint64_t physical;
}acpi_region;

typedef struct acpi_snapshot acpi_snapshot;
typedef int(*acpi_source_read)(void*context,uint64_t address,void*buffer,size_t size);
typedef int(*acpi_source_visit)(void*context,acpi_region_kind kind,uint64_t address,size_t size);

/* Read callbacks must reject inaccessible/hole/MMIO ranges and return errno. */
extern int acpi_source_walk(uint64_t root,acpi_source_read read,acpi_source_visit visit,void*context);
extern acpi_snapshot*acpi_snapshot_capture(uint64_t root,acpi_source_read read,void*context);
extern acpi_snapshot*acpi_snapshot_ref(acpi_snapshot*snapshot);
extern void acpi_snapshot_unref(acpi_snapshot*snapshot);
extern size_t acpi_snapshot_size(const acpi_snapshot*snapshot,acpi_region_kind kind);
/* Validation precedes every write; output regions must be disjoint. RSDP is at reclaim offset zero. */
extern int acpi_snapshot_materialize(const acpi_snapshot*snapshot,const acpi_region regions[ACPI_REGION_COUNT]);
/* A referenced snapshot and its generation are read atomically; @generation may be NULL. */
extern acpi_snapshot*acpi_snapshot_get(uint64_t*generation);
/* Replaces the published set and advances its boot-local generation. */
extern int acpi_snapshot_publish(acpi_snapshot*snapshot);
extern acpi_table_provenance acpi_snapshot_provenance(const acpi_snapshot*snapshot);

#endif
