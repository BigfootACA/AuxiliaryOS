/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH_WLFW_H
#define ATH_WLFW_H
#include<kernel/soc/qcom/qmi.h>

#define ATH_WLFW_TIMEOUT 10000U
#define ATH_WLFW_CHUNK 6144U

struct ath_wlfw_target{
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
	uint8_t dev_mem_valid;
	struct{uint64_t start,size;}dev_mem[4];
};

struct ath_wlfw_bdf{
	uint8_t valid;
	uint32_t file_id,total_size,segment,data_len;
	uint8_t data[ATH_WLFW_CHUNK],end,type_valid,type;
};

extern const qmi_elem_info ath_wlfw_response_ei[],ath_wlfw_target_ei[];
/* req and resp must remain stable until completion or cancellation. */
extern int ath_wlfw_send(qmi_handle*handle,qmi_txn*txn,unsigned id,size_t len,
	const qmi_elem_info*ei,const void*req,const qmi_elem_info*resp_ei,void*resp);
extern int ath_wlfw_result(const qmi_txn*txn,const qmi_response_type_v01*resp);
/* data is copied before dispatch; resp remains stable until cancellation. */
extern int ath_wlfw_download(qmi_handle*handle,qmi_txn*txn,qmi_response_type_v01*resp,
	const void*data,size_t size,size_t offset,uint32_t segment,uint32_t file_id,
	uint8_t type,bool fixed_size,size_t*sent);
#endif
