/* SPDX-License-Identifier: GPL-2.0-only */
#include"backend.h"

extern const uint8_t _binary_a630_hwcg_dtb_start[];
extern const uint8_t _binary_a630_hwcg_dtb_end[];

const adreno_hwcg_data adreno_a630_hwcg_data={
	.start=_binary_a630_hwcg_dtb_start,.end=_binary_a630_hwcg_dtb_end,
};
