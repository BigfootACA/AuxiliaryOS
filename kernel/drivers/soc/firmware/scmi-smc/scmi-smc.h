/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_SOC_FIRMWARE_SCMI_SMC_H
#define _KERNEL_DRIVERS_SOC_FIRMWARE_SCMI_SMC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/cpufreq.h>
#include<kernel/soc/mailbox.h>
#include<kernel/power/power_domain.h>
#include<kernel/soc/reset.h>
#include<kernel/virtio/virtio.h>

#define SCMI_PROTOCOL_ATTRIBUTES 0x01U
#define SCMI_PROTOCOL_POWER      0x11U
#define SCMI_PROTOCOL_PERF       0x13U
#define SCMI_PROTOCOL_CLOCK      0x14U
#define SCMI_PROTOCOL_RESET      0x16U

#define SCMI_POWER_DOMAIN_ATTRIBUTES 0x03U
#define SCMI_POWER_STATE_SET         0x04U
#define SCMI_POWER_STATE_GET         0x05U
#define SCMI_POWER_GENERIC_ON        0U
#define SCMI_POWER_GENERIC_OFF       BIT(30)

#define SCMI_PERF_DOMAIN_ATTRIBUTES 0x03U
#define SCMI_PERF_DESCRIBE_LEVELS   0x04U
#define SCMI_PERF_LEVEL_SET         0x07U
#define SCMI_PERF_LEVEL_GET         0x08U
#define SCMI_MAX_PERF_LEVELS        4096U

#define SCMI_CLOCK_ATTRIBUTES 0x03U
#define SCMI_CLOCK_RATE_SET   0x05U
#define SCMI_CLOCK_RATE_GET   0x06U
#define SCMI_CLOCK_CONFIG_SET 0x07U
#define SCMI_CLOCK_CONFIG_GET 0x0bU

#define SCMI_RESET_COMMAND 0x04U

#define SCMI_SHMEM_STATUS        0x04U
#define SCMI_SHMEM_FLAGS         0x10U
#define SCMI_SHMEM_LENGTH        0x14U
#define SCMI_SHMEM_HEADER        0x18U
#define SCMI_SHMEM_PAYLOAD       0x1cU
#define SCMI_SHMEM_CHANNEL_FREE  BIT(0)
#define SCMI_SHMEM_CHANNEL_ERROR BIT(1)
#define SCMI_SHMEM_INTR_ENABLED  BIT(0)
#define SCMI_MAX_PAYLOAD         104U
#define SCMI_MAX_CLOCKS          4096U
#define SCMI_MAX_POWER_DOMAINS   4096U
#define SCMI_TIMEOUT_MS          30U
#define SCMI_MAX_MAILBOXES       4U
#define SCMI_MBOX_INVALID        UINT_MAX

typedef struct scmi_smc_data scmi_smc_data;
struct scmi_perf;

typedef enum scmi_transport_type{
	SCMI_TRANSPORT_SMC,
	SCMI_TRANSPORT_MAILBOX,
	SCMI_TRANSPORT_VIRTIO,
}scmi_transport_type;

typedef struct scmi_clock{
	scmi_smc_data*transport;
	clk_hw hw;
	uint32_t id;
	char name[64];
	bool registered;
}scmi_clock;

typedef struct scmi_power{
	scmi_smc_data*transport;
	power_domain domain;
	char name[64];
}scmi_power;

struct scmi_smc_data{
	device*dev;
	scmi_transport_type transport_type;
	virtio_device*virtio_vdev;
	virtio_queue*virtio_tx;
	completion virtio_complete;
	uint8_t*virtio_request;
	uint8_t*virtio_response;
	size_t virtio_buffer_size;
	bool virtio_removed;
	uint8_t*shmem;
	void*shmem_mapping;
	uint64_t shmem_phys;
	size_t shmem_size;
	uint8_t*rx_shmem;
	void*rx_shmem_mapping;
	uint64_t rx_shmem_phys;
	size_t rx_shmem_size;
	uint8_t rx_io_width;
	uint32_t smc_id;
	uint64_t parameter1;
	uint64_t parameter2;
	uint8_t io_width;
	mbox_client mailbox_clients[SCMI_MAX_MAILBOXES];
	mbox_chan*mailbox_chans[SCMI_MAX_MAILBOXES];
	unsigned mailbox_count;
	unsigned shmem_count;
	unsigned tx_reply_index;
	unsigned rx_index;
	unsigned rx_reply_index;
	mutex lock;
	uint16_t token;
	device power_owner;
	device perf_owner;
	unsigned int unpublished;
	of_node perf_node;
	of_node power_node;
	of_node clock_node;
	of_node reset_node;
	struct scmi_perf *perf_domains;
	power_domain **perf_domain_ptrs;

	clk_hw **perf_clock_hws;
	unsigned int num_perf_domains;
	scmi_smc_data *perf_online_next;
	uint32_t perf_protocol_version;
	power_domain_provider perf_provider;
	clk_provider perf_clock_provider;
	bool perf_node_valid;
	bool perf_has_power_domains;
	bool perf_has_clocks;
	scmi_power*power_domains;
	power_domain**power_domain_ptrs;
	unsigned num_power_domains;
	power_domain_provider power_provider;
	scmi_clock*clocks;
	clk_hw**clock_hws;
	unsigned num_clocks;
	unsigned registered_clocks;
	uint32_t clock_protocol_version;
	clk_provider clock_provider;
	reset_controller reset_controller;
	bool power_node_valid;
	bool clock_node_valid;
	bool reset_node_valid;
};

extern uint32_t scmi_get_le32(const void*buffer);
extern uint64_t scmi_get_le64(const void*buffer);
extern void scmi_put_le32(void*buffer,uint32_t value);
extern void scmi_put_le64(void*buffer,uint64_t value);
extern uint32_t scmi_shmem_read32_region(uint8_t*base,uint8_t io_width,unsigned offset);
extern void scmi_shmem_write32_region(uint8_t*base,uint8_t io_width,unsigned offset,uint32_t value);
extern uint32_t scmi_shmem_read32(scmi_smc_data*data,unsigned offset);
extern void scmi_shmem_write32(scmi_smc_data*data,unsigned offset,uint32_t value);
extern void scmi_shmem_write(scmi_smc_data*data,unsigned offset,const void*buffer,size_t length);
extern void scmi_shmem_read(scmi_smc_data*data,unsigned offset,void*buffer,size_t length);
extern int scmi_map_tx_shmem(scmi_smc_data*data);
extern int scmi_map_rx_shmem(scmi_smc_data*data);
extern void scmi_unmap_shmem(scmi_smc_data*data);
extern int scmi_xfer(scmi_smc_data*data,uint8_t protocol,uint8_t command,const void*tx,size_t tx_length,void*rx,size_t rx_capacity,size_t*rx_length);
extern int scmi_virtio_xfer(scmi_smc_data*data,uint8_t protocol,uint8_t command,const void*tx,size_t tx_length,void*rx,size_t rx_capacity,size_t*rx_length);
extern int scmi_protocol_version(scmi_smc_data*data,uint8_t protocol,uint32_t*version);
extern int scmi_setup_mailbox(scmi_smc_data*data);
extern void scmi_release_transport(scmi_smc_data*data);
extern int scmi_register_power_domains(scmi_smc_data*data);
extern int scmi_unregister_power_domains(scmi_smc_data*data);
extern int scmi_register_performance_domains(scmi_smc_data *data);
extern int scmi_unregister_performance_domains(scmi_smc_data *data);
extern int scmi_cpufreq_register(scmi_smc_data *data, cpu **cpus, size_t count);
extern int scmi_unpublish_perf_clocks(scmi_smc_data *data);
extern int scmi_publish_perf_clocks(scmi_smc_data *data);
extern int scmi_suspend_protocols(scmi_smc_data *data);
extern int scmi_resume_protocols(scmi_smc_data *data);
extern int scmi_cleanup_protocols(scmi_smc_data *data);
extern void scmi_init_protocol_owners(scmi_smc_data *data);
extern int scmi_unpublish_clocks(scmi_smc_data *data);
extern int scmi_publish_clocks(scmi_smc_data *data);
extern int scmi_register_clocks(scmi_smc_data*data);
extern int scmi_unregister_clocks(scmi_smc_data*data);
extern int scmi_register_resets(scmi_smc_data*data);

#endif
