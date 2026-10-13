/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"catalog.h"

const qcom_dpu_variant dpu_v6_5_qcm2290={
	.name="QCM2290",
	.core_major=6,
	.core_minor=5,
	.pipe_count=1,
	.intf_count=2,
	.ctl={0x1000},
	.sspp={0x24000},
	.lm={0x44000},
	.lm_id={0},
	.sspp_id={DPU_SSPP_DMA0},
	.intf={0,0x6a800},
	.intf_type={DPU_INTF_UNUSED,DPU_INTF_DSI},
	.maximum_offset=0x6a8ac,
};
