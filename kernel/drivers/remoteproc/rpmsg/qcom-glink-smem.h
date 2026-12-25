/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _QCOM_GLINK_SMEM_PRIVATE_H
#define _QCOM_GLINK_SMEM_PRIVATE_H

#include<kernel/soc/qcom/glink.h>

typedef struct glink_smem_pipe{
	qcom_glink_pipe native;
	volatile uint32_t*tail;
	volatile uint32_t*head;
	uint8_t*fifo;
	qcom_glink_smem*edge;
	bool tx_index_error_reported;
}glink_smem_pipe;

/* The caller has set the pipe's tail and head. The length is a multiple of 8. */
extern void qcom_glink_smem_tx_init(glink_smem_pipe*pipe,qcom_glink_smem*edge,uint8_t*fifo,size_t length);

#endif
