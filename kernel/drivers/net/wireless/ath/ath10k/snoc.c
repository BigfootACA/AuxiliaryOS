/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/soc/qcom/scm.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include<kernel/mm/memory.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include"snoc.h"

#define E(_type,_size,_tlv,_s,_f) \
	{_type,1,_size,NO_ARRAY,_tlv,offsetof(struct _s,_f),NULL}
#define U8(_tlv,_s,_f) E(QMI_UNSIGNED_1_BYTE,1,_tlv,_s,_f)
#define U32(_tlv,_s,_f) E(QMI_UNSIGNED_4_BYTE,4,_tlv,_s,_f)
#define U64(_tlv,_s,_f) E(QMI_UNSIGNED_8_BYTE,8,_tlv,_s,_f)
#define END {.data_type=QMI_EOTI}
#define RESPONSE {QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei}

struct ind_request{uint8_t fw,msa;uint32_t client;};
struct msa_request{uint64_t address;uint32_t size;};
struct cal_request{uint32_t count,ids[5];};

static const qmi_elem_info ind_ei[]={
	U8(0x10,ind_request,fw),U8(0x13,ind_request,msa),U32(0x15,ind_request,client),END,
};

static const qmi_elem_info ind_response_ei[]={
	RESPONSE,E(QMI_OPT_FLAG,1,0x10,ath10k_ind_response,status_valid),
	U64(0x10,ath10k_ind_response,status),END,
};

static const qmi_elem_info host_ei[]={
	{QMI_UNSIGNED_4_BYTE,1,4,NO_ARRAY,0x10,0,NULL},END,
};

static const qmi_elem_info host_8bit_ei[]={
	{QMI_UNSIGNED_1_BYTE,1,1,NO_ARRAY,0x10,0,NULL},END,
};

static const qmi_elem_info msa_request_ei[]={
	U64(1,msa_request,address),U32(2,msa_request,size),END,
};

static const qmi_elem_info region_ei[]={
	U64(0,ath10k_msa_region,address),U32(0,ath10k_msa_region,size),U8(0,ath10k_msa_region,secure),END,
};

static const qmi_elem_info msa_response_ei[]={
	RESPONSE,E(QMI_DATA_LEN,1,3,ath10k_msa_response,count),
	{QMI_STRUCT,2,sizeof(struct ath10k_msa_region),VAR_LEN_ARRAY,3,
	 offsetof(struct ath10k_msa_response,region),region_ei},END,
};

static const qmi_elem_info cal_ei[]={
	E(QMI_DATA_LEN,1,1,cal_request,count),
	{QMI_UNSIGNED_4_BYTE,5,4,VAR_LEN_ARRAY,1,offsetof(struct cal_request,ids),NULL},END,
};

static void indication(void*priv,unsigned id,const void*data,size_t len){
	ath10k_snoc*s=priv;
	(void)data;
	if(s->error)return;
	if(id!=0x21&&id!=0x2b)return;
	if(len!=sizeof(qmi_header)){s->error=EBADMSG;return;}
	if(id==0x21)s->fw_ready=true;
	else s->msa_ready=true;
}

int ath10k_msa_validate(const struct ath10k_msa_response*resp,uint64_t base,uint32_t size){
	if(!resp||!size||base>UINT64_MAX-size||resp->count>2)return EINVAL;
	for(unsigned i=0;i<resp->count;i++){
		const struct ath10k_msa_region*m=&resp->region[i];
		if(!m->size||m->secure>1||m->address<base||m->size>size||m->address-base>size-m->size)
			return ERANGE;
		for(unsigned j=0;j<i;j++){
			const struct ath10k_msa_region*n=&resp->region[j];
			if(m->address<n->address+n->size&&n->address<m->address+m->size)return EINVAL;
		}
	}
	return 0;
}

static int msa_permissions(ath10k_snoc*s,bool restore){
	qcom_scm_vmperm perms[]={
		{.vmid=QCOM_SCM_VMID_MSS_MSA,.perm=QCOM_SCM_PERM_RW},
		{.vmid=QCOM_SCM_VMID_WLAN,.perm=QCOM_SCM_PERM_RW},
		{.vmid=QCOM_SCM_VMID_WLAN_CE,.perm=QCOM_SCM_PERM_RW},
	};
	qcom_scm_vmperm hlos={.vmid=QCOM_SCM_VMID_HLOS,.perm=QCOM_SCM_PERM_RW};
	int r;
	if(s->fixed_perm)return 0;
	for(unsigned i=0;i<s->msa.count;i++){
		struct ath10k_msa_region*m=&s->msa.region[i];
		if(restore&&!s->permissions[i])continue;
		if(!restore&&s->permissions[i])continue;
		uint64_t source=restore?s->permissions[i]:UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
		r=qcom_scm_assign_mem(m->address,m->size,&source,restore?&hlos:perms,restore?1:m->secure?2:3);
		if(r)return r;
		s->permissions[i]=restore?0:source;
	}
	return 0;
}

int ath10k_snoc_init(ath10k_snoc*s,device*dev,uint32_t node,uint32_t instance){
	of_node memory;
	uint32_t phandle;
	uint64_t size;
	int r;
	if(!s||!dev||!dev->of.fdt)return EINVAL;
	*s=(ath10k_snoc){.dev=dev,.node=node,.instance=instance};
	const char*region=of_read_bool(&dev->of,"memory-region")?"memory-region":"qcom,wlan-msa-fixed-region";
	if(of_read_bool(&dev->of,region)){
		if((r=of_read_u32(&dev->of,region,&phandle)))return r;
		if(of_read_bool(&dev->of,"memory-region")&&of_read_bool(&dev->of,"qcom,wlan-msa-fixed-region")){
			uint32_t other;
			if((r=of_read_u32(&dev->of,"qcom,wlan-msa-fixed-region",&other)))return r;
			if(other!=phandle)return EINVAL;
		}
		if((r=of_find_node_by_phandle(&dev->of,phandle,&memory)))return r;
		if((r=of_reserved_memory_claim(&memory)))return r;
		if((r=of_address_to_resource(&memory,0,&s->msa_address,&size)))return r;
		if(!size||size>UINT32_MAX||s->msa_address>UINT64_MAX-size)return EINVAL;
		s->msa_size=size;
	}else{
		if((r=of_read_u32(&dev->of,"qcom,wlan-msa-memory",&s->msa_size)))return r;
		if(!s->msa_size||s->msa_size>8U*1024*1024)return E2BIG;
		s->msa_cpu=dma_alloc_coherent(dev,s->msa_size,&s->msa_dma);
		if(!s->msa_cpu)return ENOMEM;
		s->msa_address=mm_virt_to_phys((uintptr_t)s->msa_cpu);
		if(!s->msa_address||s->msa_address>UINT64_MAX-s->msa_size){r=ERANGE;goto fail;}
		memset(s->msa_cpu,0,s->msa_size);
	}
	s->fixed_perm=of_read_bool(&dev->of,"qcom,msa-fixed-perm");
	s->no_msa_ind=of_read_bool(&dev->of,"qcom,no-msa-ready-indicator");
	s->skip_host_cap=of_read_bool(&dev->of,"qcom,snoc-host-cap-skip-quirk");
	if(of_is_compatible(&dev->of,"qcom,icnss"))s->skip_host_cap=true;
	s->host_cap_8bit=of_read_bool(&dev->of,"qcom,snoc-host-cap-8bit-quirk");
	s->variant=of_read_string(&dev->of,"qcom,calibration-variant",NULL);
	if(!s->variant)s->variant=of_read_string(&dev->of,"qcom,ath10k-calibration-variant",NULL);
	s->board_name=of_read_string(&dev->of,"firmware-name",NULL);
	s->fw_directory=of_read_string(&dev->of,"firmware-path",NULL);
	if((s->variant&&strlen(s->variant)>128)||(s->board_name&&strchr(s->board_name,'/'))){r=EINVAL;goto fail;}
	if((r=qmi_handle_init(&s->qmi,8192,indication,s)))goto fail;
	s->state=ATH10K_SNOC_SERVICE,s->deadline=timer_read_milliseconds()+60000;
	dev_debug(dev,"ath10k MSA physical 0x%llx size 0x%x",(unsigned long long)s->msa_address,s->msa_size);
	return 0;
fail:
	ath10k_snoc_deinit(s);
	return r;
}

int ath10k_snoc_deinit(ath10k_snoc*s){
	int r;
	if(!s)return EINVAL;
	for(unsigned i=0;i<2;i++)if(s->permissions[i]&&!s->stopped)return EBUSY;
	if(s->msa_cpu&&s->msa_sent&&!s->stopped)return EBUSY;
	qmi_handle_release(s->qmi);
	s->qmi=NULL;
	if((r=msa_permissions(s,true)))return r;
	if(s->msa_cpu){
		if((r=dma_free_coherent_checked(s->dev,s->msa_size,s->msa_cpu,s->msa_dma)))return r;
		s->msa_cpu=NULL;
	}
	ath_board_release(&s->board);
	free(s->variant),s->variant=NULL;
	free(s->board_name),s->board_name=NULL;
	free(s->fw_directory),s->fw_directory=NULL;
	if(!s->error)s->state=ATH10K_SNOC_OFF;
	return s->dev?dma_cleanup_failed_coherent(s->dev):0;
}

static int send(ath10k_snoc*s,unsigned id,size_t len,const qmi_elem_info*ei,const void*req){
	s->response=(qmi_response_type_v01){0};
	return ath_wlfw_send(s->qmi,&s->txn,id,len,ei,req,ath_wlfw_response_ei,&s->response);
}

int ath10k_snoc_shutdown(ath10k_snoc*s){
	static const qmi_elem_info mode_ei[]={
		{QMI_UNSIGNED_4_BYTE,1,4,NO_ARRAY,1,0,NULL},END,
	};
	uint32_t mode=4;
	int r;
	if(!s)return EINVAL;
	if(s->stopped||(!s->permissions[0]&&!s->permissions[1]&&!s->wlan_requested&&!(s->msa_cpu&&s->msa_sent)))return 0;
	if(!s->qmi)return ENOTCONN;
	qmi_txn_cancel(&s->txn);
	if((r=send(s,0x22,7,mode_ei,&mode)))return r;
	do{
		if((r=qmi_handle_poll(s->qmi,timer_read_milliseconds())))return r;
		r=ath_wlfw_result(&s->txn,&s->response);
		if(r!=EAGAIN)break;
		task_msleep(10);
	}while(true);
	if(!r)s->stopped=true,s->wlan_enabled=false;
	return r;
}

static int send_msa(ath10k_snoc*s){
	struct msa_request req={.address=s->msa_address,.size=s->msa_size};
	s->state=ATH10K_SNOC_MSA_INFO;
	int r=ath_wlfw_send(s->qmi,&s->txn,0x2d,18,msa_request_ei,&req,msa_response_ei,&s->msa);
	if(!r)s->msa_sent=true;
	return r;
}

static int fetch_raw(ath10k_snoc*s,const char*dir,const char*name){
	int r=request_firmware_in(&s->board.fw,dir,name,s->dev);
	if(!r){
		s->board.data=s->board.fw->data,s->board.size=s->board.fw->size;
		if(!s->board.size||s->board.size>256U*1024){ath_board_release(&s->board);return EFBIG;}
		dev_debug(s->dev,"ath10k BDF %s (%zu bytes)",s->board.fw->name,s->board.size);
		return 0;
	}
	return r;
}

static int fetch_board(ath10k_snoc*s){
	char name[256];
	const char*dir=s->fw_directory?:QCOM_FIRMWARE_PARTITION_DIR;
	int r;
	if((r=ath_board_filename(s->target.board,false,name,sizeof(name))))return r;
	r=fetch_raw(s,dir,s->board_name?:name);
	if(!r)return 0;
	if(!firmware_missing(r))return r;
	dir="ath10k/WCN3990/hw1.0";
	if(s->board_name)return fetch_raw(s,dir,s->board_name);
	for(unsigned i=0;i<3;i++){
		if(i<2)snprintf(name,sizeof(name),"bus=snoc,qmi-board-id=%x,qmi-chip-id=%x%s%s",
			s->target.board,s->target.chip.id,i==0&&s->variant?",variant=":"",i==0&&s->variant?s->variant:"");
		else snprintf(name,sizeof(name),"bus=snoc,qmi-board-id=%x",s->target.board);
		r=ath_board_fetch(&s->board,s->dev,dir,"QCA-ATH10K-BOARD",name,i==2?"board.bin":NULL,0);
		if(r!=ENOENT)return r;
	}
	return ENOENT;
}

static int send_board(ath10k_snoc*s){
	return ath_wlfw_download(s->qmi,&s->txn,&s->response,s->board.data,s->board.size,
		s->offset,s->segment,0,UINT8_MAX,true,&s->sent);
}

int ath10k_snoc_poll(ath10k_snoc*s,uint64_t now){
	int r;
	if(!s||!s->qmi)return EINVAL;
	if(s->error)return s->error;
	if(s->state==ATH10K_SNOC_SERVICE){
		r=qmi_connect_service(s->qmi,QMI_SERVICE_ID_WLFW,1,s->instance,s->node);
		if(r==ENOENT&&now<s->deadline)return EAGAIN;
		if(r){if(r==ENOENT)r=ETIMEDOUT;goto fail;}
		dev_debug(s->dev,"ath10k WLFW connected");
		struct ind_request req={.fw=1,.msa=1,.client=0x4b4e454c};
		r=ath_wlfw_send(s->qmi,&s->txn,0x20,15,ind_ei,&req,ind_response_ei,&s->ind);
		s->state=ATH10K_SNOC_IND;
		if(r)goto fail;
		return EAGAIN;
	}
	if((r=qmi_handle_poll(s->qmi,now)))goto fail;
	if(s->error){r=s->error;goto fail;}
	if(s->state==ATH10K_SNOC_FW_READY)return 0;
	if(s->state==ATH10K_SNOC_MSA_PERM){
		if(now<s->deadline)return EAGAIN;
		if((r=msa_permissions(s,false)))goto fail;
		dev_debug(s->dev,"ath10k WLFW MSA permissions %s (%u regions)",
			s->fixed_perm?"fixed":"configured",s->msa.count);
		r=send(s,0x2e,0,NULL,NULL);
		s->state=ATH10K_SNOC_MSA_READY;
		if(r)goto fail;
		return EAGAIN;
	}
	if(s->state==ATH10K_SNOC_WAIT_MSA){
		if(!s->msa_ready&&!s->no_msa_ind){if(now>=s->deadline){r=ETIMEDOUT;goto fail;}return EAGAIN;}
		dev_debug(s->dev,"ath10k WLFW MSA ready indication %s",s->msa_ready?"received":"not required");
		s->state=ATH10K_SNOC_BOARD;
		if((r=fetch_board(s)))goto fail;
		r=send_board(s);
		if(r)goto fail;
		return EAGAIN;
	}
	if(s->state==ATH10K_SNOC_WAIT_FW){
		if(!s->fw_ready){if(now>=s->deadline){r=ETIMEDOUT;goto fail;}return EAGAIN;}
		s->state=ATH10K_SNOC_FW_READY;
		dev_debug(s->dev,"ath10k WLFW FW_READY chip 0x%x board 0x%x soc 0x%x",
			s->target.chip.id,s->target.board,s->target.soc);
		return 0;
	}
	qmi_response_type_v01*resp=s->state==ATH10K_SNOC_IND?&s->ind.resp:
		s->state==ATH10K_SNOC_MSA_INFO?&s->msa.resp:s->state==ATH10K_SNOC_CAP?&s->target.resp:&s->response;
	if(s->state==ATH10K_SNOC_HOST_CAP){
		r=qmi_txn_result(&s->txn);
		if(!r&&s->response.result!=QMI_RESULT_SUCCESS_V01&&
			s->response.error!=QMI_ERR_NOT_SUPPORTED_V01)r=EREMOTEIO;
	}else r=ath_wlfw_result(&s->txn,resp);
	if(r){if(r==EAGAIN)return r;goto fail;}
	switch(s->state){
		case ATH10K_SNOC_IND:{
			dev_debug(s->dev,"ath10k WLFW indications registered");
			if(s->ind.status_valid&&(s->ind.status&2))s->fw_ready=true;
			if(s->fw_ready){
				s->already_ready=true;
				r=ath_wlfw_send(s->qmi,&s->txn,0x24,0,NULL,NULL,ath_wlfw_target_ei,&s->target);
				s->state=ATH10K_SNOC_CAP;
				break;
			}
			if(s->skip_host_cap){
			dev_debug(s->dev,"ath10k WLFW skipping host capability");
				r=send_msa(s);break;
			}
			uint32_t daemon=0;
			r=send(s,0x34,7,s->host_cap_8bit?host_8bit_ei:host_ei,&daemon);
			s->state=ATH10K_SNOC_HOST_CAP;
			break;
		}
		case ATH10K_SNOC_HOST_CAP:r=send_msa(s);break;
		case ATH10K_SNOC_MSA_INFO:
			if((r=ath10k_msa_validate(&s->msa,s->msa_address,s->msa_size)))break;
			dev_debug(s->dev,"ath10k WLFW MSA info: %u regions",s->msa.count);
			s->state=ATH10K_SNOC_MSA_PERM,s->deadline=now+20;
			break;
		case ATH10K_SNOC_MSA_READY:
			dev_debug(s->dev,"ath10k WLFW MSA ready acknowledged");
			r=ath_wlfw_send(s->qmi,&s->txn,0x24,0,NULL,NULL,ath_wlfw_target_ei,&s->target);
			s->state=ATH10K_SNOC_CAP;
			break;
		case ATH10K_SNOC_CAP:
			if(!s->target.chip_valid)s->target.chip.id=0xff;
			if(!s->target.board_valid)s->target.board=0xff;
			dev_debug(s->dev,"ath10k WLFW CAP chip 0x%x board 0x%x",s->target.chip.id,s->target.board);
			s->state=s->already_ready?ATH10K_SNOC_WAIT_FW:ATH10K_SNOC_WAIT_MSA;
			s->deadline=now+ATH_WLFW_TIMEOUT;
			break;
		case ATH10K_SNOC_BOARD:{
			dev_debug(s->dev,"ath10k WLFW BDF segment %u acknowledged (%zu bytes)",s->segment,s->sent);
			s->offset+=s->sent,s->segment++;
			if(s->offset<s->board.size){r=send_board(s);break;}
			dev_debug(s->dev,"ath10k WLFW BDF download complete (%zu bytes)",s->board.size);
			ath_board_release(&s->board);
			struct cal_request cal={0};
			r=send(s,0x26,4,cal_ei,&cal);
			s->state=ATH10K_SNOC_CAL;
			break;
		}
		case ATH10K_SNOC_CAL:
			dev_debug(s->dev,"ath10k WLFW calibration report acknowledged");
			s->state=ATH10K_SNOC_WAIT_FW,s->deadline=now+ATH_WLFW_TIMEOUT;
			break;
		case ATH10K_SNOC_WLAN_CFG:{
			static const qmi_elem_info mode_ei[]={
				{QMI_UNSIGNED_4_BYTE,1,4,NO_ARRAY,1,0,NULL},END,
			};
			uint32_t mode=0;
			s->wlan_requested=true,s->stopped=false;
			r=send(s,0x22,7,mode_ei,&mode),s->state=ATH10K_SNOC_WLAN_MODE;
			break;
		}
		case ATH10K_SNOC_WLAN_MODE:
			s->wlan_enabled=true,s->state=ATH10K_SNOC_FW_READY;
			dev_debug(s->dev,"ath10k WLAN_MODE mission acknowledged");
			return 0;
		default:r=EPROTO;break;
	}
	if(!r)return EAGAIN;
fail:
	s->error=r;
	qmi_txn_cancel(&s->txn);
	return r;
}

int ath10k_snoc_enable(ath10k_snoc*s){
	int r;
	if(!s||s->state!=ATH10K_SNOC_FW_READY||s->wlan_enabled||s->error)return EINVAL;
	s->state=ATH10K_SNOC_WLAN_CFG;
	r=ath10k_snoc_configure(s);
	if(r)s->error=r;
	return r;
}
