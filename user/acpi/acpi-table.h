/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_ACPI_TABLE_H
#define AUXILIARYOS_USER_ACPI_TABLE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define ACPI_TABLE_DIR "/sys/firmware/acpi/tables"
/* A table the kernel generated: acpi-bus:SIGNATURE/INSTANCE. */
#define ACPI_TABLE_BUS_PREFIX "acpi-bus:"
#define ACPI_TABLE_PATH_MAX 512U
#define ACPI_TABLE_SIGNATURE_MAX 4U
#define ACPI_TABLE_OEM_ID_MAX 6U
#define ACPI_TABLE_OEM_TABLE_ID_MAX 8U
#define ACPI_TABLE_HEADER_SIZE 36U
#define ACPI_TABLE_FACS_SIZE 64U
#define ACPI_TABLE_FILE_MAX (64U*1024U*1024U)

typedef struct acpi_table_entry{
	char path[ACPI_TABLE_PATH_MAX];
	char signature[ACPI_TABLE_SIGNATURE_MAX+1U];
	char oem_id[ACPI_TABLE_OEM_ID_MAX+1U];
	char oem_table_id[ACPI_TABLE_OEM_TABLE_ID_MAX+1U];
	uint32_t length;
	uint8_t revision;
}acpi_table_entry;

/*
 * Reads every table below dir. FACS keeps its own header. Files that are
 * not readable tables are counted in rejected and skipped.
 */
extern int acpi_tables_scan(
	const char*dir,acpi_table_entry*entries,size_t capacity,size_t*count,
	size_t*rejected
);
/* Fills entry from one table's bytes; false when they are not a table. */
extern bool acpi_table_parse(
	const void*data,size_t size,const char*name,acpi_table_entry*entry
);
/* Reads one table file and appends it to entries, as a scan would. */
extern int acpi_table_append(
	const char*path,acpi_table_entry*entries,size_t capacity,size_t*count
);
/* Writes the table's bytes to destination; the table must read back fully. */
extern int acpi_table_save(
	const char*path,const char*destination,char*error,size_t length
);
/*
 * Replaces the contents of an open file, for callers with no name to rename to.
 * A failed write puts the old bytes back; a power cut can still leave a mix.
 */
extern int acpi_table_replace(int fd,const void*data,size_t size);
extern int acpi_table_read(
	const char*path,void**data,size_t*size,char*error,size_t length
);
/* bus.c: the kernel's generated tables, for a boot without firmware ACPI. */
extern bool acpi_bus_path(const char*path);
extern int acpi_bus_read(const char*path,void**data,size_t*size);
extern int acpi_bus_scan(
	acpi_table_entry*entries,size_t capacity,size_t*count,size_t*rejected
);

#endif
