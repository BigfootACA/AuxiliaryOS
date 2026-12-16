/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Driver-internal objects and the interfaces between the core and its
 * parts. V1 skeleton: the functions exist with their final signatures and
 * return ENOSYS; each names the design section and work package that fills it.
 */
#ifndef QCOM_VCODEC_INTERNAL_H
#define QCOM_VCODEC_INTERNAL_H

#include<kernel/core/driver.h>
#include"vcodec.h"
#include"hfi-queue.h"

struct vcodec_core{
	device*dev;
	const vcodec_soc*soc;
	struct vcodec_platform platform;
	uint8_t*regs;
	size_t regs_size;
	vcodec_core_state state;
	int error;			/* errno behind VCODEC_CORE_FAILED */
	vcodec_queue queues[VCODEC_QUEUES];
	void*queue_mem;
	uint64_t queue_iova;
	struct media_device*media;
};

typedef struct vcodec_inst{
	vcodec_core*core;
	struct media_session*session;
	vcodec_inst_state state;
	uint32_t session_id;
}vcodec_inst;

/* resources.c (design §3, §11; work package C) */
extern int vcodec_resources_get(vcodec_core*core);
extern void vcodec_resources_put(vcodec_core*core);
/* firmware.c (design §4; work package C) */
extern int vcodec_firmware_load(vcodec_core*core);
extern void vcodec_firmware_unload(vcodec_core*core);
/* power.c (design §11; work packages C and F) */
extern int vcodec_power_on(vcodec_core*core);
extern void vcodec_power_off(vcodec_core*core);
extern int vcodec_power_scale(vcodec_core*core);
/* buffers.c (design §9; work package D) */
extern int vcodec_buffers_alloc_internal(vcodec_inst*inst);
extern void vcodec_buffers_free_internal(vcodec_inst*inst);
/* inst.c (design §1, §7.2; work packages D and E) */
extern const struct media_device_ops vcodec_media_ops;
/* core.c (design §7.1, §8) */
extern int vcodec_core_start(vcodec_core*core);
extern void vcodec_core_fail(vcodec_core*core,int error);

#endif
