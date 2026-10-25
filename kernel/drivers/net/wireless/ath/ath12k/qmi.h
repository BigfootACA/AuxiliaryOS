/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_QMI_H
#define ATH12K_QMI_H
#include<kernel/soc/qcom/qmi.h>
#include"hw.h"

#define ATH12K_QMI_MAX_MEM_SEG 52U
#define ATH12K_QMI_TIMEOUT_MS 10000U

enum ath12k_qmi_state{
	ATH12K_QMI_SERVICE,ATH12K_QMI_PHY_CAP,ATH12K_QMI_IND_REGISTER,
	ATH12K_QMI_HOST_CAP,ATH12K_QMI_REQUEST_MEM,ATH12K_QMI_RESPOND_MEM,
	ATH12K_QMI_MEM_READY,ATH12K_QMI_TARGET_CAP,ATH12K_QMI_CAP_READY,
	ATH12K_QMI_FAILED,
};

struct ath12k_qmi_phy_cap{
	qmi_response_type_v01 resp;
	uint8_t num_phy_valid,num_phy,board_id_valid;
	uint32_t board_id;
};

struct ath12k_qmi_ind_register{
	uint8_t fw_ready,request_mem,mem_ready,init_done,cal_done;
	uint32_t client_id;
};

struct ath12k_qmi_host_cap{
	uint32_t num_clients;
	uint8_t nm_modem,bdf_support,m3_support,m3_cache,cal_done,mem_mode;
	uint64_t features;
};

struct ath12k_qmi_mem_cfg{
	uint64_t offset;
	uint32_t size;
	uint8_t secure;
};

struct ath12k_qmi_mem_seg{
	uint32_t size,type,n_cfg;
	struct ath12k_qmi_mem_cfg cfg[2];
};

struct ath12k_qmi_request_mem{
	uint32_t n_seg;
	struct ath12k_qmi_mem_seg seg[ATH12K_QMI_MAX_MEM_SEG];
};

struct ath12k_qmi_mem_response{
	uint64_t addr;
	uint32_t size,type;
	uint8_t restore;
};

struct ath12k_qmi_respond_mem{
	uint32_t n_seg;
	struct ath12k_qmi_mem_response seg[ATH12K_QMI_MAX_MEM_SEG];
};

struct ath12k_qmi_target_cap{
	qmi_response_type_v01 resp;
	uint8_t chip_valid;
	struct{uint32_t id,family;}chip;
	uint8_t board_valid;
	uint32_t board;
	uint8_t soc_valid;
	uint32_t soc;
	uint8_t version_valid;
	struct{uint32_t number;char timestamp[33];}version;
	uint8_t build_id_valid;
	char build_id[129];
};

struct ath12k_mem_chunk{
	void*vaddr;
	dma_addr_t paddr;
	size_t size;
	uint32_t type;
};

struct ath12k_qmi{
	device*dev;
	const struct ath12k_hw_params*hw;
	qmi_handle*handle;
	qmi_txn txn;
	uint32_t node;
	uint64_t deadline;
	enum ath12k_qmi_state state;
	int error;
	bool mem_requested,mem_ready;
	struct ath12k_qmi_phy_cap phy;
	qmi_response_type_v01 response;
	struct ath12k_qmi_target_cap target;
	struct ath12k_qmi_request_mem request;
	struct ath12k_mem_chunk mem[ATH12K_QMI_MAX_MEM_SEG];
};

extern int ath12k_qmi_init(struct ath12k_qmi*qmi,device*dev,const struct ath12k_hw_params*hw,uint32_t node);
extern int ath12k_qmi_poll(struct ath12k_qmi*qmi,uint64_t now);
/* DMA may be freed only after the transport has confirmed endpoint reset. */
extern int ath12k_qmi_deinit(struct ath12k_qmi*qmi,bool dma_stopped);
#endif
