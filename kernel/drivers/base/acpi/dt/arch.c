/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Architected timer and PSCI: claimed so no broader match takes them. */

#include"acpi-dt.h"

static void timer_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	acpi_dt_timer*timer=&context->timer;
	if(timer->found)return;
	for(size_t which=0;which<ARRAY_SIZE(timer->gsi);which++)if(acpi_dt_get_interrupt(context->fdt,node,which,timer->gsi+which,timer->flags+which)){
		acpi_dt_error("the timer declares fewer than %zu interrupts",ARRAY_SIZE(timer->gsi));
		return;
	}
	timer->found=true;
}

static const char*const timer_compatible[]={"arm,armv8-timer",NULL};

const acpi_dt_driver acpi_dt_driver_timer={
	.name="timer",
	.compatible=timer_compatible,
	.add=timer_add,
};

static void psci_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(context->psci.found)return;
	const char*method=fdt_getprop(context->fdt,node,"method",NULL);
	context->psci.hvc=method&&!strcmp(method,"hvc");
	context->psci.found=true;
}

static const char*const psci_compatible[]={"arm,psci-1.0","arm,psci-0.2",NULL};

const acpi_dt_driver acpi_dt_driver_psci={
	.name="PSCI",
	.compatible=psci_compatible,
	.add=psci_add,
};
