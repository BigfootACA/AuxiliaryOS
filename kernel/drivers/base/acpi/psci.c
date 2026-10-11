/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include"../../soc/firmware/psci/psci-firmware.h"

static int describe_psci(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	acpi_object_description object={.kind=ACPI_OBJECT_FIRMWARE};
	int error=0;
	spinlock_lock(&dev->lock);
	psci_ctx*data=dev->data;
	if(!data||data->real_version<PSCI_VERSION(0,2))error=ENOTSUP;
	else if(data->method==arm_call_method_smc)object.firmware.psci=ACPI_PSCI_SMC;
	else if(data->method==arm_call_method_hvc)object.firmware.psci=ACPI_PSCI_HVC;
	else error=ENOTSUP;
	spinlock_unlock(&dev->lock);
	if(error)return error;
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops psci_ops={.describe=describe_psci};
REGISTER_DRIVER_ACPI(psci_description,"arm-psci",&psci_ops);
