/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"wlfw.h"

#define E(_type,_count,_size,_array,_tlv,_s,_f) \
	{_type,_count,_size,_array,_tlv,offsetof(struct _s,_f),NULL}
#define U8(_tlv,_s,_f) E(QMI_UNSIGNED_1_BYTE,1,1,NO_ARRAY,_tlv,_s,_f)
#define U32(_tlv,_s,_f) E(QMI_UNSIGNED_4_BYTE,1,4,NO_ARRAY,_tlv,_s,_f)
#define OPT(_tlv,_s,_f) E(QMI_OPT_FLAG,1,1,NO_ARRAY,_tlv,_s,_f)
#define END {.data_type=QMI_EOTI}

const qmi_elem_info ath_wlfw_response_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},END,
};

static const qmi_elem_info version_ei[]={
	U32(0,ath_wlfw_target,version.number),
	E(QMI_STRING,33,1,NO_ARRAY,0,ath_wlfw_target,version.timestamp),END,
};

const qmi_elem_info ath_wlfw_target_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},
	OPT(0x10,ath_wlfw_target,chip_valid),
	U32(0x10,ath_wlfw_target,chip.id),U32(0x10,ath_wlfw_target,chip.family),
	OPT(0x11,ath_wlfw_target,board_valid),U32(0x11,ath_wlfw_target,board),
	OPT(0x12,ath_wlfw_target,soc_valid),U32(0x12,ath_wlfw_target,soc),
	OPT(0x13,ath_wlfw_target,version_valid),
	{QMI_STRUCT,1,sizeof(((struct ath_wlfw_target*)0)->version),NO_ARRAY,0x13,
	 offsetof(struct ath_wlfw_target,version),version_ei},
	OPT(0x14,ath_wlfw_target,build_id_valid),
	E(QMI_STRING,129,1,NO_ARRAY,0x14,ath_wlfw_target,build_id),
	OPT(0x1c,ath_wlfw_target,dev_mem_valid),
	{QMI_STRUCT,4,sizeof(((struct ath_wlfw_target*)0)->dev_mem[0]),STATIC_ARRAY,0x1c,
	 offsetof(struct ath_wlfw_target,dev_mem),(const qmi_elem_info[]){
		{QMI_UNSIGNED_8_BYTE,1,8,NO_ARRAY,0,0,NULL},
		{QMI_UNSIGNED_8_BYTE,1,8,NO_ARRAY,0,8,NULL},END,
	 }},END,
};

static const qmi_elem_info bdf_ei[]={
	U8(1,ath_wlfw_bdf,valid),U32(0x10,ath_wlfw_bdf,file_id),
	U32(0x11,ath_wlfw_bdf,total_size),U32(0x12,ath_wlfw_bdf,segment),
	E(QMI_DATA_LEN,1,2,NO_ARRAY,0x13,ath_wlfw_bdf,data_len),
	E(QMI_UNSIGNED_1_BYTE,ATH_WLFW_CHUNK,1,VAR_LEN_ARRAY,0x13,ath_wlfw_bdf,data),
	U8(0x14,ath_wlfw_bdf,end),OPT(0x15,ath_wlfw_bdf,type_valid),U8(0x15,ath_wlfw_bdf,type),END,
};

int ath_wlfw_send(qmi_handle*handle,qmi_txn*txn,unsigned id,size_t len,
	const qmi_elem_info*ei,const void*req,const qmi_elem_info*resp_ei,void*resp){
	int r=qmi_txn_init(handle,txn,resp_ei,resp);
	if(r)return r;
	r=qmi_send_request(handle,txn,id,len,ei,req,ATH_WLFW_TIMEOUT);
	if(r)qmi_txn_cancel(txn);
	return r;
}

int ath_wlfw_result(const qmi_txn*txn,const qmi_response_type_v01*resp){
	int r;
	if(!txn||!resp)return EINVAL;
	if((r=qmi_txn_result(txn)))return r;
	return resp->result||resp->error?EREMOTEIO:0;
}

int ath_wlfw_download(qmi_handle*handle,qmi_txn*txn,qmi_response_type_v01*resp,
	const void*data,size_t size,size_t offset,uint32_t segment,uint32_t file_id,
	uint8_t type,bool fixed_size,size_t*sent){
	struct ath_wlfw_bdf*req;
	size_t left,n;
	int r;
	if(!data||!sent||offset>=size||size>UINT32_MAX)return EINVAL;
	*sent=0;
	if(!(req=zalloc(sizeof(*req))))return ENOMEM;
	left=size-offset,n=MIN(left,ATH_WLFW_CHUNK);
	*req=(struct ath_wlfw_bdf){.valid=1,.file_id=file_id,.total_size=fixed_size?size:left,
		.segment=segment,.data_len=n,.end=n==left,.type_valid=type!=UINT8_MAX,.type=type};
	memcpy(req->data,(const uint8_t*)data+offset,n);
	r=ath_wlfw_send(handle,txn,0x25,6182,bdf_ei,req,ath_wlfw_response_ei,resp);
	if(!r)*sent=n;
	free(req);
	return r;
}
