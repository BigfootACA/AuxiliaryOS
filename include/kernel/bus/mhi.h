/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BUS_MHI_H
#define _KERNEL_BUS_MHI_H

#include<kernel/soc/dma.h>
#include<kernel/firmware/firmware.h>

typedef struct mhi_controller mhi_controller;
typedef struct mhi_host mhi_host;

typedef enum mhi_state{
	MHI_STATE_RESET=0,
	MHI_STATE_READY=1,
	MHI_STATE_M0=2,
	MHI_STATE_M1=3,
	MHI_STATE_M2=4,
	MHI_STATE_M3=5,
	MHI_STATE_BHI=7,
	MHI_STATE_SYS_ERR=0xff,
}mhi_state;

typedef enum mhi_ee_type{
	MHI_EE_PBL,
	MHI_EE_SBL,
	MHI_EE_AMSS,
	MHI_EE_RDDM,
	MHI_EE_WFW,
	MHI_EE_PTHRU,
	MHI_EE_EDL,
	MHI_EE_FP,
}mhi_ee_type;

typedef struct mhi_channel_config{
	unsigned num;
	const char*name;
	unsigned num_elements;
	unsigned event_ring;
	dma_direction dir;
	unsigned ee_mask;
}mhi_channel_config;

typedef struct mhi_event_config{
	unsigned num_elements;
	unsigned irq;
	unsigned irq_moderation_ms;
}mhi_event_config;

typedef struct mhi_controller_config{
	unsigned max_channels;
	unsigned num_channels;
	const mhi_channel_config*ch_cfg;
	unsigned num_events;
	const mhi_event_config*event_cfg;
}mhi_controller_config;

typedef struct mhi_result{
	void*buf_addr;
	void*cookie;
	size_t bytes_xferd;
	int transaction_status;
}mhi_result;

typedef void(*mhi_xfer_cb)(mhi_controller*cntrl,unsigned channel,const mhi_result*result);

struct mhi_controller{
	device*cntrl_dev;
	size_t reg_len;
	uint64_t iova_start,iova_stop;
	unsigned timeout_ms;
	size_t sbl_size,seg_len;
	/* Optional firmware RAM dump size and destination; zero disables it. */
	size_t rddm_size;
	const char*rddm_path;
	const char*fw_image;
	/* Optional image owned by the caller until mhi_async_power_up returns. */
	const uint8_t*fw_data;
	size_t fw_size;
	const char*firmware_directory;
	int(*read_reg)(mhi_controller*cntrl,uint32_t offset,uint32_t*value);
	int(*write_reg)(mhi_controller*cntrl,uint32_t offset,uint32_t value);
	/* Success guarantees that the endpoint can no longer DMA. */
	int(*reset)(mhi_controller*cntrl);
	/* Optional, for mhi_power_down_forced: the same guarantee without the
	 * MHI reset handshake, such as bus mastering off. */
	int(*stop_dma)(mhi_controller*cntrl);
	void*priv;
	mhi_host*host;
};

/* Lifecycle and event processing run serialized in the controller's worker.
 * Transfer callbacks may queue buffers; teardown follows IRQ/worker draining. */
extern int mhi_register_controller(mhi_controller*cntrl,const mhi_controller_config*config);
extern int mhi_unregister_controller(mhi_controller*cntrl);
extern int mhi_prepare_for_power_up(mhi_controller*cntrl);
extern int mhi_async_power_up(mhi_controller*cntrl);
extern int mhi_process_events(mhi_controller*cntrl);
extern bool mhi_is_ready(mhi_controller*cntrl);
extern bool mhi_is_quiesced(mhi_controller*cntrl);
extern int mhi_power_down(mhi_controller*cntrl);
/* As Linux mhi_power_down(cntrl, false) for a device in RDDM or SYS_ERR,
 * which does not complete MHI reset: stop_dma, not reset, ends its DMA. */
extern int mhi_power_down_forced(mhi_controller*cntrl);
extern int mhi_prepare_for_transfer(mhi_controller*cntrl,unsigned channel,mhi_xfer_cb cb);
/* Success transfers buffer ownership until its completion/cancellation callback. */
extern int mhi_queue_buf(mhi_controller*cntrl,unsigned channel,void*buf,size_t len,void*cookie);
extern unsigned mhi_get_free_desc_count(mhi_controller*cntrl,unsigned channel);
/* Host and context ring positions, at debug level. */
extern void mhi_debug_state(mhi_controller*cntrl);

#endif
