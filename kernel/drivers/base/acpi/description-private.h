/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_BASE_ACPI_DESCRIPTION_PRIVATE_H
#define KERNEL_DRIVERS_BASE_ACPI_DESCRIPTION_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/of-irq-spec.h>
#include<kernel/firmware/acpi-description.h>

extern int acpi_driver_gsi(of_node*node,int index,uint32_t*gsi,irq_type*type);
extern int acpi_description_adopt_pci_root(
	acpi_description_builder*builder,const acpi_object_description*root,bool*adopted
);

#define REGISTER_DRIVER_ACPI(_key,_id,_ops) \
	static const acpi_driver_description _key={.source=ACPI_DESCRIPTION_DRIVER,.driver_id=_id,.ops=_ops}; \
	INITDATA(_key,INITDATA_ACPI_DESCRIPTION,&_key)

#endif
