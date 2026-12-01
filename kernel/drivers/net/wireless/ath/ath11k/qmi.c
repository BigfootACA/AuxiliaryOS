/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include"qmi.h"

#define E(_type,_size,_tlv,_s,_f) \
	{_type,1,_size,NO_ARRAY,_tlv,offsetof(struct _s,_f),NULL}
#define U8(_tlv,_s,_f) E(QMI_UNSIGNED_1_BYTE,1,_tlv,_s,_f)
#define U32(_tlv,_s,_f) E(QMI_UNSIGNED_4_BYTE,4,_tlv,_s,_f)
#define OPT(_tlv,_s,_f) E(QMI_OPT_FLAG,1,_tlv,_s,_f)
#define END {.data_type=QMI_EOTI}

struct ind_request{uint32_t client;uint8_t fw,init,cal,mem_valid,request,ready;};
struct host_request{uint32_t clients;uint8_t bdf,m3_valid,m3,cache,cal,mode,clock_valid,clock;};
struct image_request{uint64_t address;uint32_t size;};

static const qmi_elem_info ind_ei[]={
	U8(0x10,ind_request,fw),U32(0x15,ind_request,client),
	OPT(0x16,ind_request,mem_valid),U8(0x16,ind_request,request),
	OPT(0x17,ind_request,mem_valid),U8(0x17,ind_request,ready),
	U8(0x18,ind_request,init),U8(0x1b,ind_request,cal),END,
};

static const qmi_elem_info host_ei[]={
	U32(0x10,host_request,clients),OPT(0x13,host_request,clock_valid),U8(0x13,host_request,clock),
	U8(0x14,host_request,bdf),OPT(0x16,host_request,m3_valid),U8(0x16,host_request,m3),
	OPT(0x17,host_request,m3_valid),U8(0x17,host_request,cache),
	U8(0x1a,host_request,cal),U8(0x1c,host_request,mode),END,
};

static const qmi_elem_info image_ei[]={
	E(QMI_UNSIGNED_8_BYTE,8,1,image_request,address),U32(2,image_request,size),END,
};

static void indication(void*priv,unsigned id,const void*data,size_t len){
	struct ath11k_qmi*q=priv;
	if(q->error)return;
	if(id==0x35){
		if(q->hw->fixed_memory||q->mem_requested||q->state>ATH11K_QMI_REQUEST_MEM){q->error=EPROTO;return;}
		q->error=qmi_decode_message(data,len,ath_wlfw_request_mem_ei,&q->request);
		if(!q->error)q->mem_requested=true;
	}else if(id==0x37){
		if(len!=sizeof(qmi_header)||!q->mem_requested)q->error=EPROTO;
		else q->mem_ready=true;
	}else if(id==0x21||id==0x38){
		if(len!=sizeof(qmi_header))q->error=EBADMSG;
		else q->fw_ready=true;
	}
}

int ath11k_qmi_init(struct ath11k_qmi*q,device*dev,const ath11k_hw_params*hw,uint32_t node){
	char*variant;
	int r;
	if(!q||!dev||!hw)return EINVAL;
	*q=(struct ath11k_qmi){.dev=dev,.hw=hw,.node=node,.deadline=timer_read_milliseconds()+ATH_WLFW_TIMEOUT};
	if(dev->of.fdt){
		q->directory=of_read_string(&dev->of,"firmware-path",NULL);
		variant=of_read_string(&dev->of,"qcom,ath11k-calibration-variant",NULL);
		if(variant){
			r=strlen(variant)>=sizeof(q->variant)?E2BIG:0;
			if(!r)strlcpy(q->variant,variant,sizeof(q->variant));
			free(variant);
			if(r){free(q->directory);q->directory=NULL;return r;}
		}
	}
	r=qmi_handle_init(&q->handle,8192,indication,q);
	if(r){free(q->directory);q->directory=NULL;}
	return r;
}

int ath11k_qmi_deinit(struct ath11k_qmi*q,bool stopped){
	int r;
	if(!q)return EINVAL;
	for(unsigned i=0;i<ATH_WLFW_MAX_MEM;i++)if(q->mem[i].vaddr&&!stopped)return EBUSY;
	if(q->m3.vaddr&&!stopped)return EBUSY;
	qmi_handle_release(q->handle),q->handle=NULL;
	if(q->dev){
		if((r=ath_wlfw_mem_free(q->dev,q->mem,ATH_WLFW_MAX_MEM,stopped)))return r;
		if((r=ath_wlfw_mem_free(q->dev,&q->m3,1,stopped)))return r;
	}
	ath_board_release(&q->board),ath_board_release(&q->regdb);
	free(q->directory),q->directory=NULL;
	return 0;
}

static int send(struct ath11k_qmi*q,unsigned id,size_t len,const qmi_elem_info*ei,const void*req){
	q->response=(qmi_response_type_v01){0};
	return ath_wlfw_send(q->handle,&q->txn,id,len,ei,req,ath_wlfw_response_ei,&q->response);
}

static int send_cap(struct ath11k_qmi*q){
	q->state=ATH11K_QMI_CAP;
	return ath_wlfw_send(q->handle,&q->txn,0x24,0,NULL,NULL,ath_wlfw_target_ei,&q->target);
}

static int fetch(struct ath11k_qmi*q,bool regdb){
	char name[256];
	const char*bus=q->hw->fixed_memory?"ahb":"pci";
	const char*dir=q->directory?:q->hw->firmware_directory;
	struct ath_board_data*bd=regdb?&q->regdb:&q->board;
	int r;
	for(unsigned i=0;i<3;i++){
		if(i==2&&regdb)snprintf(name,sizeof(name),"bus=%s",bus);
		else if(q->device)snprintf(name,sizeof(name),
			"bus=%s,vendor=%04x,device=%04x,subsystem-vendor=%04x,subsystem-device=%04x,qmi-chip-id=%u,qmi-board-id=%u%s%s",
			bus,q->vendor,q->device,q->subvendor,q->subdevice,q->target.chip.id,q->target.board,
			!i&&q->variant[0]?",variant=":"",!i?q->variant:"");
		else snprintf(name,sizeof(name),"bus=%s,qmi-chip-id=%u,qmi-board-id=%u%s%s",bus,
			q->target.chip.id,q->target.board,!i&&q->variant[0]?",variant=":"",!i?q->variant:"");
		r=ath_board_fetch(bd,q->dev,dir,"QCA-ATH11K-BOARD",name,i==2?(regdb?"regdb.bin":"board.bin"):NULL,regdb);
		if(!r||!firmware_missing(r))return r;
	}
	return ENOENT;
}

static int send_file(struct ath11k_qmi*q){
	struct ath_board_data*bd=q->state==ATH11K_QMI_REGDB?&q->regdb:&q->board;
	uint8_t type=q->state==ATH11K_QMI_REGDB?4:bd->size>=4&&!memcmp(bd->data,"\177ELF",4)?1:0;
	return ath_wlfw_download(q->handle,&q->txn,&q->response,bd->data,bd->size,
		q->offset,q->segment,q->target.board,type,false,&q->sent);
}

static int send_m3(struct ath11k_qmi*q){
	const firmware*fw=NULL;
	struct image_request req;
	int r=request_firmware_in(&fw,q->directory?:q->hw->firmware_directory,"m3.bin",q->dev);
	if(r)return r;
	if(!fw->size||fw->size>16U*1024*1024||fw->size>dma_max_coherent_size(q->dev)){r=EFBIG;goto out;}
	q->m3.size=fw->size;
	if(!(q->m3.vaddr=dma_alloc_coherent(q->dev,fw->size,&q->m3.paddr))){r=ENOMEM;goto out;}
	memcpy(q->m3.vaddr,fw->data,fw->size);
	__sync_synchronize();
	req=(struct image_request){.address=q->m3.paddr,.size=fw->size};
	r=send(q,0x3c,18,image_ei,&req);
out:
	release_firmware(fw);
	return r;
}

int ath11k_qmi_poll(struct ath11k_qmi*q,uint64_t now){
	int r;
	if(!q||!q->handle)return EINVAL;
	if(q->error)return q->error;
	if(q->state==ATH11K_QMI_SERVICE){
		r=qmi_connect_service(q->handle,0x45,1,q->hw->qmi_instance,q->node);
		if(r==ENOENT&&now<q->deadline)return EAGAIN;
		if(r){if(r==ENOENT)r=ETIMEDOUT;goto fail;}
		struct ind_request req={.client=0x4b4e454c,.fw=1,.init=1,.cal=1,
			.mem_valid=!q->hw->fixed_memory,.request=1,.ready=1};
		r=send(q,0x20,42,ind_ei,&req);
		q->state=ATH11K_QMI_IND;
		if(r)goto fail;
		return EAGAIN;
	}
	if((r=qmi_handle_poll(q->handle,now)))goto fail;
	if(q->error){r=q->error;goto fail;}
	if(q->state==ATH11K_QMI_FW_READY)return 0;
	if(q->state==ATH11K_QMI_FETCH){
		if((r=fetch(q,false)))goto fail;
		q->state=ATH11K_QMI_BOARD;
		if(q->hw->regdb){
			r=fetch(q,true);
			if(!r)q->state=ATH11K_QMI_REGDB;
			else if(!firmware_missing(r))goto fail;
		}
		r=send_file(q);
		if(r)goto fail;
		return EAGAIN;
	}
	if(q->state==ATH11K_QMI_WAIT_READY){
		if(!q->fw_ready){if(now>=q->deadline){r=ETIMEDOUT;goto fail;}return EAGAIN;}
		q->state=ATH11K_QMI_FW_READY;
		dev_debug(q->dev,"ath11k WLFW FW_READY chip 0x%x board 0x%x soc 0x%x",
			q->target.chip.id,q->target.board,q->target.soc);
		return 0;
	}
	if(q->state!=ATH11K_QMI_REQUEST_MEM&&q->state!=ATH11K_QMI_MEM_READY){
		r=ath_wlfw_result(&q->txn,q->state==ATH11K_QMI_CAP?&q->target.resp:&q->response);
		if(r==EAGAIN)return r;
		if(r)goto fail;
	}
	switch(q->state){
		case ATH11K_QMI_IND:{
			struct host_request req={.clients=1,.bdf=1,.m3_valid=q->hw->m3,.m3=1,.cache=1,
				.clock_valid=q->hw->internal_clock,.clock=3};
			r=send(q,0x34,128,host_ei,&req),q->state=ATH11K_QMI_HOST;
			break;
		}
		case ATH11K_QMI_HOST:
			if(q->hw->fixed_memory){r=send_cap(q);break;}
			q->state=ATH11K_QMI_REQUEST_MEM,q->deadline=now+ATH_WLFW_TIMEOUT;
			break;
		case ATH11K_QMI_REQUEST_MEM:
			if(!q->mem_requested){if(now>=q->deadline){r=ETIMEDOUT;break;}return EAGAIN;}
			r=ath_wlfw_mem_respond(q->dev,q->handle,&q->txn,&q->response,&q->request,q->mem);
			q->state=ATH11K_QMI_RESPOND_MEM;
			break;
		case ATH11K_QMI_RESPOND_MEM:
			q->state=ATH11K_QMI_MEM_READY,q->deadline=now+ATH_WLFW_TIMEOUT;
			break;
		case ATH11K_QMI_MEM_READY:
			if(!q->mem_ready){if(now>=q->deadline){r=ETIMEDOUT;break;}return EAGAIN;}
			r=send_cap(q);
			break;
		case ATH11K_QMI_CAP:
			if(!q->target.board_valid)q->target.board=0xff;
			q->state=ATH11K_QMI_FETCH;
			break;
		case ATH11K_QMI_REGDB:
		case ATH11K_QMI_BOARD:{
			struct ath_board_data*bd=q->state==ATH11K_QMI_REGDB?&q->regdb:&q->board;
			q->offset+=q->sent,q->segment++;
			if(q->offset<bd->size){r=send_file(q);break;}
			ath_board_release(bd),q->offset=q->sent=q->segment=0;
			if(q->state==ATH11K_QMI_REGDB){q->state=ATH11K_QMI_BOARD;r=send_file(q);break;}
			if(q->hw->m3){q->state=ATH11K_QMI_M3;r=send_m3(q);break;}
			q->state=ATH11K_QMI_WAIT_READY,q->deadline=now+ATH_WLFW_TIMEOUT;
			break;
		}
		case ATH11K_QMI_M3:
			q->state=ATH11K_QMI_WAIT_READY,q->deadline=now+ATH_WLFW_TIMEOUT;
			break;
		default:r=EPROTO;break;
	}
	if(!r)return EAGAIN;
fail:
	q->error=r,q->state=ATH11K_QMI_FAILED;
	qmi_txn_cancel(&q->txn);
	return r;
}
