/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Clock branches \_SB._INI ungates, per controller. */

#ifndef QCOM_GCC_ACPI_H
#define QCOM_GCC_ACPI_H

#include<stdint.h>
#include<stddef.h>

/*
 * ACPI cannot name a clock, so the OS cannot ask for one; what it can be
 * given is hardware already running. For every device published, the
 * branches its node names are ungated in \_SB._INI. A branch is one bit in
 * one register: this makes a gated block usable, it sets no rate and does
 * not bring a dark one up. The tree gives the binding's index; the register
 * belongs to the part, so the mapping is per-SoC data.
 */
typedef struct acpi_clock_branch{
	uint32_t index;
	uint32_t enable_offset;
	uint32_t enable_mask;
}acpi_clock_branch;

typedef struct acpi_clock_controller{
	const char*compatible;
	const acpi_clock_branch*branches;
	size_t count;
}acpi_clock_controller;

typedef struct acpi_clock_soc{
	const acpi_clock_controller*controllers;
	size_t count;
}acpi_clock_soc;

extern const acpi_clock_soc acpi_clock_sm8750;
extern const acpi_clock_soc acpi_clock_eliza;

#endif
