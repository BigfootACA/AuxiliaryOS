/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_NET_QRTR_MHI_H
#define _KERNEL_NET_QRTR_MHI_H

#include<kernel/bus/mhi.h>

typedef struct qrtr_mhi qrtr_mhi;
extern int qrtr_mhi_probe(qrtr_mhi**out,mhi_controller*c,unsigned ul,unsigned dl);
/* Call after START channel completions; EAGAIN means the channels are pending. */
extern int qrtr_mhi_start(qrtr_mhi*qdev);
/* The controller must have completed mhi_power_down before removal. */
extern int qrtr_mhi_remove(qrtr_mhi*qdev);

#endif
