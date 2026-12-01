/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include"transport-internal.h"

static uint32_t word(const void*data,unsigned index){
	uint32_t value;
	memcpy(&value,data+index*4,4);
	return le32toh(value);
}

static void ring_report(struct ath12k_transport*t,struct ath12k_ring*r,const char*owner,unsigned index){
	uint32_t remote=0,local=0;
	int status=r->ar?ath12k_ring_snapshot(r,&remote):ENOENT;
	if(r->local.cpu)local=le32toh(__atomic_load_n((uint32_t*)r->local.cpu,__ATOMIC_ACQUIRE));
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k ring paths: owner %s index %u id %u ready %u destination %u firmware %u base %llx words %u total %u host/reaped/remote/local %u/%u/%u/%u status %d polls/empty/advance/reap/incomplete/errors %llu/%llu/%llu/%llu/%llu/%llu",
		owner,index,r->layout.id,r->ready,r->layout.destination,r->layout.firmware,
		(unsigned long long)r->desc.dma,r->layout.words,r->total,r->position,r->reaped,remote,local,status,
		(unsigned long long)r->polls,(unsigned long long)r->empty,(unsigned long long)r->advanced,
		(unsigned long long)r->reaps,(unsigned long long)r->incomplete,(unsigned long long)r->errors);
}

static void reo_report(struct ath12k_transport*t){
	struct ath12k_dp*dp=t->dp;
	uint32_t map[4]={0};
	int errors[4];
	for(unsigned i=0;i<4;i++)errors[i]=ath12k_pci_read32(t->ar,dp->config->reo_base+4+i*4,&map[i]);
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO remap census: IX0..3 %#x/%#x/%#x/%#x status %d/%d/%d/%d",
		map[0],map[1],map[2],map[3],errors[0],errors[1],errors[2],errors[3]);
	for(unsigned i=0;i<dp->config->num_reo;i++){
		struct ath12k_ring*r=&dp->ring[ATH12K_DP_REO+i];
		uint32_t hp=0,tp=0,misc=0;
		if(!r->ready)continue;
		int h=ath12k_pci_read32(t->ar,r->layout.doorbell-4,&hp);
		int p=ath12k_pci_read32(t->ar,r->layout.doorbell,&tp);
		int m=ath12k_pci_read32(t->ar,r->layout.config+0x10,&misc);
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO hardware census: SW%u HP/TP %u/%u host TP %u enable %#x status %d/%d/%d",
			i+1,hp,tp,r->position,misc,h,p,m);
	}
}

void ath12k_census_dump(struct ath12k_transport*t,const char*phase){
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO query census: issued %u stopped %u last command %u",t->reo_issued,t->reo_stopped,t->dp?t->dp->queue_result.number:0);
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k delivery census: phase %s sample %u uptime %llu polls %llu HTC %llu short/invalid %llu/%llu queue/drop %u/%u WMI errors %u late %u",
		phase,t->census_phase,(unsigned long long)timer_read_milliseconds(),(unsigned long long)t->polls,
		(unsigned long long)t->htc_received,(unsigned long long)t->htc_short,
		(unsigned long long)t->htc_invalid,t->queued,t->dropped,t->wmi_stats_errors,t->census_late);
	for(unsigned i=0;i<ATH12K_HTC_MAX_EP;i++)if(t->endpoint[i].connected||t->endpoint_received[i])
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k endpoint census: endpoint %u service %#x pipe %u connected %u received %llu",
			i,t->endpoint[i].service,t->endpoint[i].pipe,t->endpoint[i].connected,(unsigned long long)t->endpoint_received[i]);
	for(unsigned i=0;i<256;i++){
		struct ath12k_t2h_count*c=&t->t2h[i];
		if(!c->received)continue;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k T2H census: type %#x received/handled/discarded/errors %llu/%llu/%llu/%llu first/last %llu/%llu length %u/%u",
			i,(unsigned long long)c->received,(unsigned long long)c->handled,(unsigned long long)c->discarded,
			(unsigned long long)c->errors,(unsigned long long)c->first,(unsigned long long)c->last,c->min_length,c->max_length);
	}
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k T2H census: all 256 types counted; omitted types have zero received");
	for(unsigned i=0;i<t->config->num_host;i++){
		ring_report(t,&t->pipes[i].tx,"CE-TX",i);
		ring_report(t,&t->pipes[i].rx,"CE-RX",i);
		ring_report(t,&t->pipes[i].status,"CE-status",i);
	}
	if(t->dp){
		if(t->dp->ready)reo_report(t);
		for(unsigned i=0;i<ATH12K_DP_RING_COUNT;i++)ring_report(t,&t->dp->ring[i],"DP",i);
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k RX error ring census: RXDMA routed %llu WBM other %llu null recovered %llu",
			(unsigned long long)t->dp->rx_error_other,(unsigned long long)t->dp->rx_release_other,
			(unsigned long long)t->dp->rx_null_recovered);
		for(unsigned i=0;i<32;i++)if(t->dp->rx_error_codes[i]||t->dp->rx_reo_errors[i]||t->dp->rx_rxdma_errors[i])
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k RX error ring census: code %u RXDMA2SW/WBM-REO/WBM-RXDMA %llu/%llu/%llu",
				i,(unsigned long long)t->dp->rx_error_codes[i],(unsigned long long)t->dp->rx_reo_errors[i],
				(unsigned long long)t->dp->rx_rxdma_errors[i]);
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k RX buffer census: posted %u cursor %u packets/drop %llu/%llu",
			t->dp->rx_posted,t->dp->rx_cursor,(unsigned long long)t->dp->rx_packets,(unsigned long long)t->dp->rx_dropped);
	}
}

void ath12k_transport_discard(struct ath12k_pci*ar,unsigned service,const void*data,size_t length){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	if(!t||service!=ATH12K_HTC_HTT||!data||length<4)return;
	mutex_lock_uninterruptible(&t->lock);
	t->t2h[word(data,0)&255].discarded++;
	mutex_unlock(&t->lock);
}

void ath12k_transport_census_start(struct ath12k_pci*ar,unsigned phy,unsigned frequency){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	if(!t||!t->census_enabled)return;
	mutex_lock_uninterruptible(&t->lock);
	if(!t->census_started){
		unsigned mode,pdev=UINT_MAX;
		if(!ath12k_wmi_select_mode(&t->wmi,&mode))for(unsigned i=0;i<t->wmi.num_mac;i++){
			struct ath12k_wmi_mac_phy*m=&t->wmi.mac[i];
			if(m->mode==mode&&m->phy==phy&&(m->bands&(frequency<2500?1:2)))pdev=m->pdev&65535;
		}
		t->census_started=t->census_next=timer_read_milliseconds(),t->census_pdev=pdev;
		dev_debug(ar->mhi.cntrl_dev,"ath12k programmed routing: hash IX2/IX3 0x43214321 default peer param 19 value 3; stats target pdev %u PHY %u frequency %u",pdev,phy,frequency);
		if(ath12k_wmi_service_supported(&t->wmi,116)){
			struct ath12k_wmi_command command;
			uint32_t words[]={pdev,139,1};
			int r=ath12k_wmi_command(&command,ATH12K_WMI_PDEV_PARAM,ATH12K_WMI_TAG_PDEV_PARAM,words,ARRAY_SIZE(words));
			if(!r)r=ath12k_htc_send(t,ATH12K_HTC_WMI,command.data,command.length);
			if(r)t->peer_stats_stopped=true;
			dev_debug(ar->mhi.cntrl_dev,"ath12k WMI peer stats enable: pdev %u param 139 value 1 result %d",pdev,r);
		}
	}
	mutex_unlock(&t->lock);
}

struct stats_visit{struct ath12k_transport*t;unsigned index;};

static void stats_record(void*context,unsigned tag,const void*data,size_t length){
	struct stats_visit*v=context;
	struct ath12k_transport*t=v->t;
	unsigned index=v->index;
	if(t->census_records[index]++>=256){
		if(t->census_records[index]==257)dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW stats record log limit: type %u",t->census_stats[index].type);
		return;
	}
	if(tag==132){
		uint8_t address[6];
		uint32_t low=htole32(word(data,2)),high=htole32(word(data,3));
		memcpy(address,&low,4),memcpy(address+4,&high,2);
		unsigned info=word(data,4);
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW AST entry: sample %u peer %u AST %u MAC %02x:%02x:%02x:%02x:%02x:%02x pdev %u vdev %u flags %#x AP/own %u/%u",
			t->census_phase,word(data,0),word(data,1),address[0],address[1],address[2],address[3],address[4],address[5],
			info&3,(info>>2)&255,info>>10,!memcmp(address,t->peer.address,6),!memcmp(address,t->wmi.address,6));
	}else if(tag==27){
		uint64_t base=word(data,1)|((uint64_t)word(data,2)<<32);
		unsigned match=UINT_MAX;
		const char*owner="unmatched";
		if(t->dp)for(unsigned i=0;i<ATH12K_DP_RING_COUNT;i++)
			if(t->dp->ring[i].ready&&t->dp->ring[i].desc.dma==base){owner="DP",match=i;break;}
		if(match==UINT_MAX)for(unsigned i=0;i<t->config->num_host;i++){
			struct ath12k_ce_pipe*p=&t->pipes[i];
			if(p->tx.ready&&p->tx.desc.dma==base)owner="CE-TX",match=i;
			else if(p->rx.ready&&p->rx.desc.dma==base)owner="CE-RX",match=i;
			else if(p->status.ready&&p->status.desc.dma==base)owner="CE-status",match=i;
			if(match!=UINT_MAX)break;
		}
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW SRING census: cookie %llx tag %u bytes %zu owner %s allocation %u identity %#x base %llx size/entry %u/%u available %#x head/tail %#x empty/full %#x prefetch/tail %#x",
			(unsigned long long)t->census_stats[index].cookie,tag,length,owner,match,word(data,0),
			(unsigned long long)base,word(data,3),word(data,4),word(data,5),word(data,6),word(data,7),word(data,8));
	}else if(tag==28){
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW RX census: cookie %llx mac %u PPDU/FCSok/FCSerr %u/%u/%u TCP/ACK/UDP/other %u/%u/%u/%u FW MPDU %u multicast/broadcast/unicast/null/drop %u/%u/%u/%u/%u offload/recycle/direct/recycle %u/%u/%u/%u host refill/empty %u/%u switch/restore/flush/reset %u/%u/%u/%u bytes %u/%u",
			(unsigned long long)t->census_stats[index].cookie,word(data,0),word(data,1),word(data,2),word(data,3),
			word(data,4),word(data,5),word(data,6),word(data,7),word(data,8),word(data,41),word(data,42),
			word(data,43),word(data,44),word(data,45),word(data,46),word(data,47),word(data,48),word(data,49),
			word(data,58),word(data,59),word(data,72),word(data,73),word(data,74),word(data,75),word(data,78),word(data,79));
	}else if(tag==29||tag==30||tag==77||tag==78){
		unsigned slot=tag==29?0:tag==30?1:tag==77?2:3;
		unsigned count=length/4;
		bool delta=t->census_error_phase[slot]&&t->census_error_phase[slot]!=t->census_phase;
		for(unsigned i=0;i<count;i+=4){
			uint32_t current[4]={0},change[4]={0};
			for(unsigned j=0;j<4&&i+j<count;j++){
				current[j]=word(data,i+j),change[j]=current[j]-t->census_errors[slot][i+j];
				t->census_errors[slot][i+j]=current[j];
			}
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW error array: sample %u cookie %llx tag %u count %u index %u values %u/%u/%u/%u delta-valid %u delta %u/%u/%u/%u",
				t->census_phase,(unsigned long long)t->census_stats[index].cookie,tag,count,i,
				current[0],current[1],current[2],current[3],delta,change[0],change[1],change[2],change[3]);
		}
		t->census_error_phase[slot]=t->census_phase;
	}else{
		t->census_unknown[index]++;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW stats unknown tag: cookie %llx type %u tag %u bytes %zu",
			(unsigned long long)t->census_stats[index].cookie,t->census_stats[index].type,tag,length);
	}
}

bool ath12k_census_htt(struct ath12k_transport*t,const void*data,size_t length){
	if(length<12||(word(data,0)&255)!=0x1c)return false;
	uint64_t cookie=word(data,1)|((uint64_t)word(data,2)<<32);
	for(unsigned i=0;i<ARRAY_SIZE(t->census_stats);i++){
		struct ath12k_htt_stats*s=&t->census_stats[i];
		if(!s->cookie||s->cookie!=cookie)continue;
		if(!s->pending){
			t->census_late++;
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW stats late: cookie %llx type %u bytes %zu",(unsigned long long)cookie,s->type,length);
			return true;
		}
		struct stats_visit v={t,i};
		int r=ath12k_htt_stats_event(s,data,length,stats_record,&v);
		if(r)s->pending=false;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW stats response: cookie %llx type %u result %d status %u done %u messages/records/unknown %u/%u/%u",
			(unsigned long long)cookie,s->type,r,s->status,s->done,s->messages,t->census_records[i],t->census_unknown[i]);
		return true;
	}
	if((cookie>>48)==0x5258){
		t->census_late++;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW stats unmatched generation: cookie %llx bytes %zu",(unsigned long long)cookie,length);
		return true;
	}
	return false;
}

static int stats_metadata(unsigned tag,const void*data,size_t length,void*context){
	struct ath12k_transport*t=context;
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI rejected stats TLV: tag %u bytes %zu",tag,length);
	if(tag==70&&length>=44)dev_debug(t->ar->mhi.cntrl_dev,
		"ath12k WMI rejected stats header: id %#x counts %u/%u/%u/%u/%u/%u pdev %u extra %u/%u/%u",
		word(data,0),word(data,1),word(data,2),word(data,3),word(data,4),word(data,5),word(data,6),
		word(data,7),word(data,8),word(data,9),word(data,10));
	return 0;
}

bool ath12k_census_wmi(struct ath12k_transport*t,const void*data,size_t length){
	if(length>=4&&(word(data,0)&0xffffff)==0x1600b){
		struct ath12k_wmi_peer_stats stats;
		int r=ath12k_wmi_peer_stats_event(data,length,&stats);
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI peer stats response: sample %u pending %u result %d bytes %zu",
			t->census_phase,t->peer_stats_pending,r,length);
		if(r){t->peer_stats_pending=false,t->peer_stats_stopped=true;return true;}
		uint32_t*w=stats.words;
		uint8_t address[8];
		uint32_t low=htole32(w[0]),high=htole32(w[1]);
		memcpy(address,&low,4),memcpy(address+4,&high,4);
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI peer TX/RX census: vdev %u MAC %02x:%02x:%02x:%02x:%02x:%02x match %u more %u TX/RX packets %llu/%llu bytes %llu/%llu success/retries/failed %u/%u/%u rates %u/%u codes %#x/%#x RSSI %d",
			stats.vdev,address[0],address[1],address[2],address[3],address[4],address[5],!memcmp(address,t->peer.address,6),stats.more,
			(unsigned long long)(w[4]|((uint64_t)w[5]<<32)),(unsigned long long)(w[8]|((uint64_t)w[9]<<32)),
			(unsigned long long)(w[2]|((uint64_t)w[3]<<32)),(unsigned long long)(w[6]|((uint64_t)w[7]<<32)),
			w[17],w[10],w[11],w[14],w[15],w[12],w[13],(int32_t)w[16]);
		t->peer_stats_pending=stats.more;
		return true;
	}
	if(length<4||(word(data,0)&0xffffff)!=0x1d004)return false;
	struct ath12k_wmi_stats stats;
	int r=ath12k_wmi_stats_event(data,length,&stats);
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI stats response: sample %u pending %u result %d bytes %zu",t->census_phase,t->wmi_stats_pending,r,length);
	bool pending=t->wmi_stats_pending;
	if(!pending)t->census_late++;
	if(r){
		ath12k_wmi_tlvs(data+4,length-4,stats_metadata,t);
		if(pending)t->wmi_stats_errors++,t->wmi_stats_pending=false,t->wmi_stats_stopped=true;
		return true;
	}
	dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI stats identity: pending %u requested pdev %u returned pdev %u stats %#x pdev/vdev %u/%u trailing %u",
		pending,t->census_pdev,stats.pdev,stats.id,stats.num_pdev,stats.num_vdev,stats.trailing_bytes);
	for(unsigned i=0;i<stats.num_vdev;i++){
		uint32_t*w=stats.vdev_words[i];
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI vdev RX census: pending %u vdev %u received %u errors %u discarded %u",pending,w[0],w[7],w[18],w[19]);
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI vdev TX census: vdev %u frames AC0..3 %u/%u/%u/%u retries %u/%u/%u/%u failures %u/%u/%u/%u not-ACKed %u SNR beacon/data %d/%d",
			w[0],w[3],w[4],w[5],w[6],w[8],w[9],w[10],w[11],w[12],w[13],w[14],w[15],w[20],(int32_t)w[1],(int32_t)w[2]);
	}
	for(unsigned i=0;i<stats.num_pdev;i++){
		uint32_t*w=stats.pdev_words[i];
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI pdev RX census: pending %u index %u RX-cycles %u route/status %u/%u fragments %u/%u/%u/%u HTT MSDU/MPDU %u/%u local MSDU/MPDU %u/%u AMSDU/PHY/drop/MPDU-errors %u/%u/%u/%u",
			pending,i,w[2],w[30],w[31],w[32],w[33],w[34],w[35],w[36],w[37],w[38],w[39],w[40],w[41],w[42],w[43]);
	}
	if(pending){
		t->wmi_stats_seen|=stats.id;
		if((t->wmi_stats_seen&12)==12)t->wmi_stats_pending=false;
	}
	return true;
}

static void queue_tick(struct ath12k_transport*t,uint64_t now){
	struct ath12k_dp*dp=t->dp;
	struct ath12k_reo_result result;
	int r;
	if(!dp||!dp->ready)return;
	if(t->reo_number){
		r=ath12k_dp_queue_status(dp,t->reo_number,&result);
		if(r==EAGAIN){
			if(!t->reo_stopped&&now>=t->reo_deadline){
				t->reo_stopped=true;
				dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO query timeout: sample %u tid %u command %u",t->reo_sample,t->reo_tid,t->reo_number);
			}
			return;
		}
		if(r||t->reo_stopped){
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO query stopped: sample %u tid %u command %u error %d late %u",
				t->reo_sample,t->reo_tid,t->reo_number,r,t->reo_stopped);
			t->reo_stopped=true,t->reo_number=0;
			return;
		}
		uint32_t*w=result.words;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO queue stats: sample %u vdev %u peer %02x:%02x:%02x:%02x:%02x:%02x tid %u address %llx command %u status %#x SSN/index %u/%u PN %08x/%08x/%08x/%08x enqueue/dequeue %u/%u MPDU/MSDU/bytes %u/%u/%u duplicate/late/jumps/holes %u/%u/%u/%u unmatched %llu",
			t->reo_sample,t->peer.vdev,t->peer.address[0],t->peer.address[1],t->peer.address[2],
			t->peer.address[3],t->peer.address[4],t->peer.address[5],t->reo_tid,
			(unsigned long long)dp->reorder[t->reo_tid].dma,t->reo_number,w[0],w[2]&4095,(w[2]>>12)&1023,
			w[3],w[4],w[5],w[6],w[7],w[8],w[21],w[22],w[23],w[19]>>16,w[24]&4095,
			w[19]&15,(w[24]>>12)&65535,(unsigned long long)dp->reo_unmatched);
		t->reo_number=0,t->reo_tid++;
		if(t->reo_tid==ATH12K_DP_PEER_TIDS)
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO sweep: sample %u completed %u",t->reo_sample,t->reo_tid);
	}
	if(t->reo_stopped||!t->reo_sample||t->reo_tid>=ATH12K_DP_PEER_TIDS)return;
	if(now>=t->reo_deadline){t->reo_stopped=true;return;}
	if(dp->replay_result.pending||dp->replay_result.done)return;
	r=ath12k_dp_queue_stats(dp,dp->reorder[t->reo_tid].dma,&t->reo_number);
	if(!r)t->reo_issued++;
	if(r&&r!=EAGAIN){
		t->reo_stopped=true;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k REO query submit failed: sample %u tid %u error %d",t->reo_sample,t->reo_tid,r);
	}
}

void ath12k_census_tick(struct ath12k_transport*t,uint64_t now){
	if(!t->census_started)return;
	queue_tick(t,now);
	for(unsigned i=0;i<ARRAY_SIZE(t->census_stats);i++)if(t->census_stats[i].pending&&now>=t->census_deadline[i]){
		t->census_stats[i].pending=false;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW stats timeout: cookie %llx type %u messages %u",
			(unsigned long long)t->census_stats[i].cookie,t->census_stats[i].type,t->census_stats[i].messages);
	}
	if(t->wmi_stats_pending&&now>=t->wmi_stats_deadline){
		t->wmi_stats_pending=false,t->wmi_stats_stopped=true,t->wmi_stats_errors++;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI stats timeout: sample %u seen %#x",t->census_phase,t->wmi_stats_seen);
	}
	if(t->peer_stats_pending&&now>=t->peer_stats_deadline){
		t->peer_stats_pending=false,t->peer_stats_stopped=true;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI peer stats timeout: sample %u",t->census_phase);
	}
	if(t->census_phase>=8||now<t->census_next)return;
	t->census_phase++;
	ath12k_census_dump(t,"sample");
	if(!t->reo_stopped&&t->dp&&t->peer_active&&t->dp->num_reorder==ATH12K_DP_PEER_TIDS){
		t->reo_sample=t->census_phase,t->reo_tid=0,t->reo_deadline=timer_read_milliseconds()+3000;
	}
	for(unsigned i=0;i<ARRAY_SIZE(t->census_stats);i++){
		if(!i&&t->census_phase!=1)continue;
		if(t->census_stats[i].pending)continue;
		uint8_t request[32];
		size_t length;
		unsigned type=i==0?15:i==1?2:41;
		uint64_t cookie=0x5258000000000000ULL|((uint64_t)t->census_phase<<8)|type;
		int r=ath12k_htt_stats_request(t->census_pdev,type,cookie,request,sizeof(request),&length);
		if(!r)r=ath12k_htc_send(t,ATH12K_HTC_HTT,request,length);
		if(!r){
			t->census_stats[i]=(struct ath12k_htt_stats){.cookie=cookie,.type=type,.pending=true};
			t->census_records[i]=t->census_unknown[i]=0,t->census_deadline[i]=timer_read_milliseconds()+3000;
		}
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k FW stats request: sample %u pdev %u type %u cookie %llx result %d",
			t->census_phase,t->census_pdev,type,(unsigned long long)cookie,r);
	}
	if(!t->wmi_stats_pending&&!t->wmi_stats_stopped){
		struct ath12k_wmi_command command;
		int r=ath12k_wmi_stats_request(&command,t->census_pdev);
		if(!r)r=ath12k_htc_send(t,ATH12K_HTC_WMI,command.data,command.length);
		if(!r)t->wmi_stats_pending=true,t->wmi_stats_seen=0,t->wmi_stats_deadline=timer_read_milliseconds()+3000;
		else t->wmi_stats_errors++;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI stats request: sample %u pdev %u vdev 0 stats 0xc result %d",t->census_phase,t->census_pdev,r);
	}
	if(!t->peer_stats_pending&&!t->peer_stats_stopped&&t->peer_active){
		bool supported=ath12k_wmi_service_supported(&t->wmi,116);
		struct ath12k_wmi_command command;
		int r=supported?ath12k_wmi_peer_stats_request(&command,t->peer.vdev,t->peer.address):EOPNOTSUPP;
		if(!r)r=ath12k_htc_send(t,ATH12K_HTC_WMI,command.data,command.length);
		if(!r)t->peer_stats_pending=true,t->peer_stats_deadline=now+3000;
		else t->peer_stats_stopped=true;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k WMI peer stats request: sample %u service116 %u reset 0 result %d",t->census_phase,supported,r);
	}
	t->census_next=t->census_started+t->census_phase*10000;
}
