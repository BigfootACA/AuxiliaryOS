/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include<kernel/time/timer.h>
#include"pci.h"
#include"dp.h"

static int reap(struct ath12k_ring*ring){
	unsigned index;
	int r;
	while(!(r=ath12k_ring_reap(ring,&index)));
	return r==EAGAIN?0:r;
}

int ath12k_dp_tx_bank(struct ath12k_dp*dp,unsigned bank){
	uint32_t value,address;
	uint32_t config=(ATH12K_TX_NATIVE<<1)|BIT(9)|BIT(11)|BIT(14);
	int r;
	if(!dp||!dp->config||bank>=dp->config->tx_banks||bank>=64)return EINVAL;
	if(!dp->ready)return ENOTCONN;
	if(dp->tx_banks&(1ULL<<bank))return 0;
	address=dp->config->tx_bank_base+bank*4;
	if((r=ath12k_pci_write32(dp->ar,address,config)))return r;
	if((r=ath12k_pci_read32(dp->ar,address,&value)))return r;
	if(value!=config)return EIO;
	dp->tx_bank_config[bank]=value;
	dp->tx_banks|=1ULL<<bank;
	return 0;
}

int ath12k_dp_tx(struct ath12k_dp*dp,const struct ath12k_tx_request*request,
	const void*data,size_t length){
	struct ath12k_packet*p;
	struct ath12k_ring*ring=NULL;
	void*desc=NULL;
	unsigned selected=0,index;
	int r,cancel;
	if(!dp||!request||!dp->config||!data||request->bank>=64||
		request->vdev>=dp->config->vdevs)return EINVAL;
	if(request->encap!=ATH12K_TX_NATIVE)return EOPNOTSUPP;
	if(!dp->ready||!dp->htt_version||!dp->tx||!(dp->tx_banks&(1ULL<<request->bank)))return ENOTCONN;
	r=ath12k_packet_reserve(dp->tx,&p);
	if(r)return r==ENOSPC?EAGAIN:r;
	for(unsigned i=0;i<dp->config->num_tx;i++){
		selected=(dp->tx_cursor+i)%dp->config->num_tx;
		ring=&dp->ring[ATH12K_DP_TX+selected];
		if((r=reap(ring)))goto fail;
		r=ath12k_ring_get(ring,&desc,&index);
		if(r!=EAGAIN)break;
	}
	if(r)goto fail;
	r=ath12k_tx_descriptor(p,dp->tx->bytes,request,dp->config->tx_rbm[selected],
		data,length,desc,ring->layout.words*4);
	if(r)goto fail;
	index=p-dp->tx->packet;
	dp->tx_owner[index]=(struct ath12k_tx_owner){.ring=selected,.length=length,
		.bank=request->bank,.cipher=request->cipher};
	if((r=ath12k_packet_publish(dp->tx,p->cookie)))goto fail;
	struct ath12k_frame_trace*trace=&dp->tx_owner[index].trace;
	if(ath12k_trace_frame(data,length,trace)&&ath12k_trace_sample(&dp->tx_network,trace)){
		dev_dbg(dp->ar->mhi.cntrl_dev,
			"ath12k network TX: cookie %#x protocol %#x operation %u source %u.%u.%u.%u destination %u.%u.%u.%u id %u sequence %u IP-id %u IP-protocol %u",
			p->cookie, trace->protocol, trace->operation,
			trace->source[0], trace->source[1], trace->source[2],
			trace->source[3], trace->destination[0],
			trace->destination[1], trace->destination[2],
			trace->destination[3], trace->id, trace->sequence,
			trace->ip_id, trace->ip_protocol);
	}else memset(trace,0,sizeof(*trace));
	if(dp->tx_logged[request->cipher]<2||trace->ip_protocol==1){
		dp->tx_logged[request->cipher]++;
		uint32_t words[8];
		uint16_t fc;
		memcpy(&fc,data,sizeof(fc));
		bool snap=length>=32&&!memcmp(data+24,"\xaa\xaa\3\0\0\0",6);
		memcpy(words,desc,sizeof(words));
		for(unsigned i=0;i<ARRAY_SIZE(words);i++)words[i]=le32toh(words[i]);
		dev_dbg(dp->ar->mhi.cntrl_dev,
			"ath12k data TX: cookie %#x length %zu encap %u cipher %u ring %u bank %u config %#x vdev %u pdev %u lmac %u tid %u AST %u hash %u override %u",
			p->cookie, length, request->encap, request->cipher,
			selected, request->bank,
			dp->tx_bank_config[request->bank], request->vdev,
			request->pdev, request->lmac, request->tid,
			request->ast, request->hash, request->lookup_override);
		dev_dbg(dp->ar->mhi.cntrl_dev,
			"ath12k TCL descriptor: %08x %08x %08x %08x %08x %08x %08x %08x",
			words[0], words[1], words[2], words[3], words[4],
			words[5], words[6], words[7]);
		dev_dbg(dp->ar->mhi.cntrl_dev,
			"ath12k TX native header: cookie %#x FC %#x plaintext SNAP %u",
			p->cookie, le16toh(fc), snap);
		const uint8_t*bytes=data;
		dev_dbg(dp->ar->mhi.cntrl_dev,
			"ath12k TX addresses: cookie %#x RA %02x:%02x:%02x:%02x:%02x:%02x TA %02x:%02x:%02x:%02x:%02x:%02x",
			p->cookie, bytes[4], bytes[5], bytes[6], bytes[7],
			bytes[8], bytes[9], bytes[10], bytes[11], bytes[12],
			bytes[13], bytes[14], bytes[15]);
	}
	dp->tx_posted++;
	if(ath12k_ring_advance(ring))return EIO;
	dp->tx_cursor=selected,dp->tx_queued++;
	return 0;
fail:
	cancel=ath12k_packet_cancel(dp->tx,p->cookie);
	return cancel?:r;
}

static void report(struct ath12k_dp*dp){
	uint64_t now=timer_read_milliseconds();
	if((dp->tx_reported==dp->tx_completed&&dp->tx_report_queued==dp->tx_queued)||
		now<dp->tx_report_deadline)return;
	dp->tx_reported=dp->tx_completed,dp->tx_report_queued=dp->tx_queued;
	dp->tx_report_deadline=now+5000;
	dev_dbg(dp->ar->mhi.cntrl_dev,
		"ath12k TX census: queued %llu completed %llu pending %u OK %llu failed %llu firmware %llu",
		(unsigned long long)dp->tx_queued,
		(unsigned long long)dp->tx_completed, dp->tx_posted,
		(unsigned long long)dp->tx_acked,
		(unsigned long long)dp->tx_failed,
		(unsigned long long)dp->tx_fw_completed);
	for(unsigned source=0;source<ARRAY_SIZE(dp->tx_reasons);source++)
		for(unsigned reason=0;reason<ATH12K_TX_REASONS;reason++){
			unsigned module=source?ATH12K_TX_FIRMWARE:ATH12K_TX_TQM;
			uint64_t count=dp->tx_reasons[source][reason];
			if (count)
				dev_dbg(dp->ar->mhi.cntrl_dev,
					"ath12k TX census: %s status %u %s count %llu",
					source ? "firmware" : "TQM", reason,
					ath12k_tx_status_name(module, reason),
					(unsigned long long)count);
		}
}

int ath12k_dp_tx_poll(struct ath12k_dp*dp){
	unsigned budget=256;
	int r;
	if(!dp||!dp->ready||!dp->tx)return ENOTCONN;
	for(unsigned n=0;n<dp->config->num_tx&&budget;n++){
		unsigned queue=(dp->tx_complete_cursor+n)%dp->config->num_tx;
		struct ath12k_ring*ring=&dp->ring[ATH12K_DP_COMPLETE+queue];
		while(budget){
			struct ath12k_tx_result result;
			struct ath12k_packet*p;
			void*desc;
			unsigned index;
			r=ath12k_ring_get(ring,&desc,&index);
			if(r==EAGAIN)break;
			if(r)return r;
			if((r=ath12k_tx_completion(desc,ring->layout.words*4,&result)))return r;
			if(result.dma<ATH12K_TX_PREFIX)return EBADMSG;
			dma_addr_t address=result.dma-ATH12K_TX_PREFIX;
			if((r=ath12k_packet_lookup(dp->tx,result.cookie,address,&p)))return r;
			index=p-dp->tx->packet;
			if(!dp->tx_posted||dp->tx_owner[index].ring!=queue)return EBADMSG;
			if((r=ath12k_packet_complete(dp->tx,result.cookie,address)))return r;
			unsigned source=result.module==ATH12K_TX_FIRMWARE;
			uint64_t count=++dp->tx_reasons[source][result.reason];
			dp->tx_posted--,dp->tx_completed++;
			if(source)dp->tx_fw_completed++;
			if(!result.reason)dp->tx_acked++;
			else dp->tx_failed++;
			const struct ath12k_frame_trace*trace=&dp->tx_owner[index].trace;
			if (trace->protocol)
				dev_dbg(dp->ar->mhi.cntrl_dev,
					"ath12k network completion: cookie %#x protocol %#x operation %u id %u sequence %u source %s status %u %s IP-id %u",
					result.cookie, trace->protocol,
					trace->operation, trace->id,
					trace->sequence,
					source ? "firmware" : "TQM",
					result.reason,
					ath12k_tx_status_name(result.module,
							      result.reason),
					trace->ip_id);
			if(count<=2){
				uint32_t words[8];
				memcpy(words,desc,sizeof(words));
				for(unsigned i=0;i<ARRAY_SIZE(words);i++)words[i]=le32toh(words[i]);
				dev_dbg(dp->ar->mhi.cntrl_dev,
					"ath12k data completion: %s status %u %s count %llu cookie %#x length %u bank %u cipher %u queued %llu completed %llu pending %u",
					source ? "firmware" : "TQM", result.reason,
					ath12k_tx_status_name(result.module,
							      result.reason),
					(unsigned long long)count, result.cookie,
					dp->tx_owner[index].length,
					dp->tx_owner[index].bank,
					dp->tx_owner[index].cipher,
					(unsigned long long)dp->tx_queued,
					(unsigned long long)dp->tx_completed,
					dp->tx_posted);
				dev_dbg(dp->ar->mhi.cntrl_dev,
					"ath12k WBM descriptor: %08x %08x %08x %08x %08x %08x %08x %08x",
					words[0], words[1], words[2], words[3],
					words[4], words[5], words[6], words[7]);
			}
			if((r=ath12k_ring_advance(ring)))return r==EAGAIN?EIO:r;
			budget--;
		}
		if(!budget){
			dp->tx_complete_cursor=(queue+1)%dp->config->num_tx;
			report(dp);
			return 0;
		}
	}
	dp->tx_complete_cursor=(dp->tx_complete_cursor+1)%dp->config->num_tx;
	report(dp);
	return 0;
}
