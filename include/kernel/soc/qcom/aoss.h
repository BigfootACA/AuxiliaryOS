/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm Always-On Subsystem QMP client interface. */

#ifndef INCLUDE_KERNEL_SOC_QCOM_AOSS_H
#define INCLUDE_KERNEL_SOC_QCOM_AOSS_H

#include<defines.h>

typedef struct device device;
typedef struct qmp qmp;

#ifdef __cplusplus
extern "C"{
#endif

#if defined(cdecl_attr_printf)
extern int qmp_send(qmp*handle,const char*fmt,...) cdecl_attr_printf(2,3);
#else
extern int qmp_send(qmp*handle,const char*fmt,...);
#endif
extern qmp*qmp_get(device*consumer);
extern void qmp_put(qmp*handle);

#ifdef __cplusplus
}
#endif
#endif
