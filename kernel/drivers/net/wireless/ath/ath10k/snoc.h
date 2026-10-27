/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH10K_SNOC_H
#define ATH10K_SNOC_H
#include<kernel/core/driver.h>
#include"../common/wlfw.h"
#include"../common/firmware.h"
#include<kernel/soc/dma.h>

typedef enum ath10k_snoc_state{
	ATH10K_SNOC_OFF,ATH10K_SNOC_SERVICE,ATH10K_SNOC_IND,
	ATH10K_SNOC_HOST_CAP,ATH10K_SNOC_MSA_INFO,ATH10K_SNOC_MSA_PERM,
	ATH10K_SNOC_MSA_READY,ATH10K_SNOC_CAP,ATH10K_SNOC_WAIT_MSA,
	ATH10K_SNOC_BOARD,ATH10K_SNOC_CAL,ATH10K_SNOC_WAIT_FW,
	ATH10K_SNOC_FW_READY,ATH10K_SNOC_WLAN_CFG,ATH10K_SNOC_WLAN_MODE,ATH10K_SNOC_FAILED,
}ath10k_snoc_state;

struct ath10k_msa_region{
	uint64_t address;
	uint32_t size;
	uint8_t secure;
};

struct ath10k_msa_response{
	qmi_response_type_v01 resp;
	uint32_t count;
	struct ath10k_msa_region region[2];
};

struct ath10k_ind_response{
	qmi_response_type_v01 resp;
	uint8_t status_valid;
	uint64_t status;
};

typedef struct ath10k_snoc{
	device*dev;
	qmi_handle*qmi;
	qmi_txn txn;
	qmi_response_type_v01 response;
	struct ath10k_ind_response ind;
	struct ath10k_msa_response msa;
	struct ath_wlfw_target target;
	struct ath_board_data board;
	uint64_t msa_address,deadline,permissions[2];
	uint32_t msa_size,node,instance,segment;
	void*msa_cpu;
	dma_addr_t msa_dma;
	size_t offset,sent;
	ath10k_snoc_state state;
	bool fw_ready,msa_ready,fixed_perm,no_msa_ind,skip_host_cap,host_cap_8bit;
	bool already_ready;
	bool stopped;
	bool wlan_enabled,wlan_requested;
	bool msa_sent;
	char*variant,*board_name,*fw_directory;
	int error;
}ath10k_snoc;

extern int ath10k_msa_validate(const struct ath10k_msa_response*resp,uint64_t base,uint32_t size);
extern int ath10k_snoc_init(ath10k_snoc*snoc,device*dev,uint32_t node,uint32_t instance);
extern int ath10k_snoc_poll(ath10k_snoc*snoc,uint64_t now);
extern int ath10k_snoc_shutdown(ath10k_snoc*snoc);
extern int ath10k_snoc_enable(ath10k_snoc*snoc);
extern int ath10k_snoc_configure(ath10k_snoc*snoc);
extern int ath10k_snoc_deinit(ath10k_snoc*snoc);
#endif
