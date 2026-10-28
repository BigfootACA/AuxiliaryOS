/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH_WLFW_MEMORY_H
#define ATH_WLFW_MEMORY_H
#include<kernel/soc/dma.h>
#include"wlfw.h"

#define ATH_WLFW_MAX_MEM 52U
#define ATH_WLFW_MEM_LPASS_SHARED 11U

struct ath_wlfw_mem_cfg{
	uint64_t offset;
	uint32_t size;
	uint8_t secure;
};

struct ath_wlfw_mem_seg{
	uint32_t size,type,n_cfg;
	struct ath_wlfw_mem_cfg cfg[2];
};

struct ath_wlfw_mem_request{
	uint32_t n_seg;
	struct ath_wlfw_mem_seg seg[ATH_WLFW_MAX_MEM];
};

struct ath_wlfw_mem_chunk{
	void*vaddr;
	dma_addr_t paddr;
	size_t size;
	uint32_t type;
};

struct ath_wlfw_mem_ops{
	void*(*alloc)(device*dev,size_t size,dma_addr_t*paddr);
	int(*free)(device*dev,size_t size,void*vaddr,dma_addr_t paddr);
	int(*cleanup)(device*dev);
	int(*send)(qmi_handle*handle,qmi_txn*txn,unsigned id,size_t len,
		const qmi_elem_info*ei,const void*req,const qmi_elem_info*resp_ei,void*resp);
};

extern const qmi_elem_info ath_wlfw_request_mem_ei[];
extern int ath_wlfw_mem_validate(const struct ath_wlfw_mem_request*req,size_t max_size);
/* Allocation failure rolls back; sent chunks remain reserved until stopped. */
extern int ath_wlfw_mem_respond(device*dev,qmi_handle*handle,qmi_txn*txn,
	qmi_response_type_v01*resp,const struct ath_wlfw_mem_request*req,struct ath_wlfw_mem_chunk*mem);
extern int ath_wlfw_mem_respond_ops(device*dev,qmi_handle*handle,qmi_txn*txn,
	qmi_response_type_v01*resp,const struct ath_wlfw_mem_request*req,struct ath_wlfw_mem_chunk*mem,
	const struct ath_wlfw_mem_ops*ops);
/* stopped must be true only after firmware can no longer access the chunks. */
extern int ath_wlfw_mem_free(device*dev,struct ath_wlfw_mem_chunk*mem,size_t count,bool stopped);
#endif
