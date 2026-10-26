/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_QCOM_GXCLKCTL_H
#define KERNEL_QCOM_GXCLKCTL_H
#include<kernel/power/power_domain.h>
/* Recovery only: CM3 and CP must already be halted and DMA bus-halted. */
extern int qcom_gxclkctl_force_off(power_domain_handle*handle);
#endif
