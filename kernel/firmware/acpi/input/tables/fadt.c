/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../private.h"

struct acpi_fadt_info acpi_fadt_info;

static int handle_fadt(const acpi_table*table){
	const acpi_header*header=acpi_table_header(table);
	if(header->length<sizeof(struct acpi_fadt))return EINVAL;
	const struct acpi_fadt*fadt=acpi_table_data(table);
	struct acpi_fadt_info*info=&acpi_fadt_info;
	memset(info,0,sizeof(*info));
	info->present=true;
	info->sci_irq=fadt->sci_int;
	info->boot_arch=fadt->iapc_boot_arch;
	info->flags=fadt->flags;
	info->hardware_reduced=!!(fadt->flags&(1U<<20));
	if(header->length>=ACPI_FADT_ARM_BOOT_ARCH_END){
		const uint8_t*bytes=acpi_table_data(table);
		memcpy(&info->arm_boot_arch,
			bytes+ACPI_FADT_ARM_BOOT_ARCH_OFFSET,
			sizeof(info->arm_boot_arch));
	}
	info->psci_compliant=!!(info->arm_boot_arch&(1U<<0));
	info->psci_use_hvc=!!(info->arm_boot_arch&(1U<<1));
	info->dsdt=fadt->dsdt;
	if(header->length>=ACPI_FADT_X_DSDT_END){
		const uint8_t*bytes=acpi_table_data(table);
		memcpy(&info->x_dsdt,bytes+140,sizeof(info->x_dsdt));
	}
	if(!info->x_dsdt)info->x_dsdt=info->dsdt;
	if(!info->dsdt&&!info->x_dsdt)return EINVAL;
	log_debug("ACPI FADT flags=0x%x boot-arch=0x%x sci=%u",info->flags,info->boot_arch,info->sci_irq);
	return 0;
}

static const struct acpi_table_registration fadt_registration={
	.signature=ACPI_FADT_SIGNATURE,
	.phase=ACPI_PHASE_EARLY,
	.minimum_revision=1,
	.maximum_revision=6,
	.required=true,
	.handle=handle_fadt,
};

REGISTER_ACPI_TABLE(fadt,fadt_registration);

int acpi_psci_config(bool*compliant,bool*use_hvc){
	if(!acpi_fadt_info.present)return ENOENT;
	if(compliant)*compliant=acpi_fadt_info.psci_compliant;
	if(use_hvc)*use_hvc=acpi_fadt_info.psci_use_hvc;
	return 0;
}
