/* SPDX-License-Identifier: GPL-2.0-only */
#include"qcom-gcc-types.h"

extern const uint8_t _binary_kaanapali_gpu_dtb_start[];
extern const uint8_t _binary_kaanapali_gpu_dtb_end[];

const qcom_gcc_profile_group qcom_gcc_kaanapali_gpu_profiles={
	.dtb_begin=_binary_kaanapali_gpu_dtb_start,
	.dtb_end=_binary_kaanapali_gpu_dtb_end,
};
