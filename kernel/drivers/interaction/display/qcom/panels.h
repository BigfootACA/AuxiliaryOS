/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Panel configurations the graphics device hands out through _ROM and ROM2. */

#ifndef QCOM_ACPI_PANELS_H
#define QCOM_ACPI_PANELS_H

#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>

typedef struct acpi_panel_config{
	const char*compatible;
	const uint8_t*config;
	size_t length;
}acpi_panel_config;

extern const acpi_panel_config acpi_panels[];
extern const size_t acpi_panel_count;

struct acpi_namespace;

typedef struct acpi_panel_reset{
	const char*path;
	char name[24];
	uint16_t pin;
}acpi_panel_reset;

typedef enum acpi_panel_display{
	ACPI_PANEL_PRIMARY,
	ACPI_PANEL_SECONDARY,
	ACPI_PANEL_DISPLAYS,
}acpi_panel_display;

extern char*acpi_panel_rom(const void*fdt,acpi_panel_display index,size_t*length,const struct acpi_namespace*ns,acpi_panel_reset*line);
extern char*acpi_panel_xml(const void*fdt,size_t*length);

#endif
