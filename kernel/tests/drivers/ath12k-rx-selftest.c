/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-rx-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/net/mac80211.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/dp.h"
#include"../../drivers/net/wireless/ath/ath12k/wmi-control.h"

struct capture{
	unsigned calls,length,frequency,cipher,key,tid;
	bool decrypted;
	uint64_t pn;
	uint64_t queue;
	unsigned queue_number;
	struct ieee80211_rx_status status;
	uint8_t data[64];
	struct ath12k_ring*rollback;
};

static void receive(void*context,const struct ath12k_rx_info*info){
	struct capture*c=context;
	c->calls++,c->length=info->length,c->frequency=info->frequency;
	c->cipher=info->cipher,c->key=info->key,c->tid=info->tid,c->decrypted=info->decrypted,c->pn=info->pn;
	c->queue=info->queue,c->queue_number=info->queue_number;
	ath12k_rx_status(info,&c->status);
	memcpy(c->data,info->data,MIN(info->length,sizeof(c->data)));
	if(c->rollback)*(uint32_t*)c->rollback->remote.cpu=htole32(c->rollback->position);
}

static void put32(void*data,unsigned offset,uint32_t value){
	value=htole32(value);
	memcpy(data+offset,&value,4);
}

static uint32_t*entry(struct ath12k_ring*ring,dma_addr_t dma,unsigned id,unsigned rbm){
	uint32_t*desc=(uint32_t*)ring->desc.cpu+ring->position;
	memset(desc,0,ring->layout.words*4);
	desc[0]=htole32(dma),desc[1]=htole32((dma>>32)|(rbm<<8)|(id<<12));
	*(uint32_t*)ring->remote.cpu=htole32((ring->position+ring->layout.words)%ring->total);
	return desc;
}

static int prepare(struct ath12k_pci*ar,struct ath12k_dp**owner){
	int r=ath12k_dp_alloc(ar,owner);
	if(r)return r;
	struct ath12k_dp*dp=*owner;
	if((r=ath12k_dp_program(dp,0x17a50040,7,0,1)))return r;
	dp->htt_version=true;
	if((r=ath12k_dp_rx_start(dp)))return r;
	struct ath12k_ring*refill=&dp->ring[ATH12K_DP_REFILL];
	*(uint32_t*)refill->remote.cpu=htole32(refill->position);
	return 0;
}

static int rx_selftest(void){
	static uint8_t buffer[2048];
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_hw_params params;
	struct ath12k_dp_config config;
	struct ath12k_dp*dp=NULL;
	struct ath12k_packet*found;
	unsigned checks=0;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev,.bar_size=1U<<20};
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	spinlock_init(&ar.window_lock);
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	for(unsigned chip=0;chip<2;chip++)for(unsigned format=0;format<4;format++)
	for(unsigned ip=0;ip<2;ip++)for(unsigned csum=0;csum<4;csum++){
		const struct ath12k_rx_layout*l=chip?&ath12k_rx_wcn7860:&ath12k_rx_wcn7850;
		unsigned qos=format&1,offset=format==2?12:format==3?20:qos?32:38,length=96;

		memset(buffer,0,sizeof(buffer));
		put32(buffer,l->msdu-l->tag_bytes,197U<<1);
		put32(buffer,l->mpdu-l->tag_bytes,194U<<1);
		put32(buffer,l->msdu+40,(BIT(12)|BIT(13))<<16);
		put32(buffer,l->msdu+72,length),put32(buffer,l->msdu+76,(format<<8)|(ip?BIT(10):0));
		put32(buffer,l->msdu+120,(csum<<18)|BIT(6)),put32(buffer,l->msdu+124,BIT(31));
		put32(buffer,l->mpdu+l->info2,6U<<2),put32(buffer,l->mpdu+l->info4,BIT(9)|BIT(18));
		put32(buffer,l->mpdu+56,qos?0x4288:0x4208);
		uint8_t*frame=buffer+l->size;
		if(format<2)frame[0]=qos?0x88:8,frame[1]=0x42;
		if(format!=2)memcpy(frame+offset-6,"\xaa\xaa\3\0\0\0",6);
		frame[offset]=8,frame[offset+1]=ip?0:6;
		if(ip)frame[offset+2]=0x45,frame[offset+11]=17;
		struct ath12k_rx_observation observation;
		struct ath12k_rx_info info;
		check(!ath12k_rx_observe(l,buffer,sizeof(buffer),&observation));
		check(observation.protocol==(ip?0x800:0x806)&&observation.ip_proto==(ip?17:0));
		check(observation.format==format&&observation.length==length&&observation.tid==16);
		check(observation.ip_csum_fail==!!(csum&2)&&observation.l4_csum_fail==!!(csum&1));
		check(observation.first&&observation.last&&!observation.multicast&&observation.hw_ipv4==ip);
		check(!ath12k_rx_decode(l,buffer,sizeof(buffer),&info));
		put32(buffer,l->msdu+120,(csum<<18)|BIT(6)|BIT(28));
		check(!ath12k_rx_observe(l,buffer,sizeof(buffer),&observation)&&observation.protocol==(ip?0x800:0x806));
		check(ath12k_rx_decode(l,buffer,sizeof(buffer),&info)==EBADMSG&&!info.data);
		check(ath12k_rx_observe(l,buffer,l->size-1,&observation)==EMSGSIZE&&!observation.protocol);
		check(ath12k_rx_observe(l,buffer,l->size+length-1,&observation)==EMSGSIZE&&!observation.protocol);
		put32(buffer,l->msdu+124,0);
		check(ath12k_rx_observe(l,buffer,sizeof(buffer),&observation)==EAGAIN&&!observation.protocol);
	}
	for(unsigned kind=0;kind<5;kind++){
		uint8_t frame[40]={0};
		unsigned length=kind<2?33:kind==2?30:20;
		frame[0]=kind<3?0xd0:kind==3?0x84:0x94;
		if(kind<3){
			frame[24]=3,frame[25]=kind;
			if(kind<2){
				unsigned offset=kind?29:27;
				frame[offset]=0x1b,frame[offset+1]=0x10;
				frame[offset+2]=0x78,frame[offset+3]=0x56;
				if(kind)frame[27]=37;
				else frame[31]=0xc0,frame[32]=0xab;
			}else frame[27]=0x68,frame[28]=39;
		}else frame[16]=4,frame[17]=0x60,frame[18]=0xc0,frame[19]=0xab;
		struct ath12k_ba_trace trace;
		for(unsigned n=0;n<length;n++)check(!ath12k_trace_ba(frame,n,&trace)&&!trace.type);
		check(ath12k_trace_ba(frame,length,&trace)&&trace.type==frame[0]&&trace.tid==6);
		check(trace.action==(kind<3?kind:0)&&trace.window==(kind<2?64:0));
		check(trace.sequence==(kind==0||kind>=3?0xabc:0));
		check(trace.status==(kind==1?37:kind==2?39:0)&&trace.timeout==(kind<2?0x5678:0));
		for(unsigned flags=1;flags<=0x40;flags<<=1)if(flags&0x43){
			frame[1]=flags;check(!ath12k_trace_ba(frame,length,&trace));
		}
		frame[1]=0,frame[0]|=1;check(!ath12k_trace_ba(frame,length,&trace));frame[0]&=~1;
		if(kind<3){
			frame[24]=4;check(!ath12k_trace_ba(frame,length,&trace));frame[24]=3;
			frame[25]=3;check(!ath12k_trace_ba(frame,length,&trace));
		}else{frame[16]|=2;check(!ath12k_trace_ba(frame,length,&trace));}
		check(!ath12k_trace_ba(frame,length,NULL)&&!ath12k_trace_ba(NULL,length,&trace));
	}
	for(unsigned qos=0;qos<2;qos++)for(unsigned kind=0;kind<4;kind++){
		uint8_t frame[96]={0};
		unsigned header=qos?26:24;
		frame[0]=qos?0x88:8,frame[1]=0x42;
		memcpy(frame+header,"\xaa\xaa\3\0\0\0",6);
		uint8_t*body=frame+header+8;
		unsigned bytes=kind<2?28:32;
		frame[header+6]=8,frame[header+7]=kind<2?6:0;
		if(kind<2){
			memcpy(body,"\0\1\x08\0\6\4",6),body[7]=kind+1;
			memcpy(body+14,"\xc0\xa8\x01\x02",4),memcpy(body+24,"\xc0\xa8\x01\x01",4);
		}else{
			body[0]=0x46,body[3]=32,body[4]=0xab,body[5]=0xcd,body[9]=1;
			memcpy(body+12,"\xc0\xa8\x01\x02",4),memcpy(body+16,"\xc0\xa8\x01\x01",4);
			body[24]=kind==2?8:0,body[28]=0x12,body[29]=0x34,body[30]=0x56,body[31]=0x78;
		}
		struct ath12k_frame_trace trace;
		unsigned length=header+8+bytes;
		for(unsigned n=0;n<length;n++)check(!ath12k_trace_frame(frame,n,&trace)&&!trace.protocol);
		check(ath12k_trace_frame(frame,length,&trace));
		check(trace.protocol==(kind<2?0x806:0x800)&&trace.operation==(kind<2?kind+1:kind==2?8:0));
		check(!memcmp(trace.source,"\xc0\xa8\x01\x02",4)&&!memcmp(trace.destination,"\xc0\xa8\x01\x01",4));
		check(trace.id==(kind<2?0:0x1234)&&trace.sequence==(kind<2?0:0x5678));
		check(trace.ip_id==(kind<2?0:0xabcd));
		if(kind>=2){
			body[6]=0x20;check(!ath12k_trace_frame(frame,length,&trace));body[6]=0;
			body[3]=23;check(!ath12k_trace_frame(frame,length,&trace));body[3]=32;
			body[9]=17;check(ath12k_trace_frame(frame,length,&trace)&&trace.ip_protocol==17&&!trace.id);body[9]=1;
			body[25]=1;check(ath12k_trace_frame(frame,length,&trace)&&!trace.id);body[25]=0;
		}
		frame[header+6]=0x88,frame[header+7]=0x8e;
		check(!ath12k_trace_frame(frame,length,&trace)&&!trace.protocol);
	}
	{
		struct ath12k_trace_budget budget={0};
		struct ath12k_frame_trace trace={.protocol=0x806};
		for(unsigned i=0;i<100;i++)check(ath12k_trace_sample(&budget,&trace)==(i<8));
		trace.protocol=0x800,trace.ip_protocol=1;
		for(unsigned i=0;i<40;i++)check(ath12k_trace_sample(&budget,&trace)==(i<32));
		trace.ip_protocol=17;
		for(unsigned i=0;i<20;i++)check(ath12k_trace_sample(&budget,&trace)==(i<16));
		check(budget.seen[0]==100&&budget.seen[1]==40&&budget.seen[2]==20);
	}
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	for(unsigned chip=0;chip<2;chip++){
		params=*ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		config=*params.dp,config.rx_buffers=512,params.dp=&config,ar.hw=&params;
		check(!prepare(&ar,&dp));
		uint64_t programmed[ATH12K_DP_PEER_TIDS]={0};
		for(unsigned tid=0;tid<ATH12K_DP_PEER_TIDS;tid++){
			static struct ath12k_wmi_command command;
			dma_addr_t queue;
			uint32_t wire[11];
			check(!ath12k_dp_reorder(dp,tid,&queue));
			check(!ath12k_wmi_peer_reorder(&command,0,(uint8_t[]){2,1,2,3,4,5},tid,queue));
			check(command.length==sizeof(wire));
			memcpy(wire,command.data,sizeof(wire));
			check(le32toh(wire[5])==tid&&le32toh(wire[8])==tid);
			programmed[tid]=le32toh(wire[6])|((uint64_t)le32toh(wire[7])<<32);
			check(programmed[tid]&&programmed[tid]==queue&&!(queue&127));
		}
		struct capture capture={0};
		dp->receive=receive,dp->receive_context=&capture;
		const struct ath12k_rx_layout*l=dp->config->rx_layout;
		struct ath12k_ring*ring=&dp->ring[ATH12K_DP_REO];
		for(unsigned tid=0;tid<ATH12K_DP_PEER_TIDS;tid++){
			struct ath12k_packet*p=&dp->rx->packet[0];
			entry(ring,p->dma,p->cookie,6);
			put32(p->cpu,l->msdu-l->tag_bytes,197U<<1);
			put32(p->cpu,l->mpdu-l->tag_bytes,194U<<1);
			put32(p->cpu,l->msdu+40,(BIT(12)|BIT(13))<<16);
			put32(p->cpu,l->msdu+72,64),put32(p->cpu,l->msdu+76,1U<<8);
			put32(p->cpu,l->msdu+120,tid==16?BIT(6):0);
			put32(p->cpu,l->msdu+124,BIT(31));
			put32(p->cpu,l->mpdu+l->info2,(6U<<2)|((tid&15)<<15));
			put32(p->cpu,l->mpdu+l->info4,BIT(9)|BIT(18));
			put32(p->cpu,l->mpdu+l->queue,programmed[tid]);
			put32(p->cpu,l->mpdu+l->queue_hi,(programmed[tid]>>32)|(tid<<8));
			uint8_t*data=p->cpu+l->size;
			data[0]=tid==16?8:0x88,data[1]=0x42,data[4]=2,data[24]=tid&15;
			check(!ath12k_dp_rx_poll(dp,100+tid));
			check(capture.calls==tid+1&&capture.tid==tid&&capture.decrypted);
			check(capture.queue&&capture.queue==dp->reorder[tid].dma&&capture.queue_number==tid);
			check(dp->rx_tid[tid]==1&&!dp->rx_dropped&&!dp->rx_null_recovered);
			*(uint32_t*)dp->ring[ATH12K_DP_REFILL].remote.cpu=htole32(dp->ring[ATH12K_DP_REFILL].position);
		}
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	for(unsigned chip=0;chip<2;chip++){
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		check(!prepare(&ar,&dp));
		dma_addr_t queue,previous=0;
		static const unsigned access[]={0,1,1,0,2,2,3,3,3,3,3,3,3,3,3,3,3};
		check(ath12k_dp_reorder(dp,17,&queue)==EINVAL&&!dp->num_reorder);
		for(unsigned i=0;i<ARRAY_SIZE(dp->reorder);i++){
			unsigned tid=i%17,ac=access[tid];
			check(!ath12k_dp_reorder(dp,tid,&queue)&&queue!=previous&&!(queue&127));
			uint32_t*words=dp->reorder[i].cpu;
			check(le32toh(words[0])==0xddbeef84&&le32toh(words[1])==tid);
			check(le32toh(words[2])==(BIT(0)|BIT(1)|(ac<<5)|(tid==16?BIT(8):BIT(11))|BIT(27))&&!words[3]);
			check(dp->reorder[i].size==(tid==16?128U:512U));
			if(tid!=16)check(le32toh(words[32])==0xadbeef94&&
				le32toh(words[64])==0xbdbeef94&&le32toh(words[96])==0xcdbeef94);
			previous=queue;
		}
		check(ath12k_dp_reorder(dp,0,&queue)==ENOSPC&&dp->num_reorder==ARRAY_SIZE(dp->reorder));
		check(ath12k_dp_free(&dp,false)==EBUSY&&dp->reorder[0].cpu);
		struct ath12k_ring*command=&dp->ring[ATH12K_DP_COMMAND];
		struct ath12k_ring*status=&dp->ring[ATH12K_DP_STATUS];
		unsigned number;
		check(ath12k_dp_replay(dp,1,true,&number)==ENOENT&&!number);
		for(unsigned i=0;i<17;i++)for(unsigned enable=0;enable<2;enable++){
			dma_addr_t dma=dp->reorder[i].dma;
			unsigned pos=command->position;
			check(!ath12k_dp_replay(dp,dma,enable,&number)&&number==pos/command->layout.words+1);
			uint32_t*desc=(uint32_t*)command->desc.cpu+pos,*body=desc+dp->config->command_header;
			check(le32toh(desc[0])==0x92a6&&le32toh(body[0])==(number|0x10000));
			check(le32toh(body[1])==(uint32_t)dma&&le32toh(body[2])==((dma>>32)|0x62880000));
			check(le32toh(body[3])==(enable?0x08000000U:0)&&le32toh(body[4])==(enable?0x400U:0));
			check(!body[5]&&!body[6]&&!body[7]&&!body[8]);
			check(ath12k_dp_replay_status(dp,number)==EAGAIN);
			uint32_t*reply=entry(status,0,0,0);
			reply[0]=htole32((172U<<1)|((chip?12U:8U)<<10));
			reply[dp->config->status_header]=htole32(number);
			check(!ath12k_dp_replay_status(dp,number));
			*(uint32_t*)command->remote.cpu=htole32(command->position);
		}
		for(unsigned phase=0;phase<6;phase++){
			check(!ath12k_dp_replay(dp,dp->reorder[0].dma,true,&number));
			uint32_t*reply=entry(status,0,0,0);
			reply[0]=htole32((172U<<1)|((chip?12U:8U)<<10));
			reply[dp->config->status_header]=htole32(number|((phase<3?phase+1:0)<<26));
			if(phase==3)reply[0]=htole32(172U<<1);
			if(phase==4)reply[0]=htole32((171U<<1)|(12U<<10));
			if(phase==5)reply[dp->config->status_header]=htole32(number+1);
			check(ath12k_dp_replay_status(dp,number)==(phase<3?EIO:EPROTO));
			*(uint32_t*)command->remote.cpu=htole32(command->position);
		}
		struct ath12k_ring*ring=&dp->ring[ATH12K_DP_REFILL];
		struct ath12k_packet*first=&dp->rx->packet[0];
		unsigned first_cookie=first->cookie,posted=ring->count-1;
		check(dp->rx_posted==posted);
		*(uint32_t*)ring->remote.cpu=0;
		/* Firmware draining refill entries does not complete their packets. */
		for(unsigned mac=0;mac<dp->config->num_mac;mac++){
			unsigned left=dp->config->rx_mac_entries;
			while(left){
				unsigned n=MIN(left,ring->count-1);
				unsigned tail=le32toh(*(uint32_t*)ring->remote.cpu);
				*(uint32_t*)ring->remote.cpu=htole32((tail+n*ring->layout.words)%ring->total);
				check(!ath12k_dp_rx_poll(dp,100));
				posted+=n,left-=n;
				check(dp->rx_posted==posted);
				check(!ath12k_packet_lookup(dp->rx,first_cookie,first->dma,&found)&&found==first);
			}
		}
		check(posted<dp->rx->count);
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	for(unsigned chip=0;chip<2;chip++)for(unsigned phase=0;phase<4;phase++){
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		const struct ath12k_rx_layout*l=ar.hw->dp->rx_layout;
		uint8_t frame[64]={8,2},output[64];
		struct ath12k_rx_info info;
		struct ieee80211_rx_status status;
		size_t length;

		memset(buffer,0,sizeof(buffer));
		bool raw=phase&1;
		memcpy(frame+24,"\xaa\xaa\3\0\0\0\x88\x8e",8);
		frame[32]=2,frame[33]=3;
		put32(buffer,l->msdu-l->tag_bytes,197U<<1);
		put32(buffer,l->mpdu-l->tag_bytes,194U<<1);
		put32(buffer,l->msdu+40,(BIT(12)|BIT(13))<<16);
		put32(buffer,l->msdu+72,sizeof(frame)+(raw?4:0));
		put32(buffer,l->msdu+76,raw?0:1U<<8);
		put32(buffer,l->msdu+100,(2412U<<16)|1);
		put32(buffer,l->msdu+124,BIT(31)|(phase&2?BIT(10):0));
		put32(buffer,l->mpdu+l->info2,6U<<2);
		put32(buffer,l->mpdu+l->info4,BIT(9));
		put32(buffer,l->mpdu+l->info5,255);
		put32(buffer,l->mpdu+l->pn,~0U);
		memcpy(buffer+l->size,frame,sizeof(frame));
		check(!ath12k_rx_decode(l,buffer,sizeof(buffer),&info));
		check(!info.encrypted&&!info.decrypted&&info.key==255);
		ath12k_rx_status(&info,&status);
		check(!status.flag&&status.freq==2412);
		check(!ath12k_rx_mpdu(&info,output,sizeof(output),&length));
		check(length==sizeof(frame)&&!memcmp(frame,output,sizeof(frame)));
	}
	{
		/* Group TKIP: an 8 byte IV ahead, Michael MIC and ICV behind the payload. */
		uint8_t frame[24+8+16+12+4]={8,2},output[64];
		struct ath12k_rx_info info={.data=frame,.length=sizeof(frame),.cipher=4,.key=1,.tid=16,
			.encrypted=true,.decrypted=true,.multicast=true,.first=true,.last=true};
		size_t length;
		frame[4]=1;
		memcpy(frame+32,"\xaa\xaa\3\0\0\0\x88\xb5payload!",16);
		check(!ath12k_rx_mpdu(&info,output,sizeof(output),&length));
		check(length==24+16&&!memcmp(output,frame,24)&&!memcmp(output+24,frame+32,16));
		info.multicast=false;
		check(ath12k_rx_mpdu(&info,output,sizeof(output),&length)==ENOTSUP);
		info.multicast=true;
		info.cipher=6;
		check(!ath12k_rx_mpdu(&info,output,sizeof(output),&length)&&length==24+16+4);
	}
	for(unsigned chip=0;chip<2;chip++)for(unsigned phase=0;phase<2;phase++){
		/* A Michael mismatch survives decoding only on a decrypted TKIP group frame. */
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		const struct ath12k_rx_layout*l=ar.hw->dp->rx_layout;
		struct ath12k_rx_info info;
		struct ieee80211_rx_status status;
		memset(buffer,0,sizeof(buffer));
		put32(buffer,l->msdu-l->tag_bytes,197U<<1);
		put32(buffer,l->mpdu-l->tag_bytes,194U<<1);
		put32(buffer,l->msdu+40,(BIT(12)|BIT(13))<<16);
		put32(buffer,l->msdu+72,64);
		put32(buffer,l->msdu+100,(2412U<<16)|1);
		put32(buffer,l->msdu+120,BIT(28)|BIT(2));
		put32(buffer,l->msdu+124,BIT(31));
		put32(buffer,l->mpdu+l->info2,(phase?6U:4U)<<2);
		put32(buffer,l->mpdu+l->info4,BIT(9)|BIT(18));
		put32(buffer,l->mpdu+l->info5,1);
		put32(buffer,l->mpdu+l->pn,5);
		if(phase){
			check(ath12k_rx_decode(l,buffer,sizeof(buffer),&info)==EBADMSG);
			continue;
		}
		check(!ath12k_rx_decode(l,buffer,sizeof(buffer),&info));
		check(info.mic_error&&info.decrypted&&info.cipher==4&&info.multicast&&info.pn==5);
		ath12k_rx_status(&info,&status);
		check((status.flag&IEEE80211_RX_MMIC_ERROR)&&status.keyidx==1);
	}
	for(unsigned chip=0;chip<2;chip++)for(unsigned phase=0;phase<8;phase++){
		params=*ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		config=*params.dp,config.rx_buffers=512,params.dp=&config,ar.hw=&params;
		check(!prepare(&ar,&dp));
		check(dp->rx_active&&dp->rx_posted==512);
		check(ath12k_packet_reserve(dp->rx,&found)==ENOSPC&&!found);
		check(ath12k_dp_free(&dp,false)==EBUSY&&dp->rx->published);
		struct ath12k_packet*p=&dp->rx->packet[0];
		unsigned old_cookie=p->cookie;
		dma_addr_t dma=p->dma;
		if(phase<2||phase==5){
			struct ath12k_ring*ring=&dp->ring[ATH12K_DP_REO];
			entry(ring,dma,old_cookie,6);
			check(!ath12k_dp_rx_poll(dp,100)&&!ring->position&&dp->rx_posted==512);
			check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found)&&found==p);
			if(phase==1){
				check(ath12k_dp_rx_poll(dp,1100)==ETIMEDOUT&&!ring->position&&dp->rx_posted==512);
				check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found));
			}else{
				const struct ath12k_rx_layout*l=dp->config->rx_layout;
				struct capture capture={.rollback=phase==5?ring:NULL};
				put32(p->cpu,0,197U<<1);
				put32(p->cpu,l->mpdu-l->tag_bytes,194U<<1);
				put32(p->cpu,l->msdu+40,(BIT(12)|BIT(13))<<16);
				put32(p->cpu,l->msdu+72,64);
				put32(p->cpu,l->msdu+76,1U<<8);
				put32(p->cpu,l->msdu+100,(5180U<<16)|36);
				put32(p->cpu,l->msdu+124,BIT(31)|BIT(10));
				memset(p->cpu+l->size,0xa5,64);
				dp->receive=receive,dp->receive_context=&capture;
				if(phase==5){
					check(ath12k_dp_rx_poll(dp,200)==EIO&&!ring->position&&dp->rx_posted==511);
					check(dp->ring[ATH12K_DP_REFILL].position==1024&&capture.calls==1);
					check(((uint8_t*)p->cpu)[l->size]==0xa5);
					check(ath12k_packet_lookup(dp->rx,old_cookie,dma,&found)==EBADMSG);
					struct ath12k_packet*other=&dp->rx->packet[1];
					check(!ath12k_packet_lookup(dp->rx,other->cookie,other->dma,&found));
				}else{
					check(!ath12k_dp_rx_poll(dp,200)&&ring->position==8&&dp->rx_posted==512);
					check(capture.calls==1&&capture.length==64&&capture.frequency==5180);
					check(capture.data[0]==0xa5&&capture.data[63]==0xa5&&dp->rx_packets==1);
					check(p->cookie!=old_cookie&&!memcmp(p->cpu,(uint8_t[64]){0},64));
					check(ath12k_packet_lookup(dp->rx,old_cookie,dma,&found)==EBADMSG);
					entry(ring,dma,old_cookie,6);
					check(ath12k_dp_rx_poll(dp,300)==EBADMSG&&ring->position==8&&dp->rx_posted==512);
					check(!ath12k_packet_lookup(dp->rx,p->cookie,dma,&found));
				}
			}
		}else if(phase>=6){
			struct ath12k_ring*ring=&dp->ring[phase==6?ATH12K_DP_EXCEPTION:ATH12K_DP_RX_RELEASE];
			uint32_t*desc=entry(ring,dma,old_cookie,6);
			if(phase==7)desc[2]=htole32(1);
			check(!ath12k_dp_rx_poll(dp,100)&&ring->position==8&&dp->rx_posted==512);
			check(dp->rx_dropped==1&&!dp->rx_packets&&p->cookie!=old_cookie);
		}else{
			struct ath12k_ring*ring=&dp->ring[ATH12K_DP_RX_ERROR];
			struct ath12k_ring*release=&dp->ring[ATH12K_DP_RELEASE];
			uint32_t*link=dp->banks[0].cpu;
			link[8]=htole32(dma),link[9]=htole32((dma>>32)|(6U<<8)|(old_cookie<<12));
			uint32_t*error_entry=entry(ring,dp->banks[0].dma,1,1);
			error_entry[6]=htole32(3U<<2);
			if(phase==2){
				struct ath12k_packet*unused=&dp->rx->packet[1];
				unsigned unused_cookie=unused->cookie;
				link[16]=htole32(unused->dma);
				link[17]=htole32((unused->dma>>32)|(6U<<8)|(unused_cookie<<12));
				release->position=(release->count-1)*release->layout.words;
				check(!ath12k_dp_rx_poll(dp,100)&&!ring->position&&dp->rx_posted==512);
				check(!dp->rx_error_codes[3]);
				check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found));
				*(uint32_t*)release->remote.cpu=htole32(release->position);
				check(!ath12k_dp_rx_poll(dp,200)&&ring->position==8&&dp->rx_posted==512);
				check(dp->rx_error_codes[3]==1);
				uint32_t*returned=(uint32_t*)release->desc.cpu+(release->count-1)*release->layout.words;
				check(le32toh(returned[0])==(uint32_t)dp->banks[0].dma&&le32toh(returned[2])==68);
				check(dp->rx_dropped==1&&p->cookie!=old_cookie);
				check(!ath12k_packet_lookup(dp->rx,unused_cookie,unused->dma,&found));
				*(uint32_t*)release->remote.cpu=htole32(release->position);
				link[8]=htole32(dma),link[9]=htole32((dma>>32)|(6U<<8)|(p->cookie<<12));
				link[1]=htole32(dp->banks[0].dma);
				link[2]=htole32((dp->banks[0].dma>>32)|(1U<<8)|(1U<<12));
				entry(ring,dp->banks[0].dma,1,1);
				check(ath12k_dp_rx_poll(dp,300)==EBADMSG&&ring->position==8&&dp->rx_posted==512);
				check(!ath12k_packet_lookup(dp->rx,p->cookie,dma,&found));
			}else{
				if(phase==3)link[8]=htole32(dma+1);
				else link[12]=link[8],link[13]=link[9];
				check(ath12k_dp_rx_poll(dp,100)==EBADMSG&&!ring->position&&!release->position);
				check(dp->rx_posted==512&&!dp->rx_dropped);
				check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found));
			}
		}
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	for(unsigned chip=0;chip<2;chip++){
		params=*ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		config=*params.dp,config.rx_buffers=512,params.dp=&config,ar.hw=&params;
		check(!ath12k_dp_alloc(&ar,&dp));
		check(!ath12k_dp_program(dp,0x17a50040,7,0,1));
		dp->htt_version=true;
		struct ath12k_ring*ring=&dp->ring[ATH12K_DP_REFILL];
		ring->layout.firmware=false;
		ring->layout.doorbell=0x2000000;
		check(ath12k_dp_rx_start(dp)==EINVAL&&!dp->rx_posted&&
			ring->position==ring->layout.words);
		struct ath12k_packet*p=&dp->rx->packet[0];
		check(ath12k_packet_lookup(dp->rx,p->cookie,p->dma,&found)==EBADMSG);
		for(unsigned i=0;i<dp->rx->count;i++){
			check(!ath12k_packet_reserve(dp->rx,&found));
			if(found==p)break;
			check(!ath12k_packet_cancel(dp->rx,found->cookie));
		}
		check(found==p);
		check(!ath12k_packet_cancel(dp->rx,p->cookie));
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	for(unsigned chip=0;chip<2;chip++)for(unsigned phase=0;phase<19;phase++){
		params=*ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		config=*params.dp,config.rx_buffers=512,params.dp=&config,ar.hw=&params;
		check(!prepare(&ar,&dp));
		struct capture capture={0};
		dp->receive=receive,dp->receive_context=&capture;
		struct ath12k_packet*p=&dp->rx->packet[0];
		const struct ath12k_rx_layout*l=dp->config->rx_layout;
		unsigned old_cookie=p->cookie;
		bool exception=phase>=13&&phase<16,raw=phase==1;
		struct ath12k_ring*ring=&dp->ring[exception?ATH12K_DP_EXCEPTION:ATH12K_DP_RX_RELEASE];
		uint32_t*desc=entry(ring,p->dma,old_cookie,6);
		desc[2]=htole32(0xa),desc[5]=htole32(3),desc[7]=htole32(0x18300b00);
		if(exception)desc[7]=0;
		put32(p->cpu,0,197U<<1),put32(p->cpu,l->mpdu-l->tag_bytes,194U<<1);
		put32(p->cpu,l->msdu+40,(BIT(12)|BIT(13))<<16);
		put32(p->cpu,l->msdu+72,raw?60:64),put32(p->cpu,l->msdu+76,raw?0:1U<<8);
		put32(p->cpu,l->msdu+100,(2412U<<16)|1),put32(p->cpu,l->msdu+124,BIT(31));
		put32(p->cpu,l->msdu+120,raw?BIT(2):0);
		put32(p->cpu,l->mpdu+l->info2,6U<<2),put32(p->cpu,l->mpdu+l->info4,BIT(9)|BIT(18));
		put32(p->cpu,l->mpdu+l->info5,raw?1:0),put32(p->cpu,l->mpdu+l->pn,2);
		uint8_t*data=p->cpu+l->size;
		memset(data,0,64),data[0]=raw?8:0x88,data[1]=0x42,data[4]=raw?1:2;
		if(raw)memcpy(data+32,"\xaa\xaa\3\0\0\0\x88\xb5payload!",16);
		if(phase==2||phase==11)desc[2]=htole32(0xa|(11U<<26));
		if(phase==3)desc[2]=htole32(1|(3U<<19));
		if(phase==4)desc[2]=htole32(0xa|BIT(24));
		if(phase==5)desc[2]=htole32(3);
		if(phase==6)desc[5]=htole32(7);
		if(phase==7)put32(p->cpu,l->msdu+124,0);
		if(phase==8)put32(p->cpu,l->msdu+72,2048);
		if(phase==9)put32(p->cpu,l->msdu+120,BIT(28));
		if(phase==10)put32(p->cpu,l->msdu+40,0);
		if(phase==11)desc[7]=0;
		if(phase==12)desc[7]=htole32(0x18300b01);
		if(phase==14)desc[7]=htole32(11U<<3);
		if(phase==15)desc[7]=htole32(1U<<1);
		/* RXDMA code 4: a TKIP group frame that failed Michael goes up flagged. */
		if(phase>=16){
			desc[2]=htole32(1|(4U<<19));
			put32(p->cpu,l->msdu+120,(phase!=17?BIT(28):0)|BIT(2));
			/* As mainline, a Michael failure is taken whole even without first and last. */
			if(phase==18)put32(p->cpu,l->msdu+40,0);
			put32(p->cpu,l->mpdu+l->info2,4U<<2);
		}
		bool deliver=phase<2||phase==12||phase==13||phase==16||phase==18;
		check(!ath12k_dp_rx_poll(dp,100)&&ring->position==8&&dp->rx_posted==512);
		check(capture.calls==deliver&&dp->rx_packets==deliver&&dp->rx_null_recovered==(deliver&&phase<16));
		check(dp->rx_dropped==!deliver&&p->cookie!=old_cookie);
		if(deliver){
			check(capture.decrypted&&capture.cipher==(phase>=16?4:6)&&capture.pn==2&&capture.key==raw);
			check(capture.frequency==2412&&capture.tid==0&&capture.data[0]==(raw?8:0x88));
			unsigned flags=IEEE80211_RX_DECRYPTED|IEEE80211_RX_PN_VALID|IEEE80211_RX_IV_STRIPPED|
				IEEE80211_RX_MIC_STRIPPED|IEEE80211_RX_MMIC_STRIPPED;
			if(phase>=16)
				flags|=IEEE80211_RX_MMIC_ERROR;
			else if(!raw)
				flags|=IEEE80211_RX_PN_VALIDATED;
			check(capture.status.flag==flags);
			check(capture.status.keyidx==raw&&capture.status.pn==2&&capture.status.freq==2412);
		}
		if(phase==2||phase==11||phase==14)check(dp->rx_reo_errors[11]==1&&!dp->rx_reo_errors[0]);
		else if(phase==3)check(dp->rx_rxdma_errors[3]==1&&!dp->rx_reo_errors[0]);
		else if(phase==4||phase==5||phase==15)check(dp->rx_release_other==1&&!dp->rx_reo_errors[0]);
		else if(phase>=16)check(dp->rx_rxdma_errors[4]==1&&!dp->rx_reo_errors[0]);
		else check(dp->rx_reo_errors[0]==1);
		if(phase==3){
			for(unsigned i=0;i<10;i++){
				desc=entry(ring,p->dma,p->cookie,6),desc[2]=htole32(1|(3U<<19));
				check(!ath12k_dp_rx_poll(dp,200+i)&&dp->rx_posted==512);
			}
			check(dp->rx_rxdma_errors[3]==11&&dp->rx_errors_logged==8&&dp->rx_dropped==11);
		}
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	log_info("ath12k RX ownership self-test: %u checks passed",checks);
	r=0;
out:
	if(dp){int cleanup=ath12k_dp_free(&dp,true);if(cleanup)return cleanup;}
	free(ar.bar);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_rx,"ath12k-rx","ath12k RX DMA ownership and error backpressure",rx_selftest,SELFTEST_DEFAULT);
