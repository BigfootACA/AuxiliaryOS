/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Simulate the probe-capable bus owner, including its lack of ACPI ops. */
#include"acpi-dt.h"

static const of_match matches[]={
	{"simple-bus",NULL},
	{NULL,NULL},
};

static const acpi_dt_owner simple_bus
__attribute__((used,section("acpi_drivers"),aligned(sizeof(void*))))={matches,NULL,false};
