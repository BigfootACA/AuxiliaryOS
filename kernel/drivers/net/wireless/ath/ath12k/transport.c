/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include"transport-internal.h"
#include<kernel/core/cmdline.h>
#include<kernel/task/task.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/iommu.h>
#ifdef __aarch64__
#include<arch/arm64/mmu.h>
#endif

static bool ath12k_progress,ath12k_ring_dma;
static bool ath12k_reo_stats=true;
static bool ath12k_census;
REGISTER_CMDLINE(ath12k_reo_stats){
	.key="ath12k_reo_stats=",.type=cmd_cb_bool,
	.target.boolean=&ath12k_reo_stats,.val_len=sizeof(ath12k_reo_stats),
};

REGISTER_CMDLINE(ath12k_census){
	.key="ath12k_census=",.type=cmd_cb_bool,
	.target.boolean=&ath12k_census,.val_len=sizeof(ath12k_census),
};
REGISTER_CMDLINE(ath12k_progress){
	.key="ath12k_progress=",.type=cmd_cb_bool,
	.target.boolean=&ath12k_progress,.val_len=sizeof(ath12k_progress),
};
REGISTER_CMDLINE(ath12k_ring_dma){
	.key="ath12k_ring_dma=",.type=cmd_cb_bool,
	.target.boolean=&ath12k_ring_dma,.val_len=sizeof(ath12k_ring_dma),
};

static void dma_buffer(struct ath12k_transport*t,unsigned ring,unsigned part,const struct ath12k_dma_buf*b){
	device*dev=pci_dma_device(t->ar->pdev);
	uint64_t pte=0;
#ifdef __aarch64__
	uint8_t level=0;
	table_desc*entry=mmu_lookup_map((uintn_t)b->cpu,&level);
	if(entry)pte=entry->value;
#endif
	dev_debug(dev,"ath12k ring DMA %u/%u: cpu %p bytes %zu dma %llx owned %u CPU PTE %llx",
		ring,part,b->cpu,b->size,(unsigned long long)b->dma,dma_is_coherent_allocation(dev,b->dma,b->size),
		(unsigned long long)pte);
	for(size_t offset=0;offset<b->size;offset+=PAGE_SIZE){
		size_t last=MIN(offset+PAGE_SIZE,b->size)-1;
		uint64_t first_dma=b->dma+offset,last_dma=b->dma+last;
		bool direct=!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev);
		dev_debug(dev,"ath12k ring DMA %u/%u +%zx: CPU phys %llx/%llx IOVA phys %llx/%llx",
			ring,part,offset,(unsigned long long)mm_virt_to_phys((uintn_t)b->cpu+offset),
			(unsigned long long)mm_virt_to_phys((uintn_t)b->cpu+last),
			(unsigned long long)(direct?first_dma:iommu_iova_to_phys_device(dev,first_dma)),
			(unsigned long long)(direct?last_dma:iommu_iova_to_phys_device(dev,last_dma)));
	}
}

static void dma_snapshot(struct ath12k_transport*t,const char*phase,bool mappings){
	const unsigned types[]={ATH12K_DP_REFILL,ATH12K_DP_RX_MAC,ATH12K_DP_RX_MAC+1};
	device*dev=pci_dma_device(t->ar->pdev);
	if(!t->ring_dma||!t->dp||t->dma_snapshots>=8)return;
	t->dma_snapshots++;
	dev_debug(dev,"ath12k ring DMA %s: cookie %x coherent %u attached %u direct %u",
		phase,t->probe_cookie,dma_is_coherent(dev),iommu_device_is_attached(dev),iommu_device_dma_direct(dev));
	for(unsigned i=0;i<ARRAY_SIZE(types);i++){
		unsigned type=types[i],nonzero=0;
		const struct ath12k_ring*r=&t->dp->ring[type];
		if(!r->ready||!r->desc.cpu||!r->local.cpu||!r->remote.cpu)continue;
		const uint32_t*words=r->desc.cpu;
		for(unsigned n=0;n<r->total;n++)if(__atomic_load_n(words+n,__ATOMIC_RELAXED))nonzero++;
		dev_debug(dev,"ath12k ring DMA %u id %u words %u: HP %u TP %u position %u reaped %u nonzero %u first %08x/%08x",
			type,r->layout.id,r->total,le32toh(__atomic_load_n((uint32_t*)r->local.cpu,__ATOMIC_ACQUIRE)),
			le32toh(__atomic_load_n((uint32_t*)r->remote.cpu,__ATOMIC_ACQUIRE)),r->position,r->reaped,nonzero,
			le32toh(__atomic_load_n(words,__ATOMIC_RELAXED)),le32toh(__atomic_load_n(words+1,__ATOMIC_RELAXED)));
		if(mappings){dma_buffer(t,type,0,&r->desc);dma_buffer(t,type,1,&r->local);dma_buffer(t,type,2,&r->remote);}
	}
}

static unsigned progress_cookie(struct ath12k_transport*t,unsigned offset){
	return (t->ring_dma?0x240000:t->diagnostic?0x230000:0x210000)+offset;
}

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

void ath12k_transport_rx_report(struct ath12k_pci*ar){
	struct ath12k_transport*t=ar->transport;
	if(!t||!t->dp)return;
	mutex_lock_uninterruptible(&t->lock);
	struct ath12k_dp*dp=t->dp;
	dev_debug(ar->mhi.cntrl_dev,"ath12k network TX totals: ARP/ICMP/IPv4 %llu/%llu/%llu",
		(unsigned long long)dp->tx_network.seen[0],(unsigned long long)dp->tx_network.seen[1],
		(unsigned long long)dp->tx_network.seen[2]);
	dev_debug(ar->mhi.cntrl_dev,"ath12k final TX census: queued/completed/pending %llu/%llu/%u OK/failed %llu/%llu",
		(unsigned long long)dp->tx_queued,(unsigned long long)dp->tx_completed,dp->tx_posted,
		(unsigned long long)dp->tx_acked,(unsigned long long)dp->tx_failed);
	dev_debug(ar->mhi.cntrl_dev,"ath12k data RX census: packets %llu dropped %llu null recovered %llu other release %llu",
		(unsigned long long)dp->rx_packets,(unsigned long long)dp->rx_dropped,
		(unsigned long long)dp->rx_null_recovered,(unsigned long long)dp->rx_release_other);
	for(unsigned i=0;i<32;i++)if(dp->rx_reo_errors[i]||dp->rx_rxdma_errors[i])
		dev_debug(ar->mhi.cntrl_dev,"ath12k RX error census: code %u REO %llu RXDMA %llu",
			i,(unsigned long long)dp->rx_reo_errors[i],(unsigned long long)dp->rx_rxdma_errors[i]);
	for(unsigned i=0;i<ATH12K_DP_RING_COUNT;i++)if(dp->rx_ring[i])
		dev_debug(ar->mhi.cntrl_dev,"ath12k RX ring census: ring %u descriptors %llu",
			i,(unsigned long long)dp->rx_ring[i]);
	for(unsigned i=0;i<4;i++)if(dp->rx_format[i])
		dev_debug(ar->mhi.cntrl_dev,"ath12k RX format census: format %u packets %llu",
			i,(unsigned long long)dp->rx_format[i]);
	for(unsigned i=0;i<ATH12K_DP_PEER_TIDS;i++)if(dp->rx_tid[i])
		dev_debug(ar->mhi.cntrl_dev,"ath12k RX TID census: tid %u packets %llu",
			i,(unsigned long long)dp->rx_tid[i]);
	for(unsigned path=0;path<4;path++)for(unsigned group=0;group<2;group++)
	for(unsigned kind=0;kind<3;kind++)for(unsigned checksum=0;checksum<4;checksum++)
		if(dp->rx_observed[path][group][kind][checksum])
			dev_debug(ar->mhi.cntrl_dev,"ath12k RX protocol census: path %u multicast %u kind %u checksum IP/L4 %u/%u packets %llu",
				path,group,kind,checksum>>1,checksum&1,(unsigned long long)dp->rx_observed[path][group][kind][checksum]);
	ath12k_census_dump(t,"disconnect");
	mutex_unlock(&t->lock);
}

static int create(struct ath12k_pci*ar){
	struct ath12k_transport*t;
	unsigned pipe;
	int r;
	if(!ar->hw->ce)return ENOTSUP;
	t=zalloc(sizeof(*t));
	if(!t)return ENOMEM;
	t->ar=ar,t->config=ar->hw->ce,t->ring_dma=ath12k_ring_dma;
	t->diagnostic=ath12k_progress||t->ring_dma;
	t->census_enabled=ath12k_census;
	t->reo_stopped=!ath12k_reo_stats;
	dev_debug(ar->mhi.cntrl_dev,"ath12k REO statistics queries: enabled %u",ath12k_reo_stats);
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
		dev_debug(pci_dma_device(ar->pdev),"ath12k firmware CMEM 0x%llx size 0x%llx",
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

static int checkpoint(struct ath12k_transport*t,unsigned cookie){
	struct ath12k_wmi_command command;
	int r;
	if(t->probe_cookie&&t->probe_cookie!=cookie)return EPROTO;
	if(t->probe_wait){
		if(t->command_pending)return EAGAIN;
		t->probe_cookie=0,t->probe_wait=false;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI echo 0x%x replied: %s",cookie,strerror(t->command_result));
		return t->command_result;
	}
	t->probe_cookie=cookie;
	if((r=ath12k_wmi_command(&command,ATH12K_WMI_ECHO,ATH12K_WMI_TAG_ECHO,&cookie,1)))return r;
	t->reply=(struct ath12k_wmi_expect){.event=ATH12K_WMI_ECHO,.tag=ATH12K_WMI_TAG_ECHO_EVENT,
		.id=cookie,.status_offset=UINT_MAX,.minimum=4};
	completion_reinit(&t->command_done);
	t->command_result=EINPROGRESS,t->command_pending=true;
	if((r=ath12k_htc_send(t,ATH12K_HTC_WMI,command.data,command.length))){t->command_pending=false;return r;}
	t->probe_wait=true;
	if(t->diagnostic)t->deadline=timer_read_milliseconds()+ATH12K_QMI_TIMEOUT_MS;
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI echo 0x%x submitted",cookie);
	return EAGAIN;
}

static unsigned next_rx_ring(unsigned ring){
	if(ring==ATH12K_DP_REFILL)return ATH12K_DP_RX_MAC;
	if(ring+1==ATH12K_DP_RING_COUNT)return ATH12K_DP_MON_STATUS;
	if(ring+1==ATH12K_DP_RX_MAC)return ATH12K_DP_RING_COUNT;
	return ring+1;
}

static uint32_t init_word(const uint8_t*command,size_t length,size_t offset){
	uint32_t value=0;
	if(offset+4<=length)memcpy(&value,command+offset,4);
	return le32toh(value);
}

/* The whole WMI INIT as sent, eight words per line, plus the inputs that choose its flags. */
static void dump_init(device*dev,const struct ath12k_wmi_caps*caps,const uint8_t*command,size_t length){
	dev_dbg(dev,"ath12k WMI INIT inputs: rf_chains %u target_flags %#x service 281 %u 365 %u 421 %u",
		caps->service.rf_chains,caps->target_flags,ath12k_wmi_service_supported(caps,281),
		ath12k_wmi_service_supported(caps,365),ath12k_wmi_service_supported(caps,421));
	for(size_t i=0;i<length;i+=32)
		dev_dbg(dev,"ath12k WMI INIT +%03zx: %08x %08x %08x %08x %08x %08x %08x %08x",i,
			init_word(command,length,i),init_word(command,length,i+4),
			init_word(command,length,i+8),init_word(command,length,i+12),
			init_word(command,length,i+16),init_word(command,length,i+20),
			init_word(command,length,i+24),init_word(command,length,i+28));
}

static int step(struct ath12k_transport*t,uint64_t now){
	struct ath12k_qmi*qmi=&t->ar->qmi;
	int r;
	if(t->state==ATH12K_TRANSPORT_STOPPED||t->failed)return ENOTCONN;
	if(t->sring.pending&&now>=t->sring_deadline){
		t->sring.pending=false,t->sring_result=ETIMEDOUT;
		dev_debug(qmi->dev,"ath12k SRING cookie %llx timed out: %u messages status %u done %u",
			(unsigned long long)t->sring.cookie,t->sring.messages,t->sring.status,t->sring.done);
	}
	if(t->dma_sample&&now>=t->dma_sample){
		dma_snapshot(t,"pending",false),t->dma_sample=0;
	}
	if(t->running){
		t->polls++;
		if((r=ath12k_ce_poll(t)))return r;
		if(t->dp&&t->dp->ready)if((r=ath12k_dp_tx_poll(t->dp)))return r;
		if(t->dp&&t->dp->rx_active)if((r=ath12k_dp_rx_poll(t->dp,now))){
			dev_warn(qmi->dev,"ath12k RX poll failed: %s; %u posted, %llu received, %llu dropped",
				strerror(r),t->dp->rx_posted,(unsigned long long)t->dp->rx_packets,
				(unsigned long long)t->dp->rx_dropped);
			return r;
		}
		if(t->state==ATH12K_TRANSPORT_READY)ath12k_census_tick(t,now);
	}
	if(t->state!=ATH12K_TRANSPORT_NEW&&t->state!=ATH12K_TRANSPORT_READY&&now>=t->deadline){
		dma_snapshot(t,"timeout",false);
		dev_debug(qmi->dev,"ath12k timeout: %llu polls, %llu HTC RX, %u RX buffers posted",
			(unsigned long long)t->polls,(unsigned long long)t->htc_received,t->dp?t->dp->rx_posted:0);
		for(unsigned i=0;i<ATH12K_HTC_MAX_EP;i++)if(t->endpoint[i].connected&&t->endpoint[i].flow)
			dev_debug(qmi->dev,"ath12k endpoint %u credits %u/%u pending %u",
				i,t->endpoint[i].credits,t->endpoint[i].limit,t->command_pending);
		for(unsigned i=0;i<t->config->num_host;i++){
			const struct ath12k_ce_pipe*p=&t->pipes[i];
			if(p->tx.ready)dev_debug(qmi->dev,"ath12k CE %u TX: posted %u reaped %u consumed %u",i,
				p->tx.position,p->tx.reaped,le32toh(__atomic_load_n((uint32_t*)p->tx.remote.cpu,__ATOMIC_ACQUIRE)));
			if(p->status.ready)dev_debug(qmi->dev,"ath12k CE %u RX: posted %u reaped %u consumed %u; status %u produced %u",i,
				p->rx.position,p->rx.reaped,le32toh(__atomic_load_n((uint32_t*)p->rx.remote.cpu,__ATOMIC_ACQUIRE)),
				p->status.position,le32toh(__atomic_load_n((uint32_t*)p->status.remote.cpu,__ATOMIC_ACQUIRE)));
		}
		return ETIMEDOUT;
	}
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
			dump_init(qmi->dev,&t->wmi,command,length);
			if((r=ath12k_htc_send(t,ATH12K_HTC_WMI,command,length)))return r;
			t->state=ATH12K_TRANSPORT_INIT;
			dev_debug(qmi->dev,"ath12k datapath resources prepared; WMI INIT sent");
			break;
		}
		case ATH12K_TRANSPORT_INIT:{
			uint8_t command[20];
			size_t length;
			unsigned mode;
			if(!t->wmi.ready)return EAGAIN;
			if((r=ath12k_wmi_select_mode(&t->wmi,&mode))){
				dev_warn(qmi->dev,"ath12k hardware mode selection failed: %s (%u modes, %u MAC/PHY)",
					strerror(r),t->wmi.num_modes,t->wmi.num_mac);
				for(unsigned i=0;i<t->wmi.num_modes&&i<ATH12K_WMI_MAX_MODES;i++)
					dev_warn(qmi->dev,"ath12k mode %u: id %u phys %#x config %#x",
						i,t->wmi.modes[i].id,t->wmi.modes[i].phys,t->wmi.modes[i].config);
				for(unsigned i=0;i<t->wmi.num_mac&&i<ARRAY_SIZE(t->wmi.mac);i++)
					dev_warn(qmi->dev,"ath12k MAC/PHY %u: mode %u pdev %u phy %u bands %#x",
						i,t->wmi.mac[i].mode,t->wmi.mac[i].pdev,t->wmi.mac[i].phy,t->wmi.mac[i].bands);
				return r;
			}
			if((r=ath12k_wmi_dbs_command(&t->wmi,command,sizeof(command),&length)))return r;
			if((r=ath12k_htc_send(t,ATH12K_HTC_WMI,command,length)))return r;
			t->state=ATH12K_TRANSPORT_ECHO_PRE;
			dev_debug(qmi->dev,"ath12k capability mode %u; runtime DBS requested",mode);
			break;
		}
		case ATH12K_TRANSPORT_ECHO_PRE:
			if((r=checkpoint(t,progress_cookie(t,0))))return r;
			t->state=ATH12K_TRANSPORT_VERSION;
			break;
		case ATH12K_TRANSPORT_VERSION:{
			uint8_t command[8];
			size_t length;
			if((r=ath12k_htt_version_request(command,sizeof(command),&length)))return r;
			if((r=ath12k_htc_send(t,ATH12K_HTC_HTT,command,length)))return r;
			t->state=ATH12K_TRANSPORT_ECHO_VERSION;
			break;
		}
		case ATH12K_TRANSPORT_ECHO_VERSION:
			if(!t->dp->htt_version)return EAGAIN;
			if((r=checkpoint(t,progress_cookie(t,1))))return r;
			if((r=ath12k_dp_rx_start(t->dp)))return r;
			t->state=ATH12K_TRANSPORT_RX_RINGS,t->next_ring=ATH12K_DP_REFILL;
			break;
		case ATH12K_TRANSPORT_RX_RINGS:{
			uint8_t command[52];
			size_t length;
			if(!t->dp->htt_version)return EAGAIN;
			while(t->next_ring<ATH12K_DP_RING_COUNT){
				if(!t->dp->ring[t->next_ring].ar){t->next_ring=next_rx_ring(t->next_ring);continue;}
				if(!t->probe_cookie){
					if(t->next_ring==ATH12K_DP_RX_MAC)dma_snapshot(t,"before MAC1",true);
					if(t->next_ring==ATH12K_DP_RX_MAC+1)dma_snapshot(t,"before MAC2",false);
					if((r=ath12k_htt_ring_command(t->dp,t->next_ring,command,sizeof(command),&length)))return r;
					if((r=ath12k_htc_send(t,ATH12K_HTC_HTT,command,length)))return r;
					if(t->ring_dma&&t->next_ring==ATH12K_DP_RX_MAC+1)t->dma_sample=now+1000;
					if(t->diagnostic)dev_debug(qmi->dev,"ath12k progress ring %u submitted",t->next_ring);
				}
				if(t->diagnostic)if((r=checkpoint(t,progress_cookie(t,0x100+t->next_ring))))return r;
				t->next_ring=next_rx_ring(t->next_ring);
			}
			t->state=ATH12K_TRANSPORT_RX_FILTER,t->next_mac=0;
			break;
		}
		case ATH12K_TRANSPORT_RX_FILTER:{
			uint8_t command[68];
			size_t length;
			while(t->next_mac<t->dp->config->num_mac){
				if(!t->probe_cookie){
					if((r=ath12k_htt_rx_filter(t->dp,t->next_mac,command,sizeof(command),&length)))return r;
					if((r=ath12k_htc_send(t,ATH12K_HTC_HTT,command,length)))return r;
					if(t->diagnostic)dev_debug(qmi->dev,"ath12k progress filter %u submitted",t->next_mac);
				}
				if(t->diagnostic)if((r=checkpoint(t,progress_cookie(t,0x200+t->next_mac))))return r;
				t->next_mac++;
			}
			if((r=ath12k_dp_rx_start(t->dp)))return r;
			t->state=ATH12K_TRANSPORT_ECHO_RX;
			break;
		}
		case ATH12K_TRANSPORT_ECHO_RX:
			if((r=checkpoint(t,progress_cookie(t,0x300))))return r;
			t->state=ATH12K_TRANSPORT_READY;
			dev_info(qmi->dev,"ath12k HTT %u.%u; %u RX buffers posted",
				t->dp->htt_major,t->dp->htt_minor,t->dp->rx_posted);
			return 0;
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
		if(t->sring.pending)t->sring.pending=false,t->sring_result=r;
		t->failed=true,t->running=false;
		dev_warn(pci_dma_device(ar->pdev),"ath12k control transport failed in state %u: %s",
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
	if(t->sring.pending)t->sring.pending=false,t->sring_result=ENOTCONN;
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

void ath12k_sring_received(void*context,const struct ath12k_htt_sring*ring){
	struct ath12k_transport*t=context;
	const unsigned types[]={ATH12K_DP_REFILL,ATH12K_DP_RX_MAC,ATH12K_DP_RX_MAC+1};
	if(!t->dp||t->sring_logged>=8)return;
	for(unsigned i=0;i<ARRAY_SIZE(types);i++){
		const struct ath12k_ring*r=&t->dp->ring[types[i]];
		if(!r->ready||r->desc.dma!=ring->base)continue;
		t->sring_logged++;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k SRING cookie %llx host allocation %u: identity %08x base %llx size %u entry %u available %08x head/tail %08x empty/full %08x prefetch/tail %08x",
			(unsigned long long)t->sring.cookie,types[i],ring->identity,(unsigned long long)ring->base,
			ring->size,ring->entry_size,ring->available,ring->head_tail,ring->empty_full,ring->prefetch_tail);
		break;
	}
}

int ath12k_transport_sring_request(struct ath12k_pci*ar,unsigned pdev,uint64_t cookie){
	struct ath12k_transport*t=ar?__atomic_load_n(&ar->transport,__ATOMIC_ACQUIRE):NULL;
	uint8_t command[32];
	size_t length;
	int r;
	if((r=ath12k_htt_sring_request(pdev,cookie,command,sizeof(command),&length)))return r;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	if(!t->diagnostic){r=EPERM;goto out;}
	if(!t->running||t->failed||!t->dp||!t->dp->htt_version){r=ENOTCONN;goto out;}
	if(t->sring.pending){r=EBUSY;goto out;}
	if(t->sring_requests>=ARRAY_SIZE(t->sring_cookies)){r=E2BIG;goto out;}
	for(unsigned i=0;i<t->sring_requests;i++)if(t->sring_cookies[i]==cookie){r=EALREADY;goto out;}
	if((r=ath12k_htc_send(t,ATH12K_HTC_HTT,command,length)))goto out;
	t->sring=(struct ath12k_htt_stats){.cookie=cookie,.pending=true};
	t->sring_deadline=timer_read_milliseconds()+3000,t->sring_result=EINPROGRESS,t->sring_logged=0;
	t->sring_cookies[t->sring_requests++]=cookie;
	dev_debug(ar->mhi.cntrl_dev,"ath12k SRING requested: cookie %llx target pdev %u state %u",
		(unsigned long long)cookie,pdev,t->state);
out:
	mutex_unlock(&t->lock);
	return r;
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
	else if(request&&t->reg_blocked)r=EBUSY;
	else r=request?ath12k_dp_tx(t->dp,request,data,length):ath12k_dp_tx_bank(t->dp,bank);
	if(r&&r!=EAGAIN&&r!=EBUSY&&r!=EINVAL&&r!=EMSGSIZE&&r!=ENOTCONN)t->failed=true,t->running=false;
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_flush(struct ath12k_pci*ar,unsigned timeout_ms){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	if(!ar)
		return EINVAL;
	for(;;){
		struct ath12k_transport*t=__atomic_load_n(&ar->transport,__ATOMIC_ACQUIRE);
		unsigned posted=0;
		if(!t)
			return 0;
		mutex_lock_uninterruptible(&t->lock);
		if(t->running&&t->dp)
			posted=t->dp->tx_posted;
		mutex_unlock(&t->lock);
		if(!posted)
			return 0;
		if(timer_read_milliseconds()>=deadline)
			return ETIMEDOUT;
		/* Completions are reaped by the transport worker, which takes the same lock. */
		task_msleep(2);
	}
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
