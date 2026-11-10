/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _ARCH_ARM64_MITIGATIONS_H
#define _ARCH_ARM64_MITIGATIONS_H

#include<stdbool.h>
#include<stdint.h>

typedef enum arm64_bhb_mitigation{
	ARM64_BHB_NONE,
	ARM64_BHB_HARDWARE,
	ARM64_BHB_CLEARBHB,
	ARM64_BHB_FIRMWARE,
	ARM64_BHB_LOOP,
}arm64_bhb_mitigation;

typedef enum arm64_ssbd_mitigation{
	ARM64_SSBD_NONE,
	ARM64_SSBD_HARDWARE,
	ARM64_SSBD_FIRMWARE,
}arm64_ssbd_mitigation;

typedef struct arm64_mitigation_info{
	bool initialized;
	bool spectre_v2_affected;
	bool spectre_v2_mitigated;
	bool bhb_affected;
	bool bhb_mitigated;
	bool ssbd_affected;
	bool ssbd_mitigated;
	bool kpti_required;
	bool kpti_mitigated;
	arm64_bhb_mitigation bhb;
	arm64_ssbd_mitigation ssbd;
	unsigned bhb_loop_count;
	unsigned cpu_count;
}arm64_mitigation_info;

typedef struct arm64_mitigation_cpu_info{
	bool detected;
	bool firmware_probed;
	bool sb;
	bool spectre_v2_affected;
	bool spectre_v2_mitigated;
	bool bhb_affected;
	bool bhb_mitigated;
	bool ssbd_affected;
	bool ssbd_mitigated;
	bool kpti_required;
	uint64_t midr;
	int32_t wa1;
	int32_t wa2;
	int32_t wa3;
	arm64_bhb_mitigation bhb;
	arm64_ssbd_mitigation ssbd;
	unsigned bhb_loop_count;
}arm64_mitigation_cpu_info;

extern unsigned arm64_bhb_loop_count(uint64_t midr);
extern arm64_bhb_mitigation arm64_bhb_mitigation_select(
	bool ecbhb,bool clearbhb,unsigned loop_count,bool firmware
);
extern arm64_ssbd_mitigation arm64_ssbd_mitigation_select(
	bool ssbs,bool firmware
);
extern void arm64_mitigations_aggregate(
	const arm64_mitigation_cpu_info*cpus,size_t count,
	arm64_mitigation_info*info
);
extern bool arm64_mitigation_cpu_get(
	size_t index,arm64_mitigation_cpu_info*info
);
extern const arm64_mitigation_info*arm64_mitigation_get(void);
extern void arm64_mitigations_init(void);
extern void arm64_mitigations_cpu_init(void);
extern void arm64_spectre_entry(uint64_t*spsr);
extern void arm64_spectre_exit(uint64_t*spsr);

#endif
