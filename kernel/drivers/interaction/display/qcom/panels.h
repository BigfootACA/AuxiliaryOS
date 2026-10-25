/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Panel configurations the graphics device hands out through _ROM. */

#ifndef QCOM_ACPI_PANELS_H
#define QCOM_ACPI_PANELS_H

#include<stdint.h>
#include<stddef.h>

typedef struct acpi_panel_config{
	const char*compatible;
	const uint8_t*config;
	size_t length;
}acpi_panel_config;

extern const acpi_panel_config acpi_panels[];
extern const size_t acpi_panel_count;
extern char*acpi_panel_xml(const void*fdt,size_t*length);

#endif
