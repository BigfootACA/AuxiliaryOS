/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH10K_NATIVE_WMI_H
#define ATH10K_NATIVE_WMI_H
#include<kernel/core/skbuff.h>
#include"htc.h"
#include"../common/tlv.h"

#define ATH10K_WMI_MEM_MAX 16U
struct ath10k_wmi_mem_req{uint32_t id,size,flags,units;};
struct ath10k_wmi_service{
	uint32_t build,abi[6],phy,max_frag,chains,ht,vht,mcs;
	uint32_t min_power,max_power,sys,min_packet,max_beacon,n_mem,max_scan,hw_id,hw_info[5];
};
struct ath10k_wmi_memory{
	void*data;
	dma_addr_t dma;
	size_t size;
	uint32_t id;
};
enum ath10k_wmi_state{ATH10K_WMI_SERVICE,ATH10K_WMI_ALLOCATE,ATH10K_WMI_INIT,ATH10K_WMI_WAIT,ATH10K_WMI_READY};
struct ath10k_wmi{
	struct ath10k_htc*htc;
	struct ath10k_wmi_service service;
	uint32_t regulatory[9];
	struct ath10k_wmi_mem_req request[ATH10K_WMI_MEM_MAX];
	struct ath10k_wmi_memory mem[ATH10K_WMI_MEM_MAX];
	unsigned n_request;
	uint8_t address[6];
	uint64_t deadline;
	enum ath10k_wmi_state state;
	struct sk_buff_head tx;
	void*priv;
	void(*event)(void*priv,unsigned id,const void*data,size_t len);
	int error;
	bool full_reorder,management_wmi;
};

extern void ath10k_wmi_init(struct ath10k_wmi*w,struct ath10k_htc*h,uint64_t now);
extern void ath10k_wmi_receive(struct ath10k_wmi*w,const void*data,size_t len);
extern int ath10k_wmi_poll(struct ath10k_wmi*w,uint64_t now);
extern int ath10k_wmi_free(struct ath10k_wmi*w,bool stopped);
extern int ath10k_wmi_command(struct ath10k_wmi*w,unsigned id,const void*data,size_t len);
#endif
