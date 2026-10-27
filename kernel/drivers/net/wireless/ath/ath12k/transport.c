/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include"transport-internal.h"

static int read_msi(struct ath12k_transport*t){
	pci_dev*pdev=t->ar->pdev;
	uint32_t low,high=0;
	uint16_t control,data;
	int r;
	if(!pdev->msi_cap||pdev->msi_pending)return ENOTCONN;
	if((r=pci_read_config_word(pdev,pdev->msi_cap+2,&control)))return r;
	if(!(control&1))return ENOTCONN;
	if((r=pci_read_config_dword(pdev,pdev->msi_cap+4,&low)))return r;
	if(control&BIT(7))if((r=pci_read_config_dword(pdev,pdev->msi_cap+8,&high)))return r;
	if((r=pci_read_config_word(pdev,pdev->msi_cap+(control&BIT(7)?12:8),&data)))return r;
	t->msi=((uint64_t)high<<32)|low,t->msi_data=data;
	if(!t->msi||(t->msi>>40))return ERANGE;
	return ath12k_pci_msi_user(t->ar->vectors,"CE",&t->msi_base,&t->msi_count);
}

static int create(struct ath12k_pci*ar){
	struct ath12k_transport*t;
	unsigned pipe;
	int r;
	if(!ar->hw->ce)return ENOTSUP;
	t=zalloc(sizeof(*t));
	if(!t)return ENOMEM;
	t->ar=ar,t->config=ar->hw->ce;
	mutex_init(&t->lock,"ath12k-transport");
	mutex_init(&t->command_lock,"ath12k-command");
	completion_init(&t->command_done,"ath12k-command");
	skb_queue_head_init(&t->receive);
	/* Publish ownership before allocations that may need reset-time retirement. */
	__atomic_store_n(&ar->transport,t,__ATOMIC_RELEASE);
	if((r=ath12k_service_pipe(t->config,ATH12K_HTC_CONTROL,2,&pipe)))return r;
	t->endpoint[0]=(struct ath12k_htc_endpoint){.service=ATH12K_HTC_CONTROL,.pipe=pipe,
		.max_tx=256,.connected=true};
	if((r=read_msi(t)))return r;
	if(ar->qmi.target.dev_mem_valid)
		dev_info(pci_dma_device(ar->pdev),"ath12k firmware CMEM 0x%llx size 0x%llx",
			(unsigned long long)ar->qmi.target.dev_mem[0].start,
			(unsigned long long)ar->qmi.target.dev_mem[0].size);
	return ath12k_ce_alloc(t);
}

static int response(struct ath12k_transport*t){
	int r=qmi_txn_result(&t->ar->qmi.txn);
	return r?:ath12k_qmi_response_result(&t->ar->qmi,&t->ar->qmi.response);
}

static int connect_service(struct ath12k_transport*t,unsigned service){
	unsigned credits=service==ATH12K_HTC_WMI?MIN(t->credits,255U):0;
	uint32_t req[]={htole32(2|(service<<16)),htole32(credits?credits<<8:BIT(3))};
	int r=ath12k_htc_send(t,ATH12K_HTC_CONTROL,req,sizeof(req));
	if(!r)t->waiting=service;
	return r;
}

static int step(struct ath12k_transport*t,uint64_t now){
	struct ath12k_qmi*qmi=&t->ar->qmi;
	int r;
	if(t->state==ATH12K_TRANSPORT_STOPPED||t->failed)return ENOTCONN;
	if(t->running){
		if((r=ath12k_ce_poll(t)))return r;
		if(t->dp&&t->dp->ready)if((r=ath12k_dp_tx_poll(t->dp)))return r;
		if(t->dp&&t->dp->rx_active)if((r=ath12k_dp_rx_poll(t->dp,now))){
			dev_info(qmi->dev,"ath12k RX poll failed: %s; %u posted, %llu received, %llu dropped",
				strerror(r),t->dp->rx_posted,(unsigned long long)t->dp->rx_packets,
				(unsigned long long)t->dp->rx_dropped);
			return r;
		}
	}
	if(t->state!=ATH12K_TRANSPORT_NEW&&t->state!=ATH12K_TRANSPORT_READY&&now>=t->deadline)
		return ETIMEDOUT;
	switch(t->state){
		case ATH12K_TRANSPORT_NEW:
			if((r=ath12k_qmi_wlan_ini(qmi)))return r;
			t->state=ATH12K_TRANSPORT_INI;
			break;
		case ATH12K_TRANSPORT_INI:
			if((r=response(t)))return r;
			if((r=ath12k_qmi_wlan_config(qmi,t->config)))return r;
			t->state=ATH12K_TRANSPORT_CFG;
			break;
		case ATH12K_TRANSPORT_CFG:
			if((r=response(t)))return r;
			if((r=ath12k_ce_start(t)))return r;
			t->running=true;
			if((r=ath12k_qmi_wlan_mode(qmi)))return r;
			t->state=ATH12K_TRANSPORT_MODE;
			break;
		case ATH12K_TRANSPORT_MODE:
			if((r=response(t)))return r;
			dev_info(qmi->dev,"ath12k CE rings enabled; WLFW mission mode accepted");
			t->state=ATH12K_TRANSPORT_HTC_READY;
			break;
		case ATH12K_TRANSPORT_HTC_READY:
			if(!t->htc_ready)return EAGAIN;
			if((r=connect_service(t,ATH12K_HTC_HTT)))return r;
			t->state=ATH12K_TRANSPORT_HTT;
			break;
		case ATH12K_TRANSPORT_HTT:
			if(t->waiting)return EAGAIN;
			if((r=connect_service(t,ATH12K_HTC_WMI)))return r;
			t->state=ATH12K_TRANSPORT_WMI;
			break;
		case ATH12K_TRANSPORT_WMI:{
			uint32_t req[]={htole32(5),0,0};
			if(t->waiting)return EAGAIN;
			if((r=ath12k_htc_send(t,ATH12K_HTC_CONTROL,req,sizeof(req))))return r;
			t->state=ATH12K_TRANSPORT_SERVICE;
			break;
		}
		case ATH12K_TRANSPORT_SERVICE:{
			uint8_t command[512];
			size_t length;
			unsigned base,count;
			if(!ath12k_wmi_capabilities_ready(&t->wmi))return EAGAIN;
			if(!t->dp)if((r=ath12k_dp_alloc(t->ar,&t->dp)))return r;
			if((r=ath12k_pci_msi_user(t->ar->vectors,"DP",&base,&count)))return r;
			if((r=ath12k_dp_program(t->dp,t->msi,t->msi_data,base,count)))return r;
			if((r=ath12k_wmi_init_command(t->dp->config,&t->wmi,
				command,sizeof(command),&length)))return r;
			t->wmi.ready=false;
			if((r=ath12k_htc_send(t,ATH12K_HTC_WMI,command,length)))return r;
			t->state=ATH12K_TRANSPORT_INIT;
			dev_info(qmi->dev,"ath12k datapath resources prepared; WMI INIT sent");
			break;
		}
		case ATH12K_TRANSPORT_INIT:{
			uint8_t command[20];
			size_t length;
			unsigned mode;
			if(!t->wmi.ready)return EAGAIN;
			if((r=ath12k_wmi_select_mode(&t->wmi,&mode)))return r;
			if((r=ath12k_wmi_dbs_command(&t->wmi,command,sizeof(command),&length)))return r;
			if((r=ath12k_htc_send(t,ATH12K_HTC_WMI,command,length)))return r;
			t->state=ATH12K_TRANSPORT_VERSION;
			dev_info(qmi->dev,"ath12k capability mode %u; runtime DBS requested",mode);
			break;
		}
		case ATH12K_TRANSPORT_VERSION:{
			uint8_t command[8];
			size_t length;
			if((r=ath12k_htt_version_request(command,sizeof(command),&length)))return r;
			if((r=ath12k_htc_send(t,ATH12K_HTC_HTT,command,length)))return r;
			t->state=ATH12K_TRANSPORT_RX_RINGS,t->next_ring=ATH12K_DP_REFILL;
			break;
		}
		case ATH12K_TRANSPORT_RX_RINGS:{
			uint8_t command[52];
			size_t length;
			if(!t->dp->htt_version)return EAGAIN;
			while(t->next_ring<ATH12K_DP_RING_COUNT){
				if(!t->dp->ring[t->next_ring].ar){t->next_ring++;continue;}
				if((r=ath12k_htt_ring_command(t->dp,t->next_ring,command,sizeof(command),&length)))return r;
				if((r=ath12k_htc_send(t,ATH12K_HTC_HTT,command,length)))return r;
				t->next_ring++;
			}
			t->state=ATH12K_TRANSPORT_RX_FILTER,t->next_mac=0;
			break;
		}
		case ATH12K_TRANSPORT_RX_FILTER:{
			uint8_t command[68];
			size_t length;
			while(t->next_mac<t->dp->config->num_mac){
				if((r=ath12k_htt_rx_filter(t->dp,t->next_mac,command,sizeof(command),&length)))return r;
				if((r=ath12k_htc_send(t,ATH12K_HTC_HTT,command,length)))return r;
				t->next_mac++;
			}
			if((r=ath12k_dp_rx_start(t->dp)))return r;
			t->state=ATH12K_TRANSPORT_READY;
			dev_info(qmi->dev,"ath12k HTT %u.%u; %u RX buffers posted",
				t->dp->htt_major,t->dp->htt_minor,t->dp->rx_posted);
			return 0;
		}
		case ATH12K_TRANSPORT_READY:return 0;
		default:return EPROTO;
	}
	t->deadline=now+ATH12K_QMI_TIMEOUT_MS;
	return EAGAIN;
}

int ath12k_transport_step(struct ath12k_pci*ar,uint64_t now){
	struct ath12k_transport*t;
	int r;
	if(!ar||ar->qmi.state!=ATH12K_QMI_FW_READY)return ENOTCONN;
	if(!ar->transport)if((r=create(ar)))return r;
	t=ar->transport;
	if((r=mutex_lock(&t->lock)))return r;
	r=step(t,now);
	if(r&&r!=EAGAIN){
		t->failed=true,t->running=false;
		dev_info(pci_dma_device(ar->pdev),"ath12k control transport failed in state %u: %s",
			t->state,strerror(r));
	}
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_quiesce(struct ath12k_pci*ar,bool dma_stopped){
	struct ath12k_transport*t=ar->transport;
	int r;
	if(!t)return 0;
	if((r=mutex_lock_uninterruptible(&t->lock)))return r;
	t->running=false,t->state=ATH12K_TRANSPORT_STOPPED;
	if(t->command_pending){
		t->command_result=ENOTCONN,t->command_pending=false;
		complete(&t->command_done);
	}
	skb_queue_purge(&t->receive),t->queued=0;
	r=dma_stopped?ath12k_dp_free(&t->dp,true):EBUSY;
	if(!r)r=ath12k_packets_free(&t->management,dma_stopped);
	if(!r)r=ath12k_ce_free(t,dma_stopped);
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_destroy(struct ath12k_pci*ar){
	struct ath12k_transport*t=ar->transport;
	if(!t)return 0;
	if(t->published||t->dp||t->management||t->state!=ATH12K_TRANSPORT_STOPPED)return EBUSY;
	ar->transport=NULL;
	free(t);
	return 0;
}

bool ath12k_transport_ready(struct ath12k_pci*ar){
	struct ath12k_transport*t=__atomic_load_n(&ar->transport,__ATOMIC_ACQUIRE);
	bool ready;
	if(!t||mutex_lock(&t->lock))return false;
	ready=t->running&&!t->failed&&t->state==ATH12K_TRANSPORT_READY;
	mutex_unlock(&t->lock);
	return ready;
}

int ath12k_transport_send(struct ath12k_pci*ar,unsigned service,const void*data,size_t length){
	struct ath12k_transport*t=__atomic_load_n(&ar->transport,__ATOMIC_ACQUIRE);
	int r;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	if(!t->running||t->failed||t->state!=ATH12K_TRANSPORT_READY)r=ENOTCONN;
	else r=ath12k_htc_send(t,service,data,length);
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_receive(struct ath12k_pci*ar,unsigned*service,struct sk_buff**packet){
	struct ath12k_transport*t=__atomic_load_n(&ar->transport,__ATOMIC_ACQUIRE);
	struct sk_buff*skb;
	int r;
	if(!service||!packet)return EINVAL;
	*packet=NULL;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	if(t->overflow){
		t->overflow=false;
		mutex_unlock(&t->lock);
		return EOVERFLOW;
	}
	skb=skb_dequeue(&t->receive);
	if(skb){
		t->queued--;
		*service=ATH12K_TRANSPORT_CB(skb)->service,*packet=skb;
	}
	mutex_unlock(&t->lock);
	return skb?0:EAGAIN;
}

static int tx(struct ath12k_pci*ar,unsigned bank,const struct ath12k_tx_request*request,
	const void*data,size_t length){
	struct ath12k_transport*t=__atomic_load_n(&ar->transport,__ATOMIC_ACQUIRE);
	int r;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	if(!t->running||t->failed||t->state!=ATH12K_TRANSPORT_READY||!t->dp)r=ENOTCONN;
	else r=request?ath12k_dp_tx(t->dp,request,data,length):ath12k_dp_tx_bank(t->dp,bank);
	if(r&&r!=EAGAIN&&r!=EINVAL&&r!=EMSGSIZE&&r!=ENOTCONN)t->failed=true,t->running=false;
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_tx_bank(struct ath12k_pci*ar,unsigned bank){
	if(!ar)return EINVAL;
	return tx(ar,bank,NULL,NULL,0);
}

int ath12k_transport_tx(struct ath12k_pci*ar,const struct ath12k_tx_request*request,
	const void*data,size_t length){
	if(!ar||!request)return EINVAL;
	return tx(ar,0,request,data,length);
}
