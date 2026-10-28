/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../firmware/scmi-smc/acpi.h"

static void cpucp_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
#if defined(CONFIG_ARM_SCMI)
	if(scmi_acpi_claim_mailbox(context,node))dsdt_add_resource_device(scope,context,node,"MBOX");
#else
	(void)scope;(void)context;(void)node;(void)index;
#endif
}

const driver_acpi_ops qcom_cpucp_acpi={
	.dt_order=ACPI_DT_SCMI_MAILBOX,
	.dt_describe=cpucp_add,
};
