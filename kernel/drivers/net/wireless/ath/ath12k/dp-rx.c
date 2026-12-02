/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include"pci.h"
#include"dp.h"

static int reap(struct ath12k_ring*ring){
	unsigned index;
	int r;
	while(!(r=ath12k_ring_reap(ring,&index)));
	return r==EAGAIN?0:r;
}

static int refill(struct ath12k_dp*dp){
	struct ath12k_ring*ring=&dp->ring[ATH12K_DP_REFILL];
	struct ath12k_packet*p;
	unsigned index;
	uint32_t*desc;
	int r;
	if((r=reap(ring)))return r;
	for(;;){
		r=ath12k_packet_reserve(dp->rx,&p);
		if(r==ENOSPC)return 0;
		if(r)return r;
		if((r=ath12k_ring_get(ring,(void**)&desc,&index))){
			int cancel=ath12k_packet_cancel(dp->rx,p->cookie);
			return cancel?:r==EAGAIN?0:r;
		}
		desc[0]=htole32(p->dma);
		desc[1]=htole32((p->dma>>32)|(dp->config->rx_rbm<<8)|(p->cookie<<12));
		if((r=ath12k_packet_publish(dp->rx,p->cookie)))return r;
		if((r=ath12k_ring_advance(ring))){
			int rollback=ath12k_packet_unpublish(dp->rx,p->cookie);
			return rollback?:r==EAGAIN?EIO:r;
		}
		dp->rx_posted++;
	}
}

int ath12k_dp_rx_start(struct ath12k_dp*dp){
	int r;
	if(!dp||!dp->rx||!dp->config||!dp->config->rx_layout)return EINVAL;
	if(!dp->ready||!dp->htt_version)return ENOTCONN;
	if(dp->rx_active)return 0;
	if((r=refill(dp)))return r;
	if(!dp->rx_posted)return EAGAIN;
	dp->rx_active=true;
	return 0;
}

static dma_addr_t address(const uint32_t*desc){
	return (uint64_t)(le32toh(desc[1])&255)<<32|le32toh(desc[0]);
}

static unsigned cookie(const uint32_t*desc){return le32toh(desc[1])>>12;}

static int complete_packet(struct ath12k_dp*dp,const uint32_t*desc){
	int r;
	if(!dp->rx_posted)return EBADMSG;
	if((r=ath12k_packet_complete(dp->rx,cookie(desc),address(desc))))return r;
	dp->rx_posted--;
	return 0;
}

static void observe(struct ath12k_dp*dp,unsigned ring,struct ath12k_packet*p,unsigned path,int status){
	static const char*const paths[]={"decoded","decode-drop","release-drop","link-drop"};
	struct ath12k_rx_observation info;
	int inspected=ath12k_rx_observe(dp->config->rx_layout,p->cpu,dp->rx->bytes,&info);
	unsigned kind=info.protocol==0x806?0:info.protocol==0x800||info.hw_ipv4?1:2;
	unsigned checksum=info.ip_csum_fail*2+info.l4_csum_fail;
	uint64_t count=++dp->rx_observed[path][info.multicast][kind][checksum];
	if(count>8)return;
	const char*check=path==0?"pass":path==2?"hardware-release":path==3?"link-descriptor":
		status==EMSGSIZE?"length":status==EAGAIN?"MSDU_DONE":status==ENOTSUP?"MSDU-chain":
		info.flags&ATH12K_RX_MSDU_ERRORS?"MSDU-errors":((info.end>>10)&7)>1?"decrypt-status":
		inspected==EBADMSG?"TLV-tags":"encryption-state";
	dev_dbg(dp->ar->mhi.cntrl_dev,
		"ath12k RX observation: path %s check %s ring %u status %d snapshot %d protocol %#x IP %u HW-IPv4 %u multicast %u checksum IP/L4 %u/%u format %u length %u first/last %u/%u tid %u fc %#x flags/end %#x/%#x",
		paths[path], check, ring, status, inspected, info.protocol,
		info.ip_proto, info.hw_ipv4, info.multicast,
		info.ip_csum_fail, info.l4_csum_fail, info.format,
		info.length, info.first, info.last, info.tid, info.fc,
		info.flags, info.end);
}

static int links(struct ath12k_dp*dp,const uint32_t*head,unsigned type){
	struct{uint32_t*cpu;uint32_t addr[2];}plan[48];
	uint32_t children[48*6],next[2]={head[0],head[1]};
	struct ath12k_ring*ring=&dp->ring[ATH12K_DP_RELEASE];
	unsigned n=0,total=0,index;
	struct ath12k_packet*p;
	int r;
	if((r=reap(ring)))return r;
	while(address(next)){
		unsigned id=cookie(next),link=id-1;
		if(!id||link>=dp->link_entries||n>=ARRAY_SIZE(plan))return EBADMSG;
		struct ath12k_dma_buf*bank=&dp->banks[link/dp->bank_entries];
		unsigned offset=link%dp->bank_entries*128;
		if(address(next)!=bank->dma+offset)return EBADMSG;
		for(unsigned i=0;i<n;i++)if(cookie(plan[i].addr)==id)return EBADMSG;
		plan[n].cpu=bank->cpu+offset,plan[n].addr[0]=next[0],plan[n].addr[1]=next[1];
		for(unsigned i=0;i<6;i++){
			uint32_t*child=plan[n].cpu+8+i*4;
			if(!address(child))break;
			unsigned child_id=cookie(child);
			if((r=ath12k_packet_lookup(dp->rx,child_id,address(child),&p)))return r;
			for(unsigned j=0;j<total;j++)if(children[j]==child_id)return EBADMSG;
			children[total++]=child_id;
		}
		next[0]=plan[n].cpu[1],next[1]=plan[n].cpu[2],n++;
	}
	if(total>dp->rx_posted)return EBADMSG;
	unsigned pending=(ring->position+ring->total-ring->reaped)%ring->total/ring->layout.words;
	if(n>ring->count-1-pending)return EAGAIN;
	for(unsigned i=0;i<total;i++){
		unsigned index=children[i]&((1U<<dp->rx->index_bits)-1);
		observe(dp,type,&dp->rx->packet[index],3,ENOTSUP);
		if((r=ath12k_packet_complete(dp->rx,children[i],dp->rx->packet[index].dma)))return r;
		dp->rx_posted--,dp->rx_dropped++;
	}
	for(unsigned i=0;i<n;i++){
		uint32_t*desc;
		if((r=ath12k_ring_get(ring,(void**)&desc,&index)))return r==EAGAIN?EIO:r;
		memset(desc,0,ring->layout.words*4);
		desc[0]=plan[i].addr[0],desc[1]=plan[i].addr[1],desc[2]=htole32(4|BIT(6));
		if((r=ath12k_ring_advance(ring)))return r==EAGAIN?EIO:r;
	}
	return 0;
}

static const char*error_name(unsigned source,unsigned code){
	static const char*const reo[]={
		"DESC_ADDR_ZERO","DESC_INVALID","AMPDU_IN_NON_BA","NON_BA_DUPLICATE",
		"BA_DUPLICATE","FRAME_2K_JUMP","BAR_2K_JUMP","FRAME_OOR","BAR_OOR",
		"NO_BA_SESSION","FRAME_SN_EQUALS_SSN","PN_CHECK_FAILED","2K_ERR_FLAG_SET",
		"PN_ERR_FLAG_SET","DESC_BLOCKED",
	};
	static const char*const rxdma[]={
		"OVERFLOW","MPDU_LEN","FCS","DECRYPT","TKIP_MIC","UNENCRYPTED",
		"MSDU_LEN","MSDU_LIMIT","WIFI_PARSE","AMSDU_PARSE","SA_TIMEOUT",
		"DA_TIMEOUT","FLOW_TIMEOUT","FLUSH","AMSDU_FRAGMENT","MULTICAST_ECHO",
		"AMSDU_ADDR_MISMATCH","UNAUTH_WDS","GROUPCAST_AMSDU_OR_WDS",
	};
	return source==2&&code<ARRAY_SIZE(reo)?reo[code]:
		source==1&&code<ARRAY_SIZE(rxdma)?rxdma[code]:"UNKNOWN";
}

static bool error_recover(struct ath12k_dp*dp,unsigned source,unsigned push,unsigned code){
	if(push||!(source==1||source==2))dp->rx_release_other++;
	else if(source==2)dp->rx_reo_errors[code]++;
	else dp->rx_rxdma_errors[code]++;
	if(dp->rx_errors_logged<8){
		dp->rx_errors_logged++;
		dev_debug(dp->ar->mhi.cntrl_dev,"ath12k RX release: source %s push %u error %u %s count %llu",
			source==2?"REO":source==1?"RXDMA":"OTHER",push,code,
			push?"ROUTING_OR_FLUSH":error_name(source,code),
			(unsigned long long)(push||source>2||!source?dp->rx_release_other:
				source==2?dp->rx_reo_errors[code]:dp->rx_rxdma_errors[code]));
	}
	return source==2&&!push&&!code;
}

static int consume(struct ath12k_dp*dp,unsigned type,const uint32_t*desc){
	struct ath12k_packet*p;
	struct ath12k_rx_info info;
	bool null_queue=false,mic_failure=false;
	int r;
	if(!address(desc))return cookie(desc)?EBADMSG:
		(type==ATH12K_DP_EXCEPTION||type>=ATH12K_DP_RX_ERROR)?0:EBADMSG;
	if(type>=ATH12K_DP_RX_ERROR)return links(dp,desc,type);
	if(type==ATH12K_DP_EXCEPTION){
		if(le32toh(desc[7])&1)return links(dp,desc,type);
		unsigned flags=le32toh(desc[7]);
		null_queue=error_recover(dp,2,(flags>>1)&3,(flags>>3)&31);
		if(!null_queue)goto drop;
	}
	if(type==ATH12K_DP_RX_RELEASE){
		unsigned flags=le32toh(desc[2]),kind=(flags>>6)&7;
		if(flags&(BIT(16)|BIT(31)))return EBADMSG;
		if(kind==1)return links(dp,desc,type);
		if(kind)return ENOTSUP;
		unsigned source=flags&7,push=source==2?(flags>>24)&3:(flags>>17)&3;
		unsigned code=source==2?(flags>>26)&31:(flags>>19)&31;
		null_queue=error_recover(dp,source,push,code);
		/* RXDMA hands over TKIP Michael failures for the countermeasures. */
		mic_failure=source==1&&!push&&code==4;
		if((!null_queue&&!mic_failure)||(le32toh(desc[5])&7)!=3)goto drop;
	}
	if(type!=ATH12K_DP_RX_RELEASE&&(le32toh(desc[7])&1))return links(dp,desc,type);
	if((r=ath12k_packet_lookup(dp->rx,cookie(desc),address(desc),&p)))return r;
	r=ath12k_rx_decode(dp->config->rx_layout,p->cpu,dp->rx->bytes,&info);
	if(r==EAGAIN&&!null_queue&&!mic_failure)return r;
	/* As mainline, a Michael failure is one whole MSDU whatever first and last say. */
	if(!r&&mic_failure&&info.mic_error)
		info.first=info.last=true;
	if(!r&&(null_queue||mic_failure)&&(!info.first||!info.last))r=ENOTSUP;
	/* As mainline, the release code alone is not enough: the MSDU must carry TKIP_MIC_ERR. */
	if(!r&&mic_failure&&!info.mic_error)
		r=EBADMSG;
	observe(dp,type,p,r?1:0,r);
	if(!r){
		dp->rx_packets++;
		dp->rx_format[info.format]++;
		if(info.tid<ATH12K_DP_PEER_TIDS)dp->rx_tid[info.tid]++;
		if(null_queue)dp->rx_null_recovered++;
		if(dp->receive)dp->receive(dp->receive_context,&info);
		else dp->rx_dropped++;
	}else{
		dp->rx_dropped++;
		if(dp->rx_decode_logged<8){
			dp->rx_decode_logged++;
			const uint32_t*end=p->cpu+dp->config->rx_layout->msdu;
			dev_debug(dp->ar->mhi.cntrl_dev,"ath12k RX decode drop: ring %u status %d end30/31 %#x/%#x",
				type,r,le32toh(end[30]),le32toh(end[31]));
		}
	}
	return complete_packet(dp,desc);
drop:
	if((r=ath12k_packet_lookup(dp->rx,cookie(desc),address(desc),&p)))return r;
	observe(dp,type,p,2,ENOTSUP);
	if((r=complete_packet(dp,desc)))return r;
	dp->rx_dropped++;
	return 0;
}

int ath12k_dp_rx_poll(struct ath12k_dp*dp,uint64_t now){
	unsigned budget=256;
	int r;
	if(!dp||!dp->rx_active)return ENOTCONN;
	for(unsigned n=0;n<ATH12K_DP_RING_COUNT&&budget;n++){
		unsigned type=(dp->rx_cursor+n)%ATH12K_DP_RING_COUNT;
		struct ath12k_ring*ring=&dp->ring[type];
		if(!ring->ar||!(type==ATH12K_DP_RX_RELEASE||type==ATH12K_DP_EXCEPTION||
			(type>=ATH12K_DP_REO&&type<ATH12K_DP_REFILL)||type>=ATH12K_DP_RX_ERROR))continue;
		while(budget){
			uint32_t*desc;
			unsigned index;
			r=ath12k_ring_get(ring,(void**)&desc,&index);
			if(r==EAGAIN){dp->rx_pending[type]=0;break;}
			if(r)return r;
			r=consume(dp,type,desc);
			if(r==EAGAIN){
				ring->incomplete++;
				if(!dp->rx_pending[type])dp->rx_pending[type]=now+1000;
				else if(now>=dp->rx_pending[type])return ETIMEDOUT;
				break;
			}
			if(r)return r;
			dp->rx_pending[type]=0;
			if(type==ATH12K_DP_RX_RELEASE&&(!address(desc)||((le32toh(desc[2])>>6)&7)==1)){
				unsigned flags=le32toh(desc[2]),source=flags&7;
				error_recover(dp,source,source==2?(flags>>24)&3:(flags>>17)&3,
					source==2?(flags>>26)&31:(flags>>19)&31);
			}
			if(type>=ATH12K_DP_RX_ERROR){
				unsigned flags=le32toh(desc[6]);
				if(flags&3)dp->rx_error_other++;
				else dp->rx_error_codes[(flags>>2)&31]++;
			}
			if((r=ath12k_ring_advance(ring)))return r==EAGAIN?EIO:r;
			dp->rx_ring[type]++;
			budget--;
		}
		if(!budget){
			dp->rx_cursor=(type+1)%ATH12K_DP_RING_COUNT;
			return refill(dp);
		}
	}
	dp->rx_cursor=(dp->rx_cursor+1)%ATH12K_DP_RING_COUNT;
	return refill(dp);
}
