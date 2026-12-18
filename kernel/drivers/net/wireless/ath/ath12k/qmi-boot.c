/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include"qmi.h"

#define E(_type,_count,_size,_array,_tlv,_struct,_field) \
	{_type,_count,_size,_array,_tlv,offsetof(struct _struct,_field),NULL}
#define U8(_tlv,_s,_f) E(QMI_UNSIGNED_1_BYTE,1,1,NO_ARRAY,_tlv,_s,_f)
#define U32(_tlv,_s,_f) E(QMI_UNSIGNED_4_BYTE,1,4,NO_ARRAY,_tlv,_s,_f)
#define END {.data_type=QMI_EOTI}
#define ATH12K_BDF_CHUNK 6144U

struct ath12k_bdf_request{
	uint8_t valid;
	uint32_t file_id,total_size,segment,data_len;
	uint8_t data[ATH12K_BDF_CHUNK],end,type;
};

struct ath12k_image_info{
	uint64_t address;
	uint32_t size;
};

static const qmi_elem_info response_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},END,
};

static const qmi_elem_info bdf_ei[]={
	U8(1,ath12k_bdf_request,valid),U32(0x10,ath12k_bdf_request,file_id),
	U32(0x11,ath12k_bdf_request,total_size),U32(0x12,ath12k_bdf_request,segment),
	E(QMI_DATA_LEN,1,2,NO_ARRAY,0x13,ath12k_bdf_request,data_len),
	E(QMI_UNSIGNED_1_BYTE,ATH12K_BDF_CHUNK,1,VAR_LEN_ARRAY,0x13,ath12k_bdf_request,data),
	U8(0x14,ath12k_bdf_request,end),U8(0x15,ath12k_bdf_request,type),END,
};

static const qmi_elem_info image_ei[]={
	E(QMI_UNSIGNED_8_BYTE,1,8,NO_ARRAY,1,ath12k_image_info,address),
	U32(2,ath12k_image_info,size),END,
};

static const qmi_elem_info trace_ei[]={
	U32(0x10,ath12k_bdf_request,total_size),U32(0x11,ath12k_bdf_request,segment),
	E(QMI_DATA_LEN,1,2,NO_ARRAY,0x12,ath12k_bdf_request,data_len),
	E(QMI_UNSIGNED_1_BYTE,ATH12K_BDF_CHUNK,1,VAR_LEN_ARRAY,0x12,ath12k_bdf_request,data),
	U8(0x13,ath12k_bdf_request,end),END,
};

static struct ath12k_board_data*current_file(struct ath12k_qmi*q){
	return q->state==ATH12K_QMI_QDSS?&q->trace:q->state==ATH12K_QMI_REGDB?&q->regdb:&q->bdf;
}

static int send_chunk(struct ath12k_qmi*q){
	struct ath12k_board_data*bd=current_file(q);
	struct ath12k_bdf_request*req;
	size_t left=bd->size-q->file_offset;
	int r;
	if(!left||left>UINT32_MAX)return EBADMSG;
	if(!(req=zalloc(sizeof(*req))))return ENOMEM;
	q->file_chunk=MIN(left,ATH12K_BDF_CHUNK);
	*req=(struct ath12k_bdf_request){.valid=1,.file_id=q->target.board,.total_size=left,
		.segment=q->file_segment,.data_len=q->file_chunk,.end=left==q->file_chunk,
		.type=q->state==ATH12K_QMI_REGDB?4:bd->size>=4&&!memcmp(bd->data,"\177ELF",4)?1:0};
	memcpy(req->data,bd->data+q->file_offset,q->file_chunk);
	r=ath12k_qmi_send(q,q->state==ATH12K_QMI_QDSS?0x44:0x25,6200,
		q->state==ATH12K_QMI_QDSS?trace_ei:bdf_ei,req,response_ei,&q->response);
	free(req);
	return r;
}

static int send_image(struct ath12k_qmi*q,bool aux){
	const firmware*fw=NULL;
	struct ath12k_mem_chunk*m=aux?&q->aux:&q->m3;
	struct ath12k_image_info req;
	int r=q->firmware?ath12k_fw_load(q->firmware,aux?ATH12K_FW_AUX:ATH12K_FW_M3,0,0,&fw):
		ath12k_firmware_request(&fw,q->dev,q->hw,aux?"aux_ucode.bin":"m3.bin");
	if(r)return r;
	if(!fw->size||fw->size>16U*1024*1024||fw->size>dma_max_coherent_size(q->dev)){
		r=EFBIG;
		goto out;
	}
	m->size=fw->size;
	m->vaddr=dma_alloc_coherent(q->dev,m->size,&m->paddr);
	if(!m->vaddr){r=ENOMEM;goto out;}
	memcpy(m->vaddr,fw->data,m->size);
	__sync_synchronize();
	req=(struct ath12k_image_info){.address=m->paddr,.size=m->size};
	r=ath12k_qmi_send(q,aux?0x5a:0x3c,18,image_ei,&req,response_ei,&q->response);
out:
	release_firmware(fw);
	return r;
}

static int fetch_cnss(struct ath12k_qmi*q,struct ath12k_board_data*bd,bool regdb){
	const char*base;
	int r=ath12k_fw_load(q->firmware,regdb?ATH12K_FW_REGDB:ATH12K_FW_BDF,
		q->identity.chip,q->identity.board,&bd->fw);
	if(r)return r;
	bd->data=bd->fw->data,bd->size=bd->fw->size;
	base=bd->fw->name?strrchr(bd->fw->name,'/'):NULL;
	strlcpy(bd->source,base?base+1:bd->fw->name?:"(unnamed)",sizeof(bd->source));
	return 0;
}

/*
 * The Linux layout selects as ath12k_core_fetch_bdf does. The CNSS layout
 * names its board data by QMI board ID (bdwlan.*); only a board that declares
 * a calibration variant, as Linux reads it, gets its board-2.bin entry first.
 */
int ath12k_qmi_fetch_board(struct ath12k_qmi*q,struct ath12k_board_data*bd,bool regdb){
	int r;
	if(!q->firmware||q->firmware->layout!=ATH12K_FW_CNSS)
		r=ath12k_board_fetch(bd,q->dev,q->hw,&q->identity,regdb);
	else{
		r=regdb?ENOENT:ath12k_board_fetch_chain(bd,q->dev,q->hw,&q->identity,false,ATH12K_BOARD_VARIANT);
		if(r)r=fetch_cnss(q,bd,regdb);
	}
	if(r)return r;
	if(!bd->size||bd->size>UINT32_MAX)return EFBIG;
	if(!regdb&&(bd->size<4||memcmp(bd->data,"\177ELF",4))&&q->firmware&&q->firmware->layout==ATH12K_FW_CNSS)
		return EBADMSG;
	dev_debug(q->dev,"ath12k %s data: %s (%zu bytes)",regdb?"regdb":"board",bd->source,bd->size);
	return 0;
}

int ath12k_qmi_boot_step(struct ath12k_qmi*q,uint64_t now){
	int r;
	if(q->state==ATH12K_QMI_FW_READY)return 0;
	if(q->state==ATH12K_QMI_WAIT_READY){
		if(!q->fw_ready)return now>=q->deadline?ETIMEDOUT:EAGAIN;
		q->state=ATH12K_QMI_FW_READY;
		dev_debug(q->dev,"ath12k WLFW FW_READY, chip 0x%x board 0x%x soc 0x%x",
			q->target.chip.id,q->target.board,q->target.soc);
		return 0;
	}
	if(q->state==ATH12K_QMI_CAP_READY){
		q->identity.chip=q->target.chip.id,q->identity.board=q->target.board;
		if((r=ath12k_qmi_fetch_board(q,&q->bdf,false)))return r;
		if((r=ath12k_qmi_fetch_board(q,&q->regdb,true)))return r;
		q->state=ATH12K_QMI_REGDB;
		r=send_chunk(q);
		return r?:EAGAIN;
	}
	if((r=qmi_txn_result(&q->txn)))return r;
	if((r=ath12k_qmi_response_result(q,&q->response)))return r;
	if(q->state==ATH12K_QMI_REGDB||q->state==ATH12K_QMI_BDF||q->state==ATH12K_QMI_QDSS){
		struct ath12k_board_data*bd=current_file(q);
		q->file_offset+=q->file_chunk;
		q->file_segment++;
		if(q->file_offset<bd->size)return send_chunk(q)?:EAGAIN;
		dev_debug(q->dev,"ath12k WLFW %s download complete (%zu bytes)",
			q->state==ATH12K_QMI_QDSS?"QDSS":q->state==ATH12K_QMI_REGDB?"regdb":"board",bd->size);
		release_firmware(bd->fw),*bd=(struct ath12k_board_data){0};
		q->file_offset=q->file_chunk=q->file_segment=0;
		if(q->state==ATH12K_QMI_REGDB){q->state=ATH12K_QMI_BDF;return send_chunk(q)?:EAGAIN;}
		if(q->state==ATH12K_QMI_QDSS)goto wait_ready;
		q->state=ATH12K_QMI_M3;
		return send_image(q,false)?:EAGAIN;
	}
	if(q->state==ATH12K_QMI_M3){
		dev_debug(q->dev,"ath12k WLFW M3 accepted (%zu bytes)",q->m3.size);
		if(q->hw->download_aux_ucode){q->state=ATH12K_QMI_AUX;return send_image(q,true)?:EAGAIN;}
	}else if(q->state==ATH12K_QMI_AUX)
		dev_debug(q->dev,"ath12k WLFW AUX firmware accepted (%zu bytes)",q->aux.size);
	else return EPROTO;
	if(!(q->hw->cnss_features&BIT(3))){
		r=q->firmware?ath12k_fw_load(q->firmware,ATH12K_FW_QDSS,0,0,&q->trace.fw):
			ath12k_firmware_request(&q->trace.fw,q->dev,q->hw,"qdss.cfg");
		if(r)return r;
		q->trace.data=q->trace.fw->data,q->trace.size=q->trace.fw->size;
		if(!q->trace.size||q->trace.size>256U*1024)return EFBIG;
		q->state=ATH12K_QMI_QDSS;
		return send_chunk(q)?:EAGAIN;
	}
wait_ready:
	q->state=ATH12K_QMI_WAIT_READY;
	q->deadline=now+ATH12K_QMI_TIMEOUT_MS;
	return EAGAIN;
}
