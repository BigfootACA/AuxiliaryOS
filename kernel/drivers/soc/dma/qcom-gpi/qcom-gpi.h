/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm GPI DMA engine, adapted from Linux drivers/dma/qcom/gpi.c.
 */

#ifndef KERNEL_DRIVERS_SOC_DMA_QCOM_GPI_QCOM_GPI_H
#define KERNEL_DRIVERS_SOC_DMA_QCOM_GPI_QCOM_GPI_H

#define TAG "qcom-gpi-dma"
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
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serial.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/soc/qcom/gpi_dma.h>
#include<platform.h>

#define GPI_CHANNELS_PER_INSTANCE 2U
#define GPI_TX_CHANNEL            0U
#define GPI_RX_CHANNEL            1U
#define GPI_MAX_INSTANCES         31U
#define GPI_TRANSFER_ELEMENTS     64U
#define GPI_EVENT_ELEMENTS        256U
#define GPI_ELEMENT_SIZE          16U
#define GPI_COMMAND_SPINS         1000000U
#define GPI_TRE_MAX_LENGTH        0x00ffffffU

/* Downstream request flags; upstream cells carry no flags word. */
#define GPI_REQUEST_FLAGS_STATIC  (0x1eU)
#define GPI_REQUEST_FLAGS_SHIFT   1U
#define GPI_REQUEST_FLAGS_PRIORITY BIT(0)
#define GPI_REQUEST_FLAGS_VALID   (GPI_REQUEST_FLAGS_STATIC|GPI_REQUEST_FLAGS_PRIORITY)

#define GPI_TRE_NOP               0x01U
#define GPI_TRE_DMA               0x10U
#define GPI_TRE_IMMEDIATE_DMA     0x11U
#define GPI_TRE_GO                0x20U
#define GPI_TRE_CONFIG0           0x22U
#define GPI_TRE_LOCK              0x30U
#define GPI_TRE_UNLOCK            0x31U
#define GPI_TRE_CHAIN             BIT(0)
#define GPI_TRE_IEOB              BIT(8)
#define GPI_TRE_IEOT              BIT(9)
#define GPI_TRE_BEI               BIT(10)
#define GPI_TRE_LINK              BIT(11)
#define GPI_TRE_TYPE(type)        ((uint32_t)(type)<<16)

#define GPI_CH_CONTEXT(instance,channel) \
	(0x20000U+0x4000U*(instance)+0x80U*(channel))
#define GPI_EV_CONTEXT(instance)  (0x21000U+0x4000U*(instance))
#define GPI_CH_DOORBELL(instance,channel) \
	(0x22000U+0x4000U*(instance)+0x8U*(channel))
#define GPI_EV_DOORBELL(instance) (0x22100U+0x4000U*(instance))
#define GPI_CH_COMMAND(instance)  (0x23008U+0x4000U*(instance))
#define GPI_EV_COMMAND(instance)  (0x23010U+0x4000U*(instance))
#define GPI_IRQ_TYPE(instance)    (0x23080U+0x4000U*(instance))
#define GPI_IRQ_TYPE_MASK(instance) (0x23088U+0x4000U*(instance))
#define GPI_CH_IRQ_SOURCE(instance) (0x23090U+0x4000U*(instance))
#define GPI_EV_IRQ_SOURCE(instance) (0x23094U+0x4000U*(instance))
#define GPI_CH_IRQ_MASK(instance) (0x23098U+0x4000U*(instance))
#define GPI_EV_IRQ_MASK(instance) (0x2309cU+0x4000U*(instance))
#define GPI_CH_IRQ_CLEAR(instance) (0x230a0U+0x4000U*(instance))
#define GPI_EV_IRQ_CLEAR(instance) (0x230a4U+0x4000U*(instance))
#define GPI_IEOB_IRQ_MASK(instance) (0x230b8U+0x4000U*(instance))
#define GPI_IEOB_IRQ_CLEAR(instance) (0x230c0U+0x4000U*(instance))
#define GPI_GLOBAL_IRQ_STATUS(instance) (0x23100U+0x4000U*(instance))
#define GPI_GLOBAL_IRQ_ENABLE(instance) (0x23108U+0x4000U*(instance))
#define GPI_GLOBAL_IRQ_CLEAR(instance) (0x23110U+0x4000U*(instance))
#define GPI_GENERAL_IRQ_STATUS(instance) (0x23118U+0x4000U*(instance))
#define GPI_GENERAL_IRQ_ENABLE(instance) (0x23120U+0x4000U*(instance))
#define GPI_GENERAL_IRQ_CLEAR(instance) (0x23128U+0x4000U*(instance))
#define GPI_INTERRUPT_SET(instance) (0x23180U+0x4000U*(instance))
#define GPI_MSI_BASE_LSB(instance) (0x23188U+0x4000U*(instance))
#define GPI_MSI_BASE_MSB(instance) (0x2318cU+0x4000U*(instance))
#define GPI_ERROR_LOG(instance)    (0x23200U+0x4000U*(instance))
#define GPI_INSTANCE_SCRATCH0(instance) (0x23400U+0x4000U*(instance))
#define GPI_INSTANCE_SCRATCH1(instance) (0x23404U+0x4000U*(instance))
#define GPI_CH_QOS(instance,channel) \
	(0x2005cU+0x4000U*(instance)+0x80U*(channel))
#define GPI_CH_SCRATCH(instance,channel,index) \
	(0x20060U+0x4000U*(instance)+0x80U*(channel)+4U*(index))

#define GPI_CONTEXT_CONFIG        0x00U
#define GPI_CONTEXT_LENGTH        0x04U
#define GPI_CONTEXT_BASE_LSB      0x08U
#define GPI_CONTEXT_BASE_MSB      0x0cU
#define GPI_CONTEXT_RP_LSB        0x10U
#define GPI_CONTEXT_RP_MSB        0x14U
#define GPI_CONTEXT_WP_LSB        0x18U
#define GPI_CONTEXT_WP_MSB        0x1cU
#define GPI_CONTEXT_INT_MOD       0x20U
#define GPI_CONTEXT_MSI_LSB       0x28U
#define GPI_CONTEXT_MSI_MSB       0x2cU
#define GPI_CONTEXT_RP_UPDATE_LSB 0x30U
#define GPI_CONTEXT_RP_UPDATE_MSB 0x34U

#define GPI_IRQ_GENERAL           BIT(6)
#define GPI_IRQ_IEOB              BIT(3)
#define GPI_IRQ_GLOBAL            BIT(2)
#define GPI_IRQ_EV_CTRL           BIT(1)
#define GPI_IRQ_CH_CTRL           BIT(0)
#define GPI_IRQ_ALL               (GPI_IRQ_GENERAL|GPI_IRQ_IEOB|\
	GPI_IRQ_GLOBAL|GPI_IRQ_EV_CTRL|GPI_IRQ_CH_CTRL)

#define GPI_CH_STATE_MASK         (0xfU<<20)
#define GPI_EV_STATE_MASK         (0xfU<<20)
#define GPI_STATE_NOT_ALLOCATED   0U
#define GPI_STATE_ALLOCATED       1U
#define GPI_STATE_STARTED         2U
#define GPI_STATE_STOPPED         3U
#define GPI_STATE_STOPPING        4U
#define GPI_STATE_ERROR           15U

#define GPI_CH_CMD_ALLOCATE       0U
#define GPI_CH_CMD_START          1U
#define GPI_CH_CMD_STOP           2U
#define GPI_CH_CMD_RESET          9U
#define GPI_CH_CMD_DEALLOCATE     10U
#define GPI_CH_CMD_UART_STALE     32U
#define GPI_CH_CMD_UART_RFR_READY 33U
#define GPI_CH_CMD_UART_RFR_NOT_READY 34U
#define GPI_EV_CMD_ALLOCATE       0U
#define GPI_EV_CMD_RESET          9U
#define GPI_EV_CMD_DEALLOCATE     10U

#define GPI_EVENT_XFER_COMPLETE   0x22U
#define GPI_EVENT_IMMEDIATE       0x30U
#define GPI_EVENT_QUP_NOTIFY      0x31U
#define GPI_EVENT_STALE           0xffU
#define GPI_COMPLETION_SUCCESS    1U
#define GPI_COMPLETION_EOT        2U
#define GPI_COMPLETION_EOB        4U
#define GPI_COMPLETION_ERROR      16U

typedef struct gpi_tre{
	uint32_t word[4];
}gpi_tre;
static_assert(sizeof(gpi_tre)==GPI_ELEMENT_SIZE,"GPI TRE size mismatch");

typedef enum gpi_sw_state{
	GPI_SW_DISABLED,
	GPI_SW_CONFIGURED,
	GPI_SW_PREPARE,
	GPI_SW_ACTIVE,
	GPI_SW_TERMINATING,
	GPI_SW_PAUSED,
	GPI_SW_FAULTED,
}gpi_sw_state;

typedef struct gpi_ring{
	uint8_t*allocation;
	uint8_t*base;
	dma_addr_t allocation_dma;
	dma_addr_t dma;
	size_t allocation_size;
	unsigned length;
	unsigned elements;
	unsigned read;
	unsigned write;
	bool configured;
}gpi_ring;

typedef struct gpi_desc gpi_desc;
typedef struct gpi_channel gpi_channel;
typedef struct gpi_instance gpi_instance;
typedef struct gpi_device gpi_device;
extern int gpi_probe_snapshot(gpi_instance*instance,const char*phase);
extern uint32_t gpi_process_global_error(gpi_instance *instance, uint32_t *log);
extern uint32_t gpi_process_general_error(gpi_instance *instance);

struct gpi_desc{
	dma_async_tx_descriptor tx;
	gpi_desc*next;
	size_t length;
	unsigned tre_count;
	unsigned consumed_tres;
	unsigned first_slot;
	unsigned last_slot;
	gpi_tre tres[];
};

struct gpi_channel{
	gpi_instance*instance;
	dma_chan*chan;
	unsigned chid;
	uint32_t seid;
	uint32_t protocol;
	unsigned requested_tres;
	bool priority;
	gpi_ring ring;
	spinlock lock;
	dma_slave_config slave;
	void*peripheral_config;
	size_t peripheral_size;
	gpi_desc*pending_head;
	gpi_desc*pending_tail;
	gpi_desc*active_head;
	gpi_desc*active_tail;
	/* Finished in the interrupt; their callbacks run and they are freed from retire_work. */
	gpi_desc*retired_head;
	gpi_desc*retired_tail;
	work_struct retire_work;
	task*retire_task;
	dma_cookie_t completed_cookie;
	dma_cookie_t error_first;
	dma_cookie_t error_last;
	dma_cookie_t result_cookie;
	int result;
	bool resources;
	bool failed;
};

struct gpi_instance{
	gpi_device*gpi;
	unsigned id;
	unsigned irq;
	bool enabled;
	bool irq_registered;
	bool irq_line_enabled;
	bool interrupts_configured;
	spinlock irq_lock;
	mutex event_lock;
	work_struct event_work;
	uint32_t irq_error_type;
	uint32_t irq_error_status;
	bool trace_transfer;
	bool trace_issue_return;
	bool trace_irq;
	unsigned transfer_sequence;
	unsigned trace_irq_count,trace_poll_count;
	unsigned irq_calls;
	unsigned irq_ignored;
	bool probe_armed;
	bool probe_recovery;
	unsigned probe_doorbell;
	mutex control_lock;
	bool quiescing;
	bool recovery_needed;
	completion command_completion;
	volatile bool command_waiting;
	volatile bool command_is_event;
	volatile bool command_ignore;
	volatile bool command_observed;
	int command_error;
	uint32_t irq_error_log;
	/* A command poll cleared a raised cause whose interrupt may still arrive. */
	bool irq_consumed;
	volatile uint8_t command_chid;
	volatile uint8_t command_opcode;
	volatile uint8_t command_expected;
	gpi_sw_state state;
	uint8_t event_state;
	uint8_t channel_state[GPI_CHANNELS_PER_INSTANCE];
	gpi_ring event_ring;
	gpi_channel channels[GPI_CHANNELS_PER_INSTANCE];
};

struct gpi_device{
	device*dev;
	uint8_t*base;
	size_t size;
	unsigned ee_offset;
	unsigned max_instances;
	unsigned public_channel_count;
	unsigned event_factor;
	/* Enabled instances, plus the pools dynamic and static requests draw from. */
	uint32_t instance_mask;
	uint32_t dynamic_instance_mask;
	uint32_t static_instance_mask;
	gpi_instance*instances;
	dma_device engine;
	device_dma_handoff handoff;
	bool downstream;
	bool dma_handoff_registered;
#ifdef CONFIG_FULL_SELFTEST
	void(*test_write)(const gpi_device*,unsigned,uint32_t,void*);
	void*test_data;
#endif
};

typedef struct gpi_request{
	uint32_t chid;
	uint32_t seid;
	uint32_t protocol;
	unsigned tres;
	unsigned static_selector;
	bool priority;
}gpi_request;

typedef struct gpi_variant{
	unsigned ee_offset;
	bool downstream;
}gpi_variant;

extern uint32_t gpi_le32(uint32_t value);
extern bool gpi_offset_valid(const gpi_device*gpi,unsigned offset);
extern uint32_t gpi_read(const gpi_device*gpi,unsigned offset);
extern void gpi_write(const gpi_device*gpi,unsigned offset,uint32_t value);
extern uint32_t gpi_ring_dma_low(const gpi_ring*ring,unsigned index);
extern unsigned gpi_ring_available(const gpi_ring*ring);
extern unsigned gpi_ring_distance(const gpi_ring*ring,unsigned from,unsigned to);
extern int gpi_ring_index_from_low(const gpi_ring*ring,uint32_t low,unsigned*index);
extern void gpi_ring_free(gpi_device*gpi,gpi_ring*ring);
extern void gpi_desc_append(gpi_desc**head,gpi_desc**tail,gpi_desc*desc);
extern gpi_desc*gpi_desc_pop(gpi_desc**head,gpi_desc**tail);
extern void gpi_desc_free_list(gpi_desc*head,bool callbacks);
extern void gpi_desc_retire(gpi_channel*channel,gpi_desc*head);
extern void gpi_retire_work(work_struct*work);
extern uint8_t gpi_channel_hw_state(gpi_instance*instance,unsigned chid);
extern uint8_t gpi_event_hw_state(gpi_instance*instance);
extern int gpi_channel_command(gpi_instance*instance,gpi_channel*channel,uint8_t opcode,uint8_t expected,bool ignore_state);
extern int gpi_event_command(gpi_instance*instance,uint8_t opcode,uint8_t expected);
extern void gpi_disable_interrupts(gpi_instance*instance);
extern void gpi_disable_interrupts_locked(gpi_instance*instance);
extern void gpi_program_channel(gpi_channel*channel);
extern void gpi_purge_channel(gpi_channel*channel,bool error);
extern int gpi_request_parse(
	const gpi_device*gpi,const uint32_t*args,unsigned count,gpi_request*request
);
extern int gpi_request_select(
	gpi_device*gpi,const gpi_request*request,gpi_channel**channel
);
extern int gpi_alloc_chan(dma_chan*chan);
extern void gpi_free_chan(dma_chan*chan);
extern int gpi_config(dma_chan*chan,const dma_slave_config*config);
extern dma_async_tx_descriptor*gpi_probe_prep_nop(gpi_channel*channel);
extern dma_async_tx_descriptor*gpi_probe_prep_i2c(gpi_channel*channel,const gpi_i2c_config*config,bool go);
extern dma_async_tx_descriptor*gpi_prep_slave_sg(dma_chan*chan,const dma_sg*sg,unsigned sg_count,dma_transfer_direction direction,unsigned flags);
extern int gpi_free_descriptor(dma_async_tx_descriptor*tx);
extern dma_cookie_t gpi_submit(dma_async_tx_descriptor*tx);
extern void gpi_issue_locked(gpi_channel*channel);
extern void gpi_issue_pending(dma_chan*chan);
extern dma_status gpi_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state);
extern int gpi_i2c_status_error(uint16_t status);
extern int gpi_mark_stale_events(gpi_channel*channel);
extern int gpi_mark_stale_events_locked(gpi_channel*channel);
extern int gpi_terminate(dma_chan*chan);
extern int gpi_reset(dma_chan*chan,bool callbacks);
extern int gpi_pause(dma_chan*chan);
extern int gpi_resume(dma_chan*chan);
extern bool gpi_irq(unsigned irq,void*arg);
extern bool gpi_poll_irq(gpi_instance*instance);
extern uintn_t gpi_irq_lock(gpi_instance*instance);
extern void gpi_irq_unlock(gpi_instance*instance,uintn_t flags);
extern void gpi_command_status(gpi_instance*instance);
extern void gpi_event_work(work_struct*work);
extern void gpi_trace(gpi_instance*instance,const char*phase);
extern void gpi_probe_log(const char*line);
extern void gpi_probe_step(gpi_channel*channel,const char*phase,int value);
extern void gpi_probe_dump_events(gpi_instance*instance);
#ifdef CONFIG_FULL_SELFTEST
extern unsigned gpi_test_mmio;
extern int gpi_test_probe(device*dev,const char*compatible);
extern int gpi_test_remove(device*dev);
extern int gpi_test_free_leftover(gpi_instance*instance);
#endif

#endif
