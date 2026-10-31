/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "scmi-smc"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"scmi-smc.h"
#include<kernel/core/log.h>

static int scmi_find_protocol(scmi_smc_data*data,uint32_t protocol,of_node*out){
	fdt tree=of_node_get_fdt(&data->dev->of);
	uint32_t value;
	int child;
	if(!tree||!out)return EINVAL;
	for(child=fdt_first_subnode(tree,data->dev->of.node);child>=0;child=fdt_next_subnode(tree,child)){
		if(!fdt_is_enabled(tree,child)||fdt_getprop_u32(tree,child,"reg",0,&value)<0||value!=protocol)continue;
		*out=(of_node){.fdt=data->dev->of.fdt,.node=child};
		return 0;
	}
	return ENOENT;
}

#define SCMI_UNPUBLISHED_PERF_POWER BIT(0)
#define SCMI_UNPUBLISHED_PERF_CLOCK BIT(1)
#define SCMI_UNPUBLISHED_POWER BIT(2)
#define SCMI_UNPUBLISHED_RESET BIT(3)
#define SCMI_UNPUBLISHED_CLOCK BIT(4)

void scmi_init_protocol_owners(scmi_smc_data *data)
{
	data->power_owner.parent = data->dev;
	data->power_owner.status = DEVICE_PROBING;
	data->perf_owner.parent = data->dev;
	data->perf_owner.status = DEVICE_PROBING;
	snprintf(data->perf_owner.id, sizeof(data->perf_owner.id), "%s-perf",
		data->dev->id);
}

static void scmi_cleanup_pending(scmi_smc_data *data)
{
	data->dev->remove_pending = true;
	data->power_owner.remove_pending = true;
	data->perf_owner.remove_pending = true;
}

int scmi_resume_protocols(scmi_smc_data *data)
{
	int r;

	if (data->unpublished & SCMI_UNPUBLISHED_CLOCK) {
		r = scmi_publish_clocks(data);
		if (r)
			goto fail;
		data->unpublished &= ~SCMI_UNPUBLISHED_CLOCK;
	}
	if (data->unpublished & SCMI_UNPUBLISHED_RESET) {
		r = reset_controller_register(&data->reset_controller);
		if (r)
			goto fail;
		data->unpublished &= ~SCMI_UNPUBLISHED_RESET;
	}
	if (data->unpublished & SCMI_UNPUBLISHED_POWER) {
		r = power_domain_provider_register(&data->power_provider);
		if (r)
			goto fail;
		data->unpublished &= ~SCMI_UNPUBLISHED_POWER;
	}
	if (data->unpublished & SCMI_UNPUBLISHED_PERF_CLOCK) {
		r = scmi_publish_perf_clocks(data);
		if (r)
			goto fail;
		data->unpublished &= ~SCMI_UNPUBLISHED_PERF_CLOCK;
	}
	if (data->unpublished & SCMI_UNPUBLISHED_PERF_POWER) {
		r = power_domain_provider_register(&data->perf_provider);
		if (r)
			goto fail;
		data->unpublished &= ~SCMI_UNPUBLISHED_PERF_POWER;
	}
	return 0;
fail:
	scmi_cleanup_pending(data);
	return r;
}

int scmi_suspend_protocols(scmi_smc_data *data)
{
	int r, restore;

	if (data->perf_provider.registered) {
		r = power_domain_provider_unregister(&data->perf_provider);
		if (r)
			goto rollback;
		data->unpublished |= SCMI_UNPUBLISHED_PERF_POWER;
	}
	if (data->perf_clock_provider.registered) {
		r = scmi_unpublish_perf_clocks(data);
		if (r)
			goto rollback;
		data->unpublished |= SCMI_UNPUBLISHED_PERF_CLOCK;
	}
	if (data->power_provider.registered) {
		r = power_domain_provider_unregister(&data->power_provider);
		if (r)
			goto rollback;
		data->unpublished |= SCMI_UNPUBLISHED_POWER;
	}
	if (data->reset_controller.registered) {
		r = reset_controller_unregister(&data->reset_controller);
		if (r)
			goto rollback;
		data->unpublished |= SCMI_UNPUBLISHED_RESET;
	}
	if (data->clock_provider.registered) {
		r = scmi_unpublish_clocks(data);
		if (r)
			goto rollback;
		data->unpublished |= SCMI_UNPUBLISHED_CLOCK;
	}
	return 0;
rollback:
	restore = scmi_resume_protocols(data);
	return restore ? restore : r;
}

int scmi_cleanup_protocols(scmi_smc_data *data)
{
	int r;

	r = scmi_suspend_protocols(data);
	if (r)
		goto busy;
	r = scmi_unregister_performance_domains(data);
	if (r)
		goto busy;
	r = scmi_unregister_power_domains(data);
	if (r)
		goto busy;
	r = scmi_unregister_clocks(data);
	if (r)
		goto busy;
	data->unpublished = 0;
	return 0;
busy:
	scmi_cleanup_pending(data);
	return r;
}

static int scmi_smc_probe(device *dev)
{
	scmi_smc_data *data;
	uint32_t smc_id;
	bool mailbox;
	int r, cleanup;

	if (!dev || !dev->data)
		return EINVAL;
	data = dev->data;
	mailbox = of_is_compatible(&dev->of, "arm,scmi");
	memzero(data, sizeof(*data));
	data->dev = dev;
	data->transport_type = mailbox ? SCMI_TRANSPORT_MAILBOX : SCMI_TRANSPORT_SMC;
	scmi_init_protocol_owners(data);
	if (!mailbox) {
		if (of_read_u32(&dev->of, "arm,smc-id", &smc_id) < 0)
			return EINVAL;
		data->smc_id = smc_id;
	}
	mutex_init(&data->lock, mailbox ? "scmi-mailbox" : "scmi-smc");
	r = scmi_map_tx_shmem(data);
	if (r)
		return r;
	if (mailbox) {
		r = scmi_setup_mailbox(data);
		if (r)
			goto fail;
	} else if (of_is_compatible(&dev->of, "arm,scmi-smc-param")) {
		if (data->shmem_phys >> 44) {
			r = ERANGE;
			goto fail;
		}
		data->parameter1 = data->shmem_phys >> 12;
		data->parameter2 = data->shmem_phys & 0xfffU;
	} else if (of_is_compatible(&dev->of, "qcom,scmi-smc")) {
		uint8_t cap[8];

		if (data->shmem_size < SCMI_SHMEM_PAYLOAD + 8U) {
			r = ERANGE;
			goto fail;
		}
		scmi_shmem_read(data, (unsigned int)(data->shmem_size - 8U), cap, sizeof(cap));
		data->parameter1 = scmi_get_le64(cap);
	}
	data->power_node_valid = !scmi_find_protocol(data, SCMI_PROTOCOL_POWER, &data->power_node);
	data->perf_node_valid = !scmi_find_protocol(data, SCMI_PROTOCOL_PERF, &data->perf_node);
	data->clock_node_valid = !scmi_find_protocol(data, SCMI_PROTOCOL_CLOCK, &data->clock_node);
	data->reset_node_valid = !scmi_find_protocol(data, SCMI_PROTOCOL_RESET, &data->reset_node);
	if (!data->power_node_valid && !data->perf_node_valid &&
	    !data->clock_node_valid && !data->reset_node_valid) {
		r = ENODEV;
		goto fail;
	}
	r = scmi_register_clocks(data);
	if (r)
		goto fail;
	r = scmi_register_resets(data);
	if (r)
		goto fail;
	r = scmi_register_power_domains(data);
	if (r)
		goto fail;
	r = scmi_register_performance_domains(data);
	if (r)
		goto fail;
	data->power_owner.status = DEVICE_STARTED;
	data->perf_owner.status = DEVICE_STARTED;
	dev_info(dev, "SCMI %s transport at 0x%"FMT_H64,
		 mailbox ? "mailbox" : "SMC", data->shmem_phys);
	return 0;
fail:
	cleanup = scmi_cleanup_protocols(data);
	if (cleanup)
		return cleanup;
	scmi_release_transport(data);
	return r;
}

static int scmi_smc_remove(device *dev)
{
	scmi_smc_data *data;
	int r;

	if (!dev || !dev->data)
		return EINVAL;
	data = dev->data;
	if (data->dev != dev)
		return EINVAL;
	r = scmi_suspend_protocols(data);
	if (r)
		return r;
	r = scmi_cleanup_protocols(data);
	if (r)
		return r;
	scmi_release_transport(data);
	memzero(data, sizeof(*data));
	return 0;
}

#endif
static of_match scmi_smc_matches[]={
	{"arm,scmi",NULL},
	{"arm,scmi-smc",NULL},
	{"arm,scmi-smc-param",NULL},
	{"qcom,scmi-smc",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(scmi_acpi,scmi_smc_matches,false);
#else
extern const struct driver_acpi_ops scmi_acpi;

static driver scmi_smc_driver={
	.acpi=&scmi_acpi,
	.id="scmi",
	.name="ARM SCMI SMC/mailbox transport",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(scmi_smc_data),
	.probe=scmi_smc_probe,
	.remove=scmi_smc_remove,
	.of=scmi_smc_matches,
};

REGISTER_DRIVER(scmi_smc_driver);
#endif
