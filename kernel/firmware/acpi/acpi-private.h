/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/firmware/acpi.h>

#define ACPI_ROOT_LIMIT 64U
#define ACPI_NODE_LIMIT (ACPI_ROOT_LIMIT+8U)
#define ACPI_SOURCE_LIMIT (1024U*1024U)
#define ACPI_NODE_ABSENT UINT16_MAX

typedef enum acpi_node_kind{
	ACPI_NODE_RSDP,
	ACPI_NODE_TABLE,
	ACPI_NODE_FACS,
	ACPI_NODE_BUFFER,
}acpi_node_kind;

/* The pointer-bearing FADT prefix ends with X_DSDT at byte 148. */
typedef struct __attribute__((packed)) acpi_fadt_links{
	acpi_header header;
	uint32_t firmware_ctrl;
	uint32_t dsdt;
	uint8_t fixed_fields[88];
	uint64_t x_firmware_ctrl;
	uint64_t x_dsdt;
}acpi_fadt_links;

typedef struct __attribute__((packed)) acpi_bgrt{
	acpi_header header;
	uint16_t version;
	uint8_t status;
	uint8_t image_type;
	uint64_t image;
	uint32_t x;
	uint32_t y;
}acpi_bgrt;

typedef struct acpi_node{
	uint64_t source;
	uint32_t length;
	uint32_t offset;
	uint16_t dsdt;
	uint16_t facs;
	uint16_t asset;
	acpi_node_kind kind;
	acpi_region_kind region;
	char signature[4];
}acpi_node;

typedef struct acpi_graph{
	acpi_node nodes[ACPI_NODE_LIMIT];
	uint16_t roots[ACPI_ROOT_LIMIT];
	unsigned count;
	unsigned root_count;
	uint16_t root_table;
	bool root64;
	size_t sizes[ACPI_REGION_COUNT];
}acpi_graph;

struct acpi_snapshot{
	unsigned refs;
	acpi_table_provenance provenance;
	acpi_graph graph;
	uint8_t bytes[];
};

typedef void(*acpi_snapshot_observer)(void*context);

extern uint8_t acpi_checksum(const void*buffer,size_t size);
extern int acpi_graph_discover(acpi_graph*graph,uint64_t root,acpi_source_read read,void*context);
extern const void*acpi_node_bytes(const acpi_snapshot*snapshot,const acpi_node*node);
extern void acpi_snapshot_set_observer(acpi_snapshot_observer observer,void*context);

#endif
