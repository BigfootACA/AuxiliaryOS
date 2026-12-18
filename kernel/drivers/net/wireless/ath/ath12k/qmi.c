/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include"qmi.h"

#define EI(_type,_size,_tlv,_struct,_member) \
	{_type,1,_size,NO_ARRAY,_tlv,offsetof(struct _struct,_member),NULL}
#define U8(_tlv,_struct,_member) EI(QMI_UNSIGNED_1_BYTE,1,_tlv,_struct,_member)
#define U32(_tlv,_struct,_member) EI(QMI_UNSIGNED_4_BYTE,4,_tlv,_struct,_member)
#define U64(_tlv,_struct,_member) EI(QMI_UNSIGNED_8_BYTE,8,_tlv,_struct,_member)
#define OPT(_tlv,_struct,_member) EI(QMI_OPT_FLAG,1,_tlv,_struct,_member)
#define END {.data_type=QMI_EOTI}
#define RESPONSE(_struct) \
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,offsetof(struct _struct,resp),qmi_response_type_v01_ei}

#define response_ei ath_wlfw_response_ei
#define target_ei ath_wlfw_target_ei

static const qmi_elem_info phy_ei[]={
	RESPONSE(ath12k_qmi_phy_cap),
	OPT(0x10,ath12k_qmi_phy_cap,num_phy_valid),U8(0x10,ath12k_qmi_phy_cap,num_phy),
	OPT(0x11,ath12k_qmi_phy_cap,board_id_valid),U32(0x11,ath12k_qmi_phy_cap,board_id),END,
};

static const qmi_elem_info ind_ei[]={
	U8(0x10,ath12k_qmi_ind_register,fw_ready),U32(0x15,ath12k_qmi_ind_register,client_id),
	U8(0x16,ath12k_qmi_ind_register,request_mem),U8(0x17,ath12k_qmi_ind_register,mem_ready),
	U8(0x18,ath12k_qmi_ind_register,init_done),U8(0x1b,ath12k_qmi_ind_register,cal_done),END,
};

const qmi_elem_info ath12k_qmi_host_cap_ei[]={
	U32(0x10,ath12k_qmi_host_cap,num_clients),
	OPT(0x13,ath12k_qmi_host_cap,nm_modem_valid),U8(0x13,ath12k_qmi_host_cap,nm_modem),
	U8(0x14,ath12k_qmi_host_cap,bdf_support),U8(0x16,ath12k_qmi_host_cap,m3_support),
	U8(0x17,ath12k_qmi_host_cap,m3_cache),U8(0x1a,ath12k_qmi_host_cap,cal_done),
	U8(0x1c,ath12k_qmi_host_cap,mem_mode),U64(0x27,ath12k_qmi_host_cap,features),END,
};

void ath12k_qmi_host_cap_init(struct ath12k_qmi_host_cap*req,const struct ath12k_hw_params*hw){
	*req=(struct ath12k_qmi_host_cap){
		.num_clients=1,.bdf_support=1,.m3_support=1,.m3_cache=1,.features=hw->cnss_features,
	};
	/* Linux ath12k_qmi_host_cap_send() keys all three bits on internal_sleep_clock. */
	if(hw->internal_sleep_clock){
		req->nm_modem_valid=1;
		req->nm_modem=ATH12K_QMI_NM_MODEM_HOST_CSTATE|
			ATH12K_QMI_NM_MODEM_SLEEP_CLOCK_INTERNAL|ATH12K_QMI_NM_MODEM_PCIE_GLOBAL_RESET;
	}
}

struct ath12k_qmi_init_done{
	uint8_t offset_valid,length_valid,features_valid;
	uint32_t offset;
	uint16_t length;
	uint64_t features;
};

static const qmi_elem_info init_done_ei[]={
	OPT(0x10,ath12k_qmi_init_done,offset_valid),U32(0x10,ath12k_qmi_init_done,offset),
	OPT(0x11,ath12k_qmi_init_done,length_valid),
	EI(QMI_UNSIGNED_2_BYTE,2,0x11,ath12k_qmi_init_done,length),
	OPT(0x12,ath12k_qmi_init_done,features_valid),U64(0x12,ath12k_qmi_init_done,features),END,
};

static void ath12k_qmi_indication(void*priv,unsigned id,const void*data,size_t len){
	struct ath12k_qmi*qmi=priv;
	if(qmi->error)return;
	if(id==0x35){
		if(qmi->mem_requested){qmi->error=EPROTO;return;}
		qmi->error=qmi_decode_message(data,len,ath_wlfw_request_mem_ei,&qmi->request);
		if(!qmi->error)qmi->mem_requested=true;
	}else if(id==0x37){
		if(len!=sizeof(qmi_header)||!qmi->mem_requested)qmi->error=EPROTO;
		else qmi->mem_ready=true;
	}else if(id==0x38){
		struct ath12k_qmi_init_done ready={0};
		qmi->error=qmi_decode_message(data,len,init_done_ei,&ready);
		if(!qmi->error)qmi->fw_ready=true;
	}
}

int ath12k_qmi_init(struct ath12k_qmi*qmi,device*dev,const struct ath12k_hw_params*hw,uint32_t node){
	int r;
	if(!qmi||!dev||!hw)return EINVAL;
	*qmi=(struct ath12k_qmi){.dev=dev,.hw=hw,.node=node,.state=ATH12K_QMI_SERVICE};
	if((r=qmi_handle_init(&qmi->handle,8192,ath12k_qmi_indication,qmi)))return r;
	qmi->deadline=timer_read_milliseconds()+ATH12K_QMI_TIMEOUT_MS;
	return 0;
}

int ath12k_qmi_deinit(struct ath12k_qmi*qmi,bool dma_stopped){
	int r;
	if(!qmi)return EINVAL;
	if((qmi->m3.vaddr||qmi->aux.vaddr)&&!dma_stopped)return EBUSY;
	for(unsigned i=0;i<ATH12K_QMI_MAX_MEM_SEG;i++)
		if(qmi->mem[i].vaddr&&!dma_stopped)return EBUSY;
	qmi_handle_release(qmi->handle);
	qmi->handle=NULL;
	release_firmware(qmi->bdf.fw),qmi->bdf=(struct ath12k_board_data){0};
	release_firmware(qmi->regdb.fw),qmi->regdb=(struct ath12k_board_data){0};
	release_firmware(qmi->trace.fw),qmi->trace=(struct ath12k_board_data){0};
	struct ath12k_mem_chunk*images[]={&qmi->m3,&qmi->aux};
	for(unsigned i=0;i<ARRAY_SIZE(images);i++){
		struct ath12k_mem_chunk*m=images[i];
		if(!m->vaddr)continue;
		if((r=dma_free_coherent_checked(qmi->dev,m->size,m->vaddr,m->paddr)))return r;
		*m=(struct ath12k_mem_chunk){0};
	}
	return ath_wlfw_mem_free(qmi->dev,qmi->mem,ATH12K_QMI_MAX_MEM_SEG,dma_stopped);
}

int ath12k_qmi_send(struct ath12k_qmi*qmi,unsigned id,size_t len,const qmi_elem_info*ei,
	const void*req,const qmi_elem_info*resp_ei,void*resp){
	return ath_wlfw_send(qmi->handle,&qmi->txn,id,len,ei,req,resp_ei,resp);
}

int ath12k_qmi_response_result(struct ath12k_qmi*qmi,const qmi_response_type_v01*resp){
	if(!resp->result&&!resp->error)return 0;
	dev_debug(qmi->dev,"ath12k WLFW request 0x%04x result %u error %u (state %u)",
		qmi->txn.msg_id,resp->result,resp->error,qmi->state);
	return EREMOTEIO;
}

static int ath12k_qmi_respond_mem(struct ath12k_qmi*qmi){
	int r=ath_wlfw_mem_respond(qmi->dev,qmi->handle,&qmi->txn,&qmi->response,&qmi->request,qmi->mem);
	for(unsigned i=0;i<MIN(qmi->request.n_seg,8U);i++){
		const struct ath_wlfw_mem_seg*s=&qmi->request.seg[i];
		dev_debug(qmi->dev,"ath12k WLFW memory %u type %u size %#x configurations %u: %s, address %s",
			i,s->type,s->size,s->n_cfg,r?strerror(r):"sent",qmi->mem[i].paddr?"non-zero":"zero");
		if(r)for(unsigned j=0;j<MIN(s->n_cfg,2U);j++)
			dev_debug(qmi->dev,"ath12k WLFW memory %u configuration %u offset %#llx size %#x secure %u",
				i,j,(unsigned long long)s->cfg[j].offset,s->cfg[j].size,s->cfg[j].secure);
	}
	return r;
}

int ath12k_qmi_poll(struct ath12k_qmi*qmi,uint64_t now){
	int r;
	if(!qmi||!qmi->handle)return EINVAL;
	if(qmi->error)return qmi->error;
	if(qmi->state==ATH12K_QMI_SERVICE){
		r=qmi_connect_service(qmi->handle,0x45,1,qmi->hw->qmi_instance,qmi->node);
		if(r==ENOENT&&now<qmi->deadline)return EAGAIN;
		if(r){if(r==ENOENT)r=ETIMEDOUT;goto fail;}
		r=ath12k_qmi_send(qmi,0x57,0,NULL,NULL,phy_ei,&qmi->phy);
		if(r)goto fail;
		qmi->state=ATH12K_QMI_PHY_CAP;
		return EAGAIN;
	}
	if((r=qmi_handle_poll(qmi->handle,now)))goto fail;
	if(qmi->error){r=qmi->error;goto fail;}
	if(qmi->state>=ATH12K_QMI_CAP_READY&&qmi->state<ATH12K_QMI_FAILED){
		r=ath12k_qmi_boot_step(qmi,now);
		if(!r||r==EAGAIN)return r;
		goto fail;
	}
	if(qmi->state!=ATH12K_QMI_REQUEST_MEM&&qmi->state!=ATH12K_QMI_MEM_READY){
		r=qmi_txn_result(&qmi->txn);
		if(r==EAGAIN)return r;
		if(r)goto fail;
		qmi_response_type_v01*resp=qmi->state==ATH12K_QMI_PHY_CAP?&qmi->phy.resp:
			qmi->state==ATH12K_QMI_TARGET_CAP?&qmi->target.resp:&qmi->response;
		if((r=ath12k_qmi_response_result(qmi,resp))){
			if(qmi->state!=ATH12K_QMI_PHY_CAP)goto fail;
			/* Older firmware can omit this optional capability query. */
			qmi->phy=(struct ath12k_qmi_phy_cap){0};
			dev_warn(qmi->dev,"ath12k WLFW PHY capability unavailable");
		}
	}
	switch(qmi->state){
		case ATH12K_QMI_PHY_CAP:{
			if(qmi->phy.num_phy_valid&&(!qmi->phy.num_phy||qmi->phy.num_phy>2)){r=ENOTSUP;break;}
			struct ath12k_qmi_ind_register req={.fw_ready=1,.request_mem=1,.mem_ready=1,.init_done=1,.cal_done=1,.client_id=0x4b4e454c};
			r=ath12k_qmi_send(qmi,0x20,42,ind_ei,&req,response_ei,&qmi->response);
			qmi->state=ATH12K_QMI_IND_REGISTER;
			break;
		}
		case ATH12K_QMI_IND_REGISTER:{
			struct ath12k_qmi_host_cap req;
			ath12k_qmi_host_cap_init(&req,qmi->hw);
			r=ath12k_qmi_send(qmi,0x34,128,ath12k_qmi_host_cap_ei,&req,response_ei,&qmi->response);
			qmi->state=ATH12K_QMI_HOST_CAP;
			break;
		}
		case ATH12K_QMI_HOST_CAP:
			qmi->state=ATH12K_QMI_REQUEST_MEM;
			qmi->deadline=now+ATH12K_QMI_TIMEOUT_MS;
			break;
		case ATH12K_QMI_REQUEST_MEM:
			if(!qmi->mem_requested){if(now>=qmi->deadline){r=ETIMEDOUT;break;}return EAGAIN;}
			r=ath12k_qmi_respond_mem(qmi);
			qmi->state=ATH12K_QMI_RESPOND_MEM;
			break;
		case ATH12K_QMI_RESPOND_MEM:
			dev_debug(qmi->dev,"ath12k WLFW memory response accepted (%u segments)",qmi->request.n_seg);
			qmi->state=ATH12K_QMI_MEM_READY;
			qmi->deadline=now+ATH12K_QMI_TIMEOUT_MS;
			break;
		case ATH12K_QMI_MEM_READY:
			if(!qmi->mem_ready){if(now>=qmi->deadline){r=ETIMEDOUT;break;}return EAGAIN;}
			r=ath12k_qmi_send(qmi,0x24,0,NULL,NULL,target_ei,&qmi->target);
			qmi->state=ATH12K_QMI_TARGET_CAP;
			break;
		case ATH12K_QMI_TARGET_CAP:
			if(!qmi->target.chip_valid||!qmi->target.soc_valid){r=EBADMSG;break;}
			/* What board data is chosen by: the chip's OTP board ID, if it reports one. */
			dev_debug(qmi->dev,"ath12k WLFW target: chip 0x%x family 0x%x board %s0x%x soc 0x%x fw 0x%x %s build %s",
				qmi->target.chip.id,qmi->target.chip.family,
				qmi->target.board_valid?"":"absent, default ",qmi->target.board_valid?qmi->target.board:0xffU,
				qmi->target.soc,qmi->target.version_valid?qmi->target.version.number:0,
				qmi->target.version_valid?qmi->target.version.timestamp:"-",
				qmi->target.build_id_valid?qmi->target.build_id:"-");
			if(!qmi->target.board_valid)qmi->target.board=0xff;
			qmi->state=ATH12K_QMI_CAP_READY;
			return 0;
		default:r=EPROTO;break;
	}
	if(!r)return EAGAIN;
fail:
	dev_warn(qmi->dev,"ath12k WLFW state %u request 0x%04x failed: %s",
		qmi->state,qmi->txn.msg_id,strerror(r));
	qmi->error=r;
	qmi->state=ATH12K_QMI_FAILED;
	qmi_txn_cancel(&qmi->txn);
	return r;
}
