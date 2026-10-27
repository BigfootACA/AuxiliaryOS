/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH11K_QMI_H
#define ATH11K_QMI_H
#include"core.h"
#include"../common/memory.h"
#include"../common/firmware.h"

enum ath11k_qmi_state{
	ATH11K_QMI_SERVICE,ATH11K_QMI_IND,ATH11K_QMI_HOST,
	ATH11K_QMI_REQUEST_MEM,ATH11K_QMI_RESPOND_MEM,ATH11K_QMI_MEM_READY,
	ATH11K_QMI_CAP,ATH11K_QMI_FETCH,ATH11K_QMI_REGDB,ATH11K_QMI_BOARD,
	ATH11K_QMI_M3,ATH11K_QMI_WAIT_READY,ATH11K_QMI_FW_READY,ATH11K_QMI_FAILED,
};

struct ath11k_qmi{
	device*dev;
	const ath11k_hw_params*hw;
	qmi_handle*handle;
	qmi_txn txn;
	qmi_response_type_v01 response;
	struct ath_wlfw_target target;
	struct ath_wlfw_mem_request request;
	struct ath_wlfw_mem_chunk mem[ATH_WLFW_MAX_MEM],m3;
	struct ath_board_data board,regdb;
	uint32_t node,segment;
	uint64_t deadline;
	size_t offset,sent;
	uint16_t vendor,device,subvendor,subdevice;
	char variant[33];
	char*directory;
	enum ath11k_qmi_state state;
	bool mem_requested,mem_ready,fw_ready;
	int error;
};

extern int ath11k_qmi_init(struct ath11k_qmi*q,device*dev,const ath11k_hw_params*hw,uint32_t node);
extern int ath11k_qmi_poll(struct ath11k_qmi*q,uint64_t now);
extern int ath11k_qmi_deinit(struct ath11k_qmi*q,bool stopped);
#endif
