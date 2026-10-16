/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Qualcomm MDSS/DPU/rotator pixel format mapping.
 * Register layout follows Linux drivers/gpu/drm/msm/disp/mdp_format.c.
 */

#include<defines.h>
#include<errno.h>
#include<kernel/video/color.h>
#include"format.h"

#define QCOM_MDP_BPC8		3U
#define QCOM_MDP_BPC8A		3U
#define QCOM_MDP_RGBA8888_FMT	0x000237ffU

static uint32_t qcom_mdp_build_format(bool alpha){
	uint32_t value=(QCOM_MDP_BPC8A<<6)|(QCOM_MDP_BPC8<<4)|(QCOM_MDP_BPC8<<2)|QCOM_MDP_BPC8;
	if(alpha)value|=BIT(8);
	value|=((4U-1U)<<12)|BIT(17)|((4U-1U)<<9);
	return value;
}

static uint32_t qcom_mdp_build_unpack(uint8_t e0,uint8_t e1,uint8_t e2,uint8_t e3){
	return ((uint32_t)e3<<24)|((uint32_t)e2<<16)|((uint32_t)e1<<8)|e0;
}

int qcom_mdp_format_from_color(color_format format,qcom_mdp_format*result){
	if(unlikely(!result))RET(EINVAL);
	switch(format){
	case FORMAT_ARGB8888:
		*result=(qcom_mdp_format){
			.src_format=qcom_mdp_build_format(true),
			.unpack = qcom_mdp_build_unpack(3, 2, 0, 1),
			.bytes=4,
			.alpha=true,
		};
		break;
	case FORMAT_ABGR8888:
		*result=(qcom_mdp_format){
			.src_format=qcom_mdp_build_format(true),
			.unpack = qcom_mdp_build_unpack(3, 1, 0, 2),
			.bytes=4,
			.alpha=true,
		};
		break;
	case FORMAT_RGBA8888:
		*result=(qcom_mdp_format){
			.src_format=qcom_mdp_build_format(true),
			.unpack = qcom_mdp_build_unpack(2, 0, 1, 3),
			.bytes=4,
			.alpha=true,
		};
		break;
	case FORMAT_BGRA8888:
		*result=(qcom_mdp_format){
			.src_format=QCOM_MDP_RGBA8888_FMT,
			.unpack = qcom_mdp_build_unpack(1, 0, 2, 3),
			.bytes=4,
			.alpha=true,
		};
		break;
	case FORMAT_RGB888:
		*result=(qcom_mdp_format){
			.src_format=(QCOM_MDP_BPC8<<4)|(QCOM_MDP_BPC8<<2)|QCOM_MDP_BPC8|
				((3U-1U)<<12)|BIT(17)|((3U-1U)<<9),
			.unpack = qcom_mdp_build_unpack(2, 0, 1, 0),
			.bytes=3,
			.alpha=false,
		};
		break;
	case FORMAT_BGR888:
		*result=(qcom_mdp_format){
			.src_format=(QCOM_MDP_BPC8<<4)|(QCOM_MDP_BPC8<<2)|QCOM_MDP_BPC8|
				((3U-1U)<<12)|BIT(17)|((3U-1U)<<9),
			.unpack = qcom_mdp_build_unpack(1, 0, 2, 0),
			.bytes=3,
			.alpha=false,
		};
		break;
	case FORMAT_RGB565:
		*result=(qcom_mdp_format){
			.src_format = (1U << 4) | (1U << 2) | 2U | ((3U - 1U) << 12) |
				BIT(17) | ((2U - 1U) << 9),
			.unpack = qcom_mdp_build_unpack(2, 0, 1, 0),
			.bytes=2,
			.alpha=false,
		};
		break;
	case FORMAT_BGR565:
		*result=(qcom_mdp_format){
			.src_format = (1U << 4) | (1U << 2) | 2U | ((3U - 1U) << 12) |
				BIT(17) | ((2U - 1U) << 9),
			.unpack = qcom_mdp_build_unpack(1, 0, 2, 0),
			.bytes=2,
			.alpha=false,
		};
		break;
	default:
		RET(ENOTSUP);
	}
	RET(0);
}

uint32_t qcom_mdp_size(uint32_t width,uint32_t height){
	return (height<<16)|width;
}
