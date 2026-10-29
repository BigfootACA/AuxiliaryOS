/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-dp-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/dp.h"

static uint32_t word(const void*buffer,size_t offset){
	uint32_t value;
	memcpy(&value,buffer+offset,4);
	return le32toh(value);
}

static void put32(void*buffer,size_t offset,uint32_t value){
	value=htole32(value);
	memcpy(buffer+offset,&value,4);
}

static void reo_reply(struct ath12k_dp*dp,unsigned tag,unsigned number,unsigned length,unsigned status){
	struct ath12k_ring*ring=&dp->ring[ATH12K_DP_STATUS];
	uint32_t*desc=(uint32_t*)ring->desc.cpu+ring->position;
	memset(desc,0,ring->layout.words*4);
	desc[0]=htole32((tag<<1)|((length+(dp->config->status_header-dp->config->command_header)*4)<<10));
	desc[dp->config->status_header]=htole32(number|(status<<26));
	for(unsigned i=1;i<26;i++)desc[dp->config->status_header+i]=htole32(0x100+i);
	*(uint32_t*)ring->remote.cpu=htole32((ring->position+ring->layout.words)%ring->total);
}

struct sring_fixture{unsigned count;struct ath12k_htt_sring ring;};
static void stats_received(void*context,unsigned tag,const void*data,size_t length){
	unsigned*count=context;
	(void)tag;(void)data;(void)length;
	(*count)++;
}
static void sring_received(void*context,const struct ath12k_htt_sring*ring){
	struct sring_fixture*f=context;
	f->count++,f->ring=*ring;
}

static int dp_selftest(void){
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_dp*dp=NULL;
	struct ath12k_dp_config bad;
	struct ath12k_hw_params params;
	struct ath12k_ring_layout layout;
	uint32_t value;
	uint8_t packet[80];
	static uint8_t frame[2048];
	struct ath12k_rx_info info;
	size_t length;
	unsigned count,checks=0;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev,.bar_size=1U<<20};
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	spinlock_init(&ar.window_lock);
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	{
		const uint64_t cookie=0x1234567827000001ULL;
		struct ath12k_htt_stats stats={.cookie=cookie,.pending=true},saved=stats;
		struct sring_fixture fixture={0};
		uint8_t storage[81]={0},*reply=storage+1;
		unsigned start=checks;
		check(ath12k_htt_sring_request(8,cookie,packet,sizeof(packet),&length)==EINVAL&&!length);
		check(ath12k_htt_sring_request(1,0,packet,sizeof(packet),&length)==EINVAL&&!length);
		check(ath12k_htt_sring_request(1,cookie,packet,31,&length)==EMSGSIZE&&!length);
		check(!ath12k_htt_sring_request(0,cookie,packet,sizeof(packet),&length)&&length==32);
		check(word(packet,0)==0x000f0110&&word(packet,24)==0x27000001&&word(packet,28)==0x12345678);
		for(unsigned i=1;i<6;i++)check(!word(packet,i*4));
		check(!ath12k_htt_sring_request(7,cookie,reply,32,&length)&&word(reply,0)==0x000f8010);
		memset(reply,0,80);
		put32(reply,0,0x1c),put32(reply,4,(uint32_t)cookie),put32(reply,8,cookie>>32);
		put32(reply,12,15|BIT(11)|(40U<<16)),put32(reply,16,27|(36U<<12));
		put32(reply,20,0x0102a901),put32(reply,24,0x91bec000),put32(reply,28,0x1234);
		put32(reply,32,2048),put32(reply,36,8),put32(reply,40,0x06000200);
		put32(reply,44,0x02000100),put32(reply,48,0x00040003),put32(reply,52,0x01000020);
		check(ath12k_htt_sring_event(&stats,reply,15,sring_received,&fixture)==EBADMSG);
		put32(reply,0,0x1d);
		check(ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture)==EPROTO);
		put32(reply,0,0x1c),put32(reply,8,0x12345679);
		check(ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture)==ENOENT);
		check(stats.cookie==cookie&&stats.pending&&!stats.done&&!stats.messages&&!stats.bytes&&!stats.records&&!stats.status&&!fixture.count);
		put32(reply,8,cookie>>32),put32(reply,12,14|BIT(11)|(40U<<16));
		check(ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture)==EPROTO);
		put32(reply,12,15|(4U<<8)|BIT(11)|(40U<<16));
		check(ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture)==EBADMSG);
		put32(reply,12,15|BIT(11)|(40U<<16));
		check(ath12k_htt_sring_event(&stats,reply,55,sring_received,&fixture)==EBADMSG);
		check(ath12k_htt_sring_event(&stats,reply,57,sring_received,&fixture)==EBADMSG);
		put32(reply,12,15|BIT(11)|(39U<<16)),put32(reply,16,27|(35U<<12));
		check(ath12k_htt_sring_event(&stats,reply,55,sring_received,&fixture)==EBADMSG);
		put32(reply,12,15|BIT(11)|(44U<<16)),put32(reply,16,27|(36U<<12));
		put32(reply,56,99|(4U<<12));
		check(ath12k_htt_sring_event(&stats,reply,60,sring_received,&fixture)==EBADMSG);
		check(stats.cookie==cookie&&stats.pending&&!stats.done&&!stats.messages&&!stats.bytes&&!stats.records&&!stats.status&&!fixture.count);
		put32(reply,12,15|BIT(11)|(40U<<16));
		check(!ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture));
		check(stats.done&&!stats.pending&&stats.messages==1&&stats.records==1&&!stats.status&&stats.bytes==56);
		check(fixture.count==1&&fixture.ring.base==0x123491bec000ULL&&fixture.ring.identity==0x0102a901);
		check(fixture.ring.size==2048&&fixture.ring.entry_size==8&&fixture.ring.available==0x06000200);
		check(fixture.ring.head_tail==0x02000100&&fixture.ring.empty_full==0x00040003&&fixture.ring.prefetch_tail==0x01000020);
		check(ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture)==ENOENT&&fixture.count==1);
		stats=saved,fixture.count=0;
		put32(reply,12,15|(1U<<8)|(40U<<16));
		check(!ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture)&&stats.pending&&!stats.done);
		put32(reply,12,15|BIT(11)|(4U<<16)),put32(reply,16,99);
		check(!ath12k_htt_sring_event(&stats,reply,20,sring_received,&fixture));
		check(stats.done&&!stats.pending&&stats.status==1&&stats.messages==2&&stats.records==1&&fixture.count==1);
		for(unsigned status=2;status<=3;status++){
			stats=saved,fixture.count=0;
			put32(reply,12,15|(status<<8)|BIT(11));
			check(!ath12k_htt_sring_event(&stats,reply,16,sring_received,&fixture));
			check(stats.status==status&&stats.done&&!stats.pending&&!fixture.count&&!stats.records);
		}
		stats=saved,fixture.count=0;
		put32(reply,12,15|(2U<<8));
		check(!ath12k_htt_sring_event(&stats,reply,16,sring_received,&fixture)&&stats.pending);
		put32(reply,12,15|BIT(11)|(40U<<16)),put32(reply,16,27|(36U<<12));
		check(!ath12k_htt_sring_event(&stats,reply,56,sring_received,&fixture)&&stats.status==2&&!fixture.count);
		stats=saved,fixture.count=0;
		memmove(reply+25,reply+20,36);
		put32(reply,12,15|BIT(11)|(45U<<16)),put32(reply,16,99|(1U<<12));
		reply[20]=0xa5,put32(reply,21,27|(36U<<12));
		check(!ath12k_htt_sring_event(&stats,reply,61,sring_received,&fixture)&&fixture.count==1);
		check(fixture.ring.base==0x123491bec000ULL&&fixture.ring.head_tail==0x02000100);
		stats=saved,stats.messages=ATH12K_HTT_STATS_MAX_MESSAGES;
		check(ath12k_htt_sring_event(&stats,reply,61,sring_received,&fixture)==EOVERFLOW);
		stats=saved,stats.bytes=ATH12K_HTT_STATS_MAX_BYTES-60;
		check(ath12k_htt_sring_event(&stats,reply,61,sring_received,&fixture)==EOVERFLOW);
		stats=saved,put32(reply,12,15);
		for(unsigned i=0;i<ATH12K_HTT_STATS_MAX_MESSAGES;i++)
			check(!ath12k_htt_sring_event(&stats,reply,16,NULL,NULL));
		check(ath12k_htt_sring_event(&stats,reply,16,NULL,NULL)==EOVERFLOW&&stats.pending&&!stats.done);
		log_info("ath12k SRING ABI synthetic: %u checks passed",checks-start);
	}
	{
		const uint64_t cookie=0x1234567800000029ULL;
		uint32_t reply[10]={0};
		unsigned received=0;
		struct ath12k_htt_stats stats={.cookie=cookie,.type=41,.pending=true},saved=stats;
		check(!ath12k_htt_stats_request(1,41,cookie,packet,sizeof(packet),&length)&&word(packet,0)==0x290210);
		put32(reply,0,0x1c),put32(reply,4,(uint32_t)cookie),put32(reply,8,cookie>>32);
		put32(reply,12,41|BIT(11)|(24U<<16)),put32(reply,16,132|(20U<<12));
		for(unsigned n=0;n<sizeof(reply);n++)
			check(ath12k_htt_stats_event(&stats,reply,n,stats_received,&received)!=0&&!received&&!memcmp(&stats,&saved,sizeof(stats)));
		check(!ath12k_htt_stats_event(&stats,reply,sizeof(reply),stats_received,&received)&&received==1&&stats.records==1&&stats.done);
		stats=saved,received=0,put32(reply,16,132|(16U<<12));
		check(ath12k_htt_stats_event(&stats,reply,sizeof(reply),stats_received,&received)==EBADMSG&&!received&&!memcmp(&stats,&saved,sizeof(stats)));
	}
	{
		const uint64_t cookie=0x1234567800000002ULL;
		uint32_t reply[86]={0};
		struct ath12k_htt_stats stats={.cookie=cookie,.type=2,.pending=true},saved=stats;
		unsigned received=0,start=checks;
		check(!ath12k_htt_stats_request(1,2,cookie,packet,sizeof(packet),&length)&&word(packet,0)==0x20210);
		check(ath12k_htt_stats_request(1,11,cookie,packet,sizeof(packet),&length)==EINVAL);
		put32(reply,0,0x1c),put32(reply,4,(uint32_t)cookie),put32(reply,8,cookie>>32);
		put32(reply,12,2|BIT(11)|(324U<<16)),put32(reply,16,28|(320U<<12));
		for(unsigned n=0;n<340;n++){
			stats=saved;
			check(ath12k_htt_stats_event(&stats,reply,n,stats_received,&received)!=0);
			check(!received&&!memcmp(&stats,&saved,sizeof(stats)));
		}
		check(!ath12k_htt_stats_event(&stats,reply,340,stats_received,&received)&&received==1&&stats.done&&stats.records==1);
		stats=saved,received=0;
		put32(reply,12,2|BIT(11)|(328U<<16)),put32(reply,340,27|(36U<<12));
		check(ath12k_htt_stats_event(&stats,reply,344,stats_received,&received)==EBADMSG&&!received&&!memcmp(&stats,&saved,sizeof(stats)));
		put32(reply,12,15|BIT(11)|(324U<<16));
		check(ath12k_htt_stats_event(&stats,reply,340,stats_received,&received)==EPROTO&&!received);
		log_info("ath12k firmware RX stats bounds: %u checks passed",checks-start);
	}
	{
		uint32_t reply[23]={htole32(0x1c),htole32(7),0};
		unsigned start=checks;
		for(unsigned tag=0;tag<4;tag++)for(unsigned n=0;n<=68;n++){
			unsigned type=tag==0?29:tag==1?30:tag==2?77:78,received=0;
			struct ath12k_htt_stats stats={.cookie=7,.type=2,.pending=true},saved=stats;
			put32(reply,12,2|BIT(11)|((n+4)<<16)),put32(reply,16,type|(n<<12));
			int error=ath12k_htt_stats_event(&stats,reply,n+20,stats_received,&received);
			if(n%4||n>64)check(error==EBADMSG&&!received&&!memcmp(&stats,&saved,sizeof(stats)));
			else check(!error&&received==1&&stats.records==1&&stats.done);
		}
		struct ath12k_htt_stats stats={.cookie=7,.type=2,.pending=true},saved=stats;
		unsigned received=0;
		put32(reply,12,2|BIT(11)|(76U<<16)),put32(reply,16,29|(64U<<12)),put32(reply,84,78|(8U<<12));
		check(ath12k_htt_stats_event(&stats,reply,92,stats_received,&received)==EBADMSG&&!received&&!memcmp(&stats,&saved,sizeof(stats)));
		log_info("ath12k firmware error arrays: %u checks passed",checks-start);
	}
	{
		uint32_t remote=8,local=0,descriptor[32]={0},snapshot;
		struct ath12k_ring ring={.ar=&ar,.layout={.words=8,.destination=true},
			.total=32,.count=4,.position=24,.ready=true,
			.desc={.cpu=descriptor},.remote={.cpu=&remote},.local={.cpu=&local}};
		struct ath12k_ring saved=ring;
		check(!ath12k_ring_snapshot(&ring,&snapshot)&&snapshot==8&&!memcmp(&ring,&saved,sizeof(ring)));
		remote=htole32(1);
		check(ath12k_ring_snapshot(&ring,&snapshot)==EBADMSG&&!memcmp(&ring,&saved,sizeof(ring)));
		ring.layout.destination=false,ring.position=8,ring.reaped=0,remote=htole32(16);
		check(ath12k_ring_snapshot(&ring,&snapshot)==EBADMSG&&ring.position==8&&!ring.reaped);
		ring.layout.idle=true;
		check(ath12k_ring_snapshot(&ring,&snapshot)==ENOTSUP);
	}
	struct ath12k_peer_map peer_map;
	uint32_t map[]={htole32(3|(7U<<8)|(42U<<16)),htole32(0x03020102),htole32(0x12340504),htole32(0x789a)};
	check(!ath12k_htt_peer_event(map,12,&peer_map)&&peer_map.mapped&&peer_map.id==42&&peer_map.vdev==7);
	check(!memcmp(peer_map.address,(uint8_t[]){2,1,2,3,4,5},6)&&!peer_map.ast&&!peer_map.hash);
	map[0]=htole32(0x1e|(7U<<8)|(42U<<16));
	check(ath12k_htt_peer_event(map,15,&peer_map)==EBADMSG);
	check(!ath12k_htt_peer_event(map,16,&peer_map)&&peer_map.ast==0x1234&&peer_map.hash==0x789a);
	map[0]=htole32(0x2b|(7U<<8)|(42U<<16));
	check(!ath12k_htt_peer_event(map,16,&peer_map)&&peer_map.ast==0x789a&&!peer_map.hash);
	map[0]=htole32(4|(42U<<16));
	check(!ath12k_htt_peer_event(map,4,&peer_map)&&!peer_map.mapped&&peer_map.id==42);
	map[0]=htole32(0x1f|(42U<<16));
	check(!ath12k_htt_peer_event(map,4,&peer_map)&&!peer_map.mapped);
	map[0]=htole32(9);
	check(ath12k_htt_peer_event(map,16,&peer_map)==ENOENT);
	for(unsigned chip=0;chip<2;chip++){
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		check(ar.hw&&ar.hw->dp);
		const struct ath12k_dp_config*c=ar.hw->dp;
		const struct ath12k_rx_layout*l=c->rx_layout;
		check(l&&l->size==(chip?392U:400U)&&l->msdu==(chip?4U:8U));
		check(l->mpdu==(chip?144U:152U)&&l->header==(chip?264U:272U));
		memset(frame,0,sizeof(frame));
		check(ath12k_rx_decode(l,frame,l->size-1,&info)==EMSGSIZE&&!info.data);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EAGAIN&&!info.data);
		put32(frame,0,197U<<1);
		put32(frame,chip?140:144,194U<<1);
		put32(frame,l->msdu+124,BIT(31)|BIT(10));
		put32(frame,l->msdu+40,(BIT(12)|BIT(13)|BIT(10))<<16);
		put32(frame,l->msdu+72,64);
		put32(frame,l->msdu+76,1U<<8);
		put32(frame,l->msdu+100,(5180U<<16)|36);
		put32(frame,l->mpdu+l->queue,0x34567000);
		put32(frame,l->mpdu+l->queue_hi,0x00000712);
		put32(frame,l->mpdu+l->peer_meta,0x76543210);
		put32(frame,l->mpdu+40,0x002a1234);
		put32(frame,l->mpdu+56,0x004288);
		put32(frame,l->mpdu+92,3);
		memcpy(frame+l->mpdu+66,"\2\3\4\5\6\7",6);
		check(!ath12k_rx_decode(l,frame,sizeof(frame),&info)&&info.length==64);
		check(info.data==frame+l->size+1&&info.first&&info.last&&info.format==1);
		check(info.frequency==5180&&!info.encrypted&&!info.decrypted&&info.cipher==7);
		check(info.queue==0x1234567000ULL&&info.queue_number==7&&info.peer==42&&info.vdev==3);
		check(info.peer_meta==0x76543210&&info.pad==1&&info.frame_control==0x4288);
		check(!memcmp(info.transmitter,"\2\3\4\5\6\7",6)&&!info.multicast);
		uint8_t mpdu[64];size_t copied;
		for(unsigned i=0;i<64;i++)frame[l->size+1+i]=i;
		check(!ath12k_rx_mpdu(&info,mpdu,sizeof(mpdu),&copied)&&copied==64&&!memcmp(mpdu,info.data,64));
		check(ath12k_rx_mpdu(&info,mpdu,63,&copied)==EMSGSIZE&&!copied);
		info.format=0;
		check(!ath12k_rx_mpdu(&info,mpdu,60,&copied)&&copied==60);
		info.format=2;
		check(ath12k_rx_mpdu(&info,mpdu,sizeof(mpdu),&copied)==ENOTSUP&&!copied);
		put32(frame,l->mpdu+l->info4,BIT(9)|BIT(18));
		put32(frame,l->mpdu+l->info2,(6U<<2)|(7U<<15));
		put32(frame,l->mpdu+l->info5,2);
		put32(frame,l->mpdu+l->pn,0x04030201);
		put32(frame,l->mpdu+l->pn+4,0x0605);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+124,BIT(31));
		check(!ath12k_rx_decode(l,frame,sizeof(frame),&info));
		check(info.encrypted&&info.decrypted&&info.cipher==6&&info.tid==7&&info.key==2);
		check(info.key_octet==2);
		check(info.pn==0x060504030201ULL);
		check(!ath12k_rx_mpdu(&info,mpdu,sizeof(mpdu),&copied)&&copied==64);
		info.key=4;
		check(ath12k_rx_mpdu(&info,mpdu,sizeof(mpdu),&copied)==ENOTSUP&&!copied);
		info.key=2,info.format=0;
		check(ath12k_rx_mpdu(&info,mpdu,sizeof(mpdu),&copied)==ENOTSUP&&!copied);
		for(unsigned key=0;key<4;key++){
			uint8_t*raw=frame+l->size+1;
			memset(raw,0,64);
			raw[0]=8,raw[1]=0x42,raw[4]=key?1:2,raw[27]=0x20|(key<<6);
			memcpy(raw+32,"\xaa\xaa\3\0\0\0\x88\xb5payload!",16);
			put32(frame,l->msdu+72,60),put32(frame,l->msdu+76,0);
			put32(frame,l->mpdu+l->info5,key);
			check(!ath12k_rx_decode(l,frame,sizeof(frame),&info)&&info.key==key&&info.decrypted);
			check(!ath12k_rx_mpdu(&info,mpdu,40,&copied)&&copied==40);
			check(!memcmp(mpdu,raw,24)&&!memcmp(mpdu+24,raw+32,16));
			check(ath12k_rx_mpdu(&info,mpdu,39,&copied)==EMSGSIZE&&!copied);
			info.length=39;
			check(ath12k_rx_mpdu(&info,mpdu,sizeof(mpdu),&copied)==EMSGSIZE&&!copied);
		}
		put32(frame,l->msdu+72,64),put32(frame,l->msdu+76,1U<<8);
		put32(frame,l->mpdu+l->info2,(7U<<2)|(7U<<15));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG&&!info.data);
		put32(frame,l->mpdu+l->info2,7U<<15);
		check(!ath12k_rx_decode(l,frame,sizeof(frame),&info)&&info.decrypted&&!info.cipher);
		put32(frame,l->mpdu+l->info2,(15U<<2)|(7U<<15));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->mpdu+l->info2,(6U<<2)|(7U<<15));
		put32(frame,l->mpdu+l->info4,BIT(18));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+76,0),put32(frame,l->msdu+124,BIT(31)|BIT(10));
		check(!ath12k_rx_decode(l,frame,sizeof(frame),&info)&&info.encrypted&&!info.decrypted);
		put32(frame,l->msdu+120,BIT(31));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+120,0),put32(frame,l->msdu+76,1U<<8);
		put32(frame,l->msdu+124,BIT(31));
		put32(frame,l->mpdu+l->info4,BIT(9)|BIT(18));
		check(!ath12k_rx_decode(l,frame,l->size+65,&info));
		check(ath12k_rx_decode(l,frame,l->size+64,&info)==EMSGSIZE);
		put32(frame,l->msdu+124,BIT(31)|(3U<<10));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+124,BIT(31));
		put32(frame,l->msdu+120,BIT(31));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+120,0);
		put32(frame,l->msdu+72,2048);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EMSGSIZE);
		put32(frame,l->msdu+72,64);
		put32(frame,chip?140:144,0);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		check(!ath12k_dp_link_entries(c,&count)&&count==8192);
		check(!ath12k_dp_layout(c,ATH12K_DP_REO,&layout,&count)&&layout.destination&&count==2048);
		check(layout.config==(chip?0xa38500U:0xa384e4U)&&layout.doorbell==0xa3b04c);
		check(!ath12k_dp_layout(c,ATH12K_DP_COMMAND,&layout,&count)&&layout.words==(chip?10U:12U));
		check(!ath12k_dp_layout(c,ATH12K_DP_REFILL,&layout,&count)&&layout.firmware&&layout.id==160&&count==4096);
		check(!ath12k_dp_layout(c,ATH12K_DP_MON_STATUS+1,&layout,&count)&&
			layout.firmware&&!layout.destination&&layout.words==2&&layout.id==193&&count==1024);
		check(!ath12k_dp_layout(c,ATH12K_DP_RX_MAC+1,&layout,&count)&&layout.id==169&&count==(chip?4096U:2048U));
		check(ath12k_dp_layout(c,ATH12K_DP_TX+3,&layout,&count)==ENOENT);
		check(ath12k_dp_layout(c,ATH12K_DP_RING_COUNT,&layout,&count)==EINVAL);
		check(!ath12k_dp_alloc(&ar,&dp));
		check(ath12k_dp_alloc(&ar,&dp)==EBUSY);
		check(dp->link_entries==8192&&dp->num_banks&&dp->banks[0].cpu);
		check(dp->rx&&dp->rx->ready&&dp->rx->count==(chip?16384U:8192U)&&dp->rx->bytes==2048);
		check(!ath12k_pci_write32(&ar,c->reo_base+c->reo_cookie,BIT(19)|BIT(20)|BIT(7)));
		check(!ath12k_pci_write32(&ar,c->wbm_base+0x94,BIT(8)|BIT(1)));
		check(!ath12k_pci_write32(&ar,c->wbm_base+0x90,BIT(0)|BIT(1)|BIT(3)|BIT(16)));
		check(!ath12k_dp_program(dp,0x17a50040,7,0,1)&&dp->ready);
		check(!ath12k_pci_read32(&ar,c->reo_base+c->reo_cookie,&value)&&value==BIT(7));
		check(!ath12k_pci_read32(&ar,c->wbm_base+0x94,&value)&&value==BIT(1));
		check(!ath12k_pci_read32(&ar,c->wbm_base+0x90,&value)&&value==BIT(16));
		check(!ath12k_pci_read32(&ar,c->reo_base+0xc,&value)&&value==0x43214321);
		check(dp->ring[ATH12K_DP_IDLE].position==(dp->link_entries-1)*2);
		uint32_t*desc=dp->ring[ATH12K_DP_IDLE].desc.cpu;
		check(le32toh(desc[0])==(uint32_t)dp->banks[0].dma);
		check(le32toh(desc[1])==((dp->banks[0].dma>>32)|(1U<<8)|(1U<<12)));
		check(!desc[(dp->link_entries-1)*2]&&!desc[(dp->link_entries-1)*2+1]);
		struct ath12k_ring*command=&dp->ring[ATH12K_DP_COMMAND];
		check(le32toh(((uint32_t*)command->desc.cpu)[c->command_header])==1);
		check(le32toh(((uint32_t*)command->desc.cpu)[255*c->command_words+c->command_header])==256);
		{
			unsigned start=checks,number,update;
			dma_addr_t addresses[17];
			struct ath12k_reo_result result;
			for(unsigned tid=0;tid<17;tid++){
				check(!ath12k_dp_reorder(dp,tid,&addresses[tid]));
				check(!(addresses[tid]&127)&&dp->reorder[tid].size==(tid==16?128U:512U));
				check(!ath12k_dp_queue_stats(dp,addresses[tid],&number));
				uint32_t*entry=(uint32_t*)command->desc.cpu+(number-1)*c->command_words;
				check(le32toh(entry[0])==((281U<<1)|((c->command_words-c->command_header)*4<<10)));
				check(le32toh(entry[c->command_header])==(number|BIT(16)));
				check(le32toh(entry[c->command_header+1])==(uint32_t)addresses[tid]);
				check(le32toh(entry[c->command_header+2])==(addresses[tid]>>32));
				for(unsigned j=c->command_header+3;j<c->command_words;j++)check(!entry[j]);
				check(ath12k_dp_queue_stats(dp,addresses[tid],&update)==EBUSY&&!update);
				reo_reply(dp,285,number,104,0);
				check(!ath12k_dp_queue_status(dp,number,&result)&&!result.pending&&result.done&&result.words[25]==0x119);
			}
			for(unsigned n=0;n<104;n++){
				check(!ath12k_dp_queue_stats(dp,addresses[0],&number));
				reo_reply(dp,285,number,n,0);
				check(ath12k_dp_queue_status(dp,number,&result)==EPROTO&&!dp->queue_result.pending&&!dp->queue_result.done);
			}
			check(!ath12k_dp_queue_stats(dp,addresses[0],&number));
			reo_reply(dp,285,number,104,2);
			check(ath12k_dp_queue_status(dp,number,&result)==EIO&&!result.words[3]);
			for(unsigned order=0;order<2;order++){
				check(!ath12k_dp_queue_stats(dp,addresses[0],&number));
				check(!ath12k_dp_replay(dp,addresses[0],true,&update));
				if(!order){
					reo_reply(dp,285,number,104,0);
					check(ath12k_dp_replay_status(dp,update)==EAGAIN&&dp->replay_result.pending);
					check(!ath12k_dp_queue_status(dp,number,&result));
					reo_reply(dp,172,update,8,0);
					check(!ath12k_dp_replay_status(dp,update));
				}else{
					reo_reply(dp,172,update,8,0);
					check(ath12k_dp_queue_status(dp,number,&result)==EAGAIN&&dp->queue_result.pending);
					check(!ath12k_dp_replay_status(dp,update));
					reo_reply(dp,285,number,104,0);
					check(!ath12k_dp_queue_status(dp,number,&result));
				}
			}
			check(!ath12k_dp_queue_stats(dp,addresses[0],&number));
			reo_reply(dp,285,number-1,104,0);
			check(ath12k_dp_queue_status(dp,number,&result)==EAGAIN&&dp->reo_unmatched==1&&dp->queue_result.pending);
			reo_reply(dp,285,number,104,0);
			check(!ath12k_dp_queue_status(dp,number,&result));
			log_info("ath12k REO query demultiplex: %u checks passed",checks-start);
		}
		check(ath12k_dp_free(&dp,false)==EBUSY&&dp&&dp->banks[0].cpu);
		check(!ath12k_dp_program(dp,0x17a50040,7,0,1));
		check(ath12k_dp_program(dp,0x17a50040,8,0,1)==EBUSY);
		check(!ath12k_htt_version_request(packet,sizeof(packet),&length)&&length==8);
		check(!word(packet,0)&&word(packet,4)==0x20405);
		check(ath12k_htt_version_request(packet,7,&length)==EMSGSIZE&&!length);
		check(ath12k_htt_ring_command(dp,ATH12K_DP_REFILL,packet,sizeof(packet),&length)==ENOTCONN);
		value=htole32(0x020100);
		check(ath12k_htt_event(dp,&value,4)==ENOTSUP&&!dp->htt_version);
		value=htole32(0x030100);
		check(ath12k_htt_event(dp,&value,3)==EBADMSG&&!dp->htt_version);
		check(!ath12k_htt_event(dp,&value,4)&&dp->htt_major==3&&dp->htt_minor==1);
		check(ath12k_htt_event(dp,&value,4)==EPROTO);
		check(!ath12k_htt_rx_filter(dp,0,packet,sizeof(packet),&length)&&length==68);
		check(word(packet,0)==0x1400010c&&word(packet,4)==2048);
		check(!word(packet,8)&&!word(packet,12)&&word(packet,16)==BIT(24));
		check(word(packet,20)==(BIT(18)|BIT(21)|BIT(24))&&word(packet,24)==13);
		check(word(packet,28)==((chip?392U:400U)|((chip?264U:272U)<<16)));
		check(word(packet,32)==((chip?140U:144U)<<16)&&!word(packet,36));
		check(!word(packet,44)&&!word(packet,48)&&!word(packet,52)&&!word(packet,64));
		check(!ath12k_htt_rx_filter(dp,1,packet,sizeof(packet),&length)&&word(packet,0)==0x1400020c);
		check(ath12k_htt_rx_filter(dp,2,packet,sizeof(packet),&length)==EINVAL&&!length);
		check(ath12k_htt_rx_filter(dp,0,packet,67,&length)==EMSGSIZE&&!length);
		check(ath12k_htt_ring_command(dp,ATH12K_DP_REO,packet,sizeof(packet),&length)==EINVAL);
		for(unsigned type=ATH12K_DP_REFILL;type<ATH12K_DP_RING_COUNT;type++){
			struct ath12k_ring*ring=&dp->ring[type];
			if(!ring->ar)continue;
			check(!ath12k_htt_ring_command(dp,type,packet,sizeof(packet),&length)&&length==52);
			unsigned header=type==ATH12K_DP_REFILL?0x0205000b:
				type<ATH12K_DP_RX_MAC?0x0101000b|((type-ATH12K_DP_MON_STATUS+1)<<8):
				type<ATH12K_DP_RX_ERROR?0x0100000b|((type-ATH12K_DP_RX_MAC+1)<<8):
				0x0007000b|((type-ATH12K_DP_RX_ERROR+1)<<8);
			check(word(packet,0)==header);
			check(word(packet,4)==(uint32_t)ring->desc.dma&&word(packet,8)==ring->desc.dma>>32);
			dma_addr_t hp=ring->layout.destination?ring->remote.dma:ring->local.dma;
			dma_addr_t tp=ring->layout.destination?ring->local.dma:ring->remote.dma;
			check(word(packet,16)==(uint32_t)hp&&word(packet,20)==hp>>32);
			check(word(packet,24)==(uint32_t)tp&&word(packet,28)==tp>>32);
			check(word(packet,12)==(ring->total|(ring->layout.words<<16)|
				(type>=ATH12K_DP_MON_STATUS&&type<ATH12K_DP_RX_ERROR?BIT(25):0)));
			bool monitor=type>=ATH12K_DP_MON_STATUS&&type<ATH12K_DP_RX_MAC;
			check(word(packet,32)==(monitor?0x17a50040:0)&&!word(packet,36)&&
				word(packet,40)==(monitor?7:0));
			check(word(packet,44)==(ring->layout.destination?0x200008U:monitor?0x3e0002U:0x3e0000U));
			check(word(packet,48)==(ring->layout.destination?0:ring->total/8));
			if(type>=ATH12K_DP_RX_MAC&&type<ATH12K_DP_RX_ERROR)
				check(word(packet,12)==(chip?0x02022000U:0x02021000U)&&word(packet,48)==(chip?1024U:512U));
			check(ath12k_htt_ring_command(dp,type,packet,51,&length)==EMSGSIZE&&!length);
			ring->local.dma|=1;
			check(ath12k_htt_ring_command(dp,type,packet,sizeof(packet),&length)==ERANGE);
			ring->local.dma&=~1ULL;
		}
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	params=*ar.hw,bad=*ar.hw->dp;
	params.dp=&bad,ar.hw=&params;
	bad.tids=0;
	check(ath12k_dp_link_entries(&bad,&count)==EINVAL);
	bad.tids=UINT32_MAX;
	check(ath12k_dp_link_entries(&bad,&count)==E2BIG);
	bad.tids=32,bad.tx_completion[1]=bad.tx_completion[0];
	check(ath12k_dp_alloc(&ar,&dp)==EEXIST&&!dp);
	log_info("ath12k datapath resource self-test: %u checks passed",checks);
	r=0;
out:
	if(dp){int cleanup=ath12k_dp_free(&dp,true);if(cleanup)return cleanup;}
	free(ar.bar);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_dp,"ath12k-dp","ath12k DMA ring resources and reset ownership",dp_selftest,SELFTEST_DEFAULT);
