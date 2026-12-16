// SPDX-License-Identifier: GPL-2.0-only
/*
 * V1 skeleton bodies. Each function keeps its final signature; the work
 * package named beside it replaces the body (design §15).
 */
#include<errno.h>
#include<kernel/media/core.h>
#include"vcodec-internal.h"

int vcodec_resources_get(vcodec_core*core){(void)core;return ENOSYS;}		/* C */
void vcodec_resources_put(vcodec_core*core){(void)core;}			/* C */
int vcodec_firmware_load(vcodec_core*core){(void)core;return ENOSYS;}		/* C */
void vcodec_firmware_unload(vcodec_core*core){(void)core;}			/* C */
int vcodec_power_on(vcodec_core*core){(void)core;return ENOSYS;}		/* C */
void vcodec_power_off(vcodec_core*core){(void)core;}				/* C */
int vcodec_power_scale(vcodec_core*core){(void)core;return ENOSYS;}		/* C, F */
int vcodec_buffers_alloc_internal(vcodec_inst*inst){(void)inst;return ENOSYS;}	/* D */
void vcodec_buffers_free_internal(vcodec_inst*inst){(void)inst;}		/* D */

static int stub_configure(struct media_session*s,ipcbus_view config,media_format*out){
	(void)s;(void)config;(void)out;return ENOSYS;				/* D, E */
}
static int stub_submit(struct media_session*s,media_job*job){
	(void)s;(void)job;return ENOSYS;					/* D, E */
}
static void stub_flush(struct media_session*s){(void)s;}			/* D */
static void stub_close(struct media_session*s){(void)s;}			/* D */

const media_device_ops vcodec_media_ops={
	.configure=stub_configure,
	.submit=stub_submit,
	.flush=stub_flush,
	.close=stub_close,
};
