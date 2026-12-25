/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Panel configurations for the display driver's _ROM, keyed on the panel compatible. */

#include"panels.h"

/* The files of panels/, included by panels.S, which checks these sizes. */
extern const uint8_t acpi_panel_xiaomi_p81_boe[6933];

const acpi_panel_config acpi_panels[]={
	{"xiaomi,p81-boe",acpi_panel_xiaomi_p81_boe,sizeof(acpi_panel_xiaomi_p81_boe)},
};

const size_t acpi_panel_count=1;
