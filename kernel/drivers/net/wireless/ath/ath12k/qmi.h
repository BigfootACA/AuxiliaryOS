/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_QMI_H
#define ATH12K_QMI_H
#include<kernel/soc/qcom/qmi.h>
#include"../common/wlfw.h"
#include"../common/memory.h"
#include"hw.h"
#include"board.h"
#include"firmware.h"

#define ATH12K_QMI_MAX_MEM_SEG ATH_WLFW_MAX_MEM
#define ATH12K_QMI_TIMEOUT_MS 10000U

enum ath12k_qmi_state{
	ATH12K_QMI_SERVICE,ATH12K_QMI_PHY_CAP,ATH12K_QMI_IND_REGISTER,
	ATH12K_QMI_HOST_CAP,ATH12K_QMI_REQUEST_MEM,ATH12K_QMI_RESPOND_MEM,
	ATH12K_QMI_MEM_READY,ATH12K_QMI_TARGET_CAP,ATH12K_QMI_CAP_READY,
	ATH12K_QMI_REGDB,ATH12K_QMI_BDF,ATH12K_QMI_M3,ATH12K_QMI_AUX,
	ATH12K_QMI_QDSS,ATH12K_QMI_WAIT_READY,ATH12K_QMI_FW_READY,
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

/* WLFW host-capability nm_modem (TLV 0x13) bits, as named by Linux ath12k. */
#define ATH12K_QMI_NM_MODEM_SLEEP_CLOCK_INTERNAL BIT(1)
#define ATH12K_QMI_NM_MODEM_HOST_CSTATE BIT(2)
#define ATH12K_QMI_NM_MODEM_PCIE_GLOBAL_RESET BIT(3)

struct ath12k_qmi_host_cap{
	uint32_t num_clients;
	uint8_t nm_modem_valid,nm_modem,bdf_support,m3_support,m3_cache,cal_done,mem_mode;
	uint64_t features;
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
	struct ath12k_fw*firmware;
	qmi_handle*handle;
	qmi_txn txn;
	uint32_t node;
	uint64_t deadline;
	enum ath12k_qmi_state state;
	int error;
	bool mem_requested,mem_ready,fw_ready;
	struct ath12k_board_id identity;
	struct ath12k_board_data bdf,regdb,trace;
	struct ath12k_mem_chunk m3,aux;
	size_t file_offset,file_chunk;
	uint32_t file_segment;
	struct ath12k_qmi_phy_cap phy;
	qmi_response_type_v01 response;
	struct ath_wlfw_target target;
	struct ath_wlfw_mem_request request;
	struct ath_wlfw_mem_chunk mem[ATH12K_QMI_MAX_MEM_SEG];
};

extern const qmi_elem_info ath12k_qmi_host_cap_ei[];
extern void ath12k_qmi_host_cap_init(struct ath12k_qmi_host_cap*req,const struct ath12k_hw_params*hw);
extern int ath12k_qmi_init(struct ath12k_qmi*qmi,device*dev,const struct ath12k_hw_params*hw,uint32_t node);
extern int ath12k_qmi_poll(struct ath12k_qmi*qmi,uint64_t now);
extern int ath12k_qmi_boot_step(struct ath12k_qmi*qmi,uint64_t now);
/* The board data or regdb for q->identity, from the layout q->firmware chose. */
extern int ath12k_qmi_fetch_board(struct ath12k_qmi*qmi,struct ath12k_board_data*bd,bool regdb);
extern int ath12k_qmi_send(struct ath12k_qmi*qmi,unsigned id,size_t len,const qmi_elem_info*ei,
	const void*req,const qmi_elem_info*resp_ei,void*resp);
extern int ath12k_qmi_response_result(struct ath12k_qmi*qmi,const qmi_response_type_v01*resp);
/* DMA may be freed only after the transport has confirmed endpoint reset. */
extern int ath12k_qmi_deinit(struct ath12k_qmi*qmi,bool dma_stopped);
#endif
