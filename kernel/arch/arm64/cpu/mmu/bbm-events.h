/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_ARCH_ARM64_CPU_MMU_BBM_EVENTS_H
#define KERNEL_ARCH_ARM64_CPU_MMU_BBM_EVENTS_H

typedef enum bbm_event{
	BBM_WRITE_INVALID=0,
	BBM_WRITE_VALID=1,
	BBM_BARRIER=2,
	BBM_TLBI=3,
	BBM_BARRIER2=4,
	BBM_FINISH=5,
}bbm_event;

#endif
