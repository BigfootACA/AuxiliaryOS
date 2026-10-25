/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH10K_SNOC_H
#define ATH10K_SNOC_H
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/qmi.h>

typedef enum ath10k_snoc_state{
	ATH10K_SNOC_OFF,ATH10K_SNOC_QMI,ATH10K_SNOC_WMI,ATH10K_SNOC_RUNNING,
	ATH10K_SNOC_FAILED,
}ath10k_snoc_state;

typedef struct ath10k_snoc{
	device*dev;
	qmi_handle*qmi;
	qmi_txn txn;
	qmi_response_type_v01 response;
	uint32_t node,instance;
	uint64_t deadline;
	ath10k_snoc_state state;
	int error;
}ath10k_snoc;

extern int ath10k_snoc_init(ath10k_snoc*snoc,device*dev,uint32_t node,uint32_t instance);
extern int ath10k_snoc_poll(ath10k_snoc*snoc,uint64_t now);
extern void ath10k_snoc_deinit(ath10k_snoc*snoc);
#endif
