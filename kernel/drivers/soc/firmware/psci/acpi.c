/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/firmware/acpi-dt.h>

static void psci_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(context->psci.found)return;
	const char*method=fdt_getprop(context->fdt,node,"method",NULL);
	context->psci.hvc=method&&!strcmp(method,"hvc");
	context->psci.found=true;
}


const driver_acpi_ops psci_acpi={
	.dt_order=ACPI_DT_PSCI,
	.dt_describe=psci_add,
};
