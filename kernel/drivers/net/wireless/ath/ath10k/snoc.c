/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<kernel/time/timer.h>
#include"snoc.h"

static const qmi_elem_info response_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},
	{.data_type=QMI_EOTI},
};

static void ath10k_snoc_indication(void*priv,unsigned id,const void*data,size_t len){
	ath10k_snoc*snoc=priv;
	(void)data;(void)len;
	if(id==0x38&&snoc->state==ATH10K_SNOC_WMI)snoc->state=ATH10K_SNOC_RUNNING;
}

int ath10k_snoc_init(ath10k_snoc*snoc,device*dev,uint32_t node,uint32_t instance){
	int r;
	if(!snoc||!dev||!instance)return EINVAL;
	*snoc=(ath10k_snoc){.dev=dev,.node=node,.instance=instance,.state=ATH10K_SNOC_QMI,
		.deadline=timer_read_milliseconds()+10000};
	if((r=qmi_handle_init(&snoc->qmi,8192,ath10k_snoc_indication,snoc))){
		snoc->state=ATH10K_SNOC_FAILED;
		snoc->error=r;
	}
	return r;
}

void ath10k_snoc_deinit(ath10k_snoc*snoc){
	if(!snoc)return;
	qmi_handle_release(snoc->qmi);
	snoc->qmi=NULL;
	snoc->state=ATH10K_SNOC_OFF;
}

int ath10k_snoc_poll(ath10k_snoc*snoc,uint64_t now){
	int r;
	if(!snoc||!snoc->qmi)return EINVAL;
	if(snoc->error)return snoc->error;
	if(snoc->state==ATH10K_SNOC_QMI){
		if((r=qmi_connect_service(snoc->qmi,QMI_SERVICE_ID_WLFW,1,snoc->instance,snoc->node))){
			if(r==ENOENT&&now<snoc->deadline)return EAGAIN;
			return snoc->error=r,snoc->state=ATH10K_SNOC_FAILED,r==ENOENT?ETIMEDOUT:r;
		}
		if((r=qmi_txn_init(snoc->qmi,&snoc->txn,response_ei,&snoc->response)))return r;
		if((r=qmi_send_request(snoc->qmi,&snoc->txn,0x0024,0,NULL,NULL,10000)))return r;
		snoc->state=ATH10K_SNOC_WMI;
		return EAGAIN;
	}
	if(snoc->state==ATH10K_SNOC_RUNNING)return 0;
	if((r=qmi_handle_poll(snoc->qmi,now)))return r;
	return qmi_txn_result(&snoc->txn)==EAGAIN?EAGAIN:snoc->state==ATH10K_SNOC_WMI?EAGAIN:snoc->error;
}
