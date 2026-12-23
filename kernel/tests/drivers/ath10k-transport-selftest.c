/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<endian.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/net/mac80211_hwsim.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<libfdt.h>
#include"../../network/wireless/core.h"
#include"../../drivers/net/wireless/ath/ath10k/core.h"
#include"../../drivers/net/wireless/ath/common/firmware.h"

struct firmware_peer{
	device dev;
	struct ath10k_ce ce;
	struct ath10k_htc htc;
	struct ath10k_wmi wmi;
	struct ath10k_htt htt;
	uint32_t regs[12][64];
	unsigned received,transmitted;
	struct ath10k_core*radio;
	bool emulate,channels,domain,vdev,peer,delete_pending;
	unsigned creates,deletes,associations,scans,unmap_delay,unmap_polls;
	uint16_t peer_id,old_id;
	uint8_t address[6];
	int firmware_error,send_error;
};

static int firmware_commands(struct firmware_peer*f);

#define CHECK(_expr) do{if(!(_expr)){log_error("ath10k-transport line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)

static int read_reg(void*priv,uint32_t off,uint32_t*v){
	struct firmware_peer*f=priv;
	if(off<0x240000||off>=0x24c000||(off&3))return ERANGE;
	unsigned pipe=(off-0x240000)/0x1000,reg=off&0xfff;
	if(reg>=sizeof(f->regs[0]))return ERANGE;
	if(f->emulate&&pipe==3&&reg==0x44){
		int r=firmware_commands(f);
		if(r)return r;
	}
	*v=f->regs[pipe][reg/4];
	return 0;
}

static int write_reg(void*priv,uint32_t off,uint32_t v){
	struct firmware_peer*f=priv;
	if(off<0x240000||off>=0x24c000||(off&3))return ERANGE;
	unsigned pipe=(off-0x240000)/0x1000,reg=off&0xfff;
	if(reg>=sizeof(f->regs[0]))return ERANGE;
	if(f->radio&&pipe==3&&reg==0x3c&&f->send_error)return f->send_error;
	if(reg==0x30||reg==0x38)f->regs[pipe][reg/4]&=~v;
	else f->regs[pipe][reg/4]=v;
	return 0;
}

static void receive_service(void*priv,unsigned service,const void*data,size_t len){
	struct firmware_peer*f=priv;
	struct ath10k_wmi*w=f->radio?&f->radio->wmi:&f->wmi;
	struct ath10k_htt*h=f->radio?&f->radio->htt:&f->htt;
	if(service==0x100)ath10k_wmi_receive(w,data,len);
	else if(service==0x300&&h->wmi)ath10k_htt_receive(h,data,len);
}

static void receive_ce(void*priv,unsigned pipe,const void*data,size_t len){
	struct firmware_peer*f=priv;
	(void)pipe;
	f->received++;
	ath10k_htc_receive(f->radio?&f->radio->htc:&f->htc,data,len);
}

static void transmitted(void*priv,unsigned pipe,uint16_t id){
	struct firmware_peer*f=priv;
	(void)pipe;(void)id;
	f->transmitted++;
}

static void consume_tx(struct firmware_peer*f){
	struct ath10k_ce*c=f->radio?&f->radio->ce:&f->ce;
	for(unsigned i=0;i<12;i++)if(c->pipe[i].tx.count)
		f->regs[i][0x44/4]=c->pipe[i].tx.write;
}

static int queue_receive(struct firmware_peer*f,unsigned pipe,unsigned endpoint,const void*data,size_t len){
	struct ath10k_ce*c=f->radio?&f->radio->ce:&f->ce;
	struct ath10k_ce_ring*r=&c->pipe[pipe].rx;
	unsigned slot=f->regs[pipe][0x48/4];
	if(!r->count||len+8>r->size||slot==f->regs[pipe][0x40/4])return EMSGSIZE;
	ath_htc_header(r->slots[slot].data,8,endpoint,len,0,0);
	if(len)memcpy((uint8_t*)r->slots[slot].data+8,data,len);
	r->desc[slot].length=htole16(len+8);
	f->regs[pipe][0x48/4]=(slot+1)&(r->count-1);
	return 0;
}

static int receive(struct firmware_peer*f,unsigned pipe,unsigned endpoint,const void*data,size_t len){
	int r=queue_receive(f,pipe,endpoint,data,len);
	return r?:ath10k_ce_poll(f->radio?&f->radio->ce:&f->ce);
}

static int queue_credits(struct firmware_peer*f,unsigned count){
	struct ath10k_ce*c=f->radio?&f->radio->ce:&f->ce;
	unsigned slot=f->regs[2][0x48/4];
	uint8_t credit[]={1,4,0,0,1,count,0,0};
	int r=queue_receive(f,2,0,credit,sizeof(credit));
	if(r)return r;
	uint8_t*header=c->pipe[2].rx.slots[slot].data;
	header[1]=2,header[4]=8;
	return 0;
}

static int handshake(struct firmware_peer*f,uint64_t now){
	struct ath10k_htc*h=f->radio?&f->radio->htc:&f->htc;
	struct ath10k_ce*c=f->radio?&f->radio->ce:&f->ce;
	static const uint8_t ready[]={1,0,16,0,0,1,9,0};
	int r=receive(f,2,0,ready,sizeof(ready));
	if(r)return r;
	for(unsigned i=0;i<2;i++){
		if(ath10k_htc_poll(h,now)!=EAGAIN)return EIO;
		unsigned service=i?0x300:0x100;
		struct ath10k_ce_ring*tx=&c->pipe[0].tx;
		const uint8_t*p=tx->slots[(tx->write-1)&(tx->count-1)].data;
		if(p[8]!=2||p[10]!=(service&255)||p[11]!=(service>>8))return EIO;
		uint8_t response[]={3,0,service,service>>8,0,i+1,0,8};
		consume_tx(f);
		if((r=receive(f,2,0,response,sizeof(response))))return r;
	}
	if((r=ath10k_htc_poll(h,now)))return r;
	consume_tx(f);
	return ath10k_ce_poll(c);
}

static int service_ready(struct firmware_peer*f){
	uint8_t data[512],requests[20];
	size_t used=4,n=0;
	uint32_t event=htole32(1),bitmap[32]={0};
	uint32_t service[26]={0,htole32(0x1000000),htole32(53),htole32(0x5f414351),htole32(0x4c4d)};
	uint32_t reg[]={0,0,0,0,0,htole32(2400),htole32(2500),htole32(5000),htole32(5900)};
	uint32_t req[]={htole32(7),htole32(64),htole32(1),0};
	int r;
	service[9]=htole32(2),service[18]=htole32(1);
	bitmap[65/4]=htole32(BIT(65%4)),bitmap[76/4]=htole32(BIT(76%4));
	memcpy(data,&event,4);
	if((r=ath_tlv_put(requests,sizeof(requests),&n,34,&req,sizeof(req)))||
		(r=ath_tlv_put(data,sizeof(data),&used,32,&service,sizeof(service)))||
		(r=ath_tlv_put(data,sizeof(data),&used,33,reg,sizeof(reg)))||
		(r=ath_tlv_put(data,sizeof(data),&used,16,bitmap,sizeof(bitmap)))||
		(r=ath_tlv_put(data,sizeof(data),&used,18,requests,n)))return r;
	return receive(f,2,1,data,used);
}

static int firmware_ready(struct firmware_peer*f){
	uint8_t data[44]={2,0,0,0};
	size_t used=4;
	struct{uint32_t abi[6];uint8_t mac[8];uint32_t status;}ready={
		.mac={2,1,2,3,4,5},
	};
	int r=ath_tlv_put(data,sizeof(data),&used,35,&ready,sizeof(ready));
	return r?:receive(f,2,1,data,used);
}

static uint32_t wire32(const void*p){uint32_t n;memcpy(&n,p,4);return le32toh(n);}

static int queue_event(struct firmware_peer*f,unsigned id,unsigned tag,const void*data,size_t len){
	uint8_t event[256];
	size_t used=4;
	uint32_t number=htole32(id);
	memcpy(event,&number,4);
	int r=ath_tlv_put(event,sizeof(event),&used,tag,data,len);
	return r?:queue_receive(f,2,1,event,used);
}

static int firmware_command(struct firmware_peer*f,const uint8_t*p,size_t n){
	static const uint8_t channel_list[]={
		3,0x30,0,0,4,0,79,0,2,0,0,0,56,0,18,0,
		24,0,80,0,0x6c,9,0,0,0x6c,9,0,0,0,0,0,0,1,0,0,0,0,40,40,0,0,40,0,0,
		24,0,80,0,0x3c,20,0,0,0x3c,20,0,0,0,0,0,0,128,0,0,0,0,40,40,0,0,40,0,0,
	};
	static const uint8_t domain[]={1,0x40,0,0,24,0,81,0,0,0,0,0,
		0x60,0,0,0,0x60,0,0,0,0x60,0,0,0,255,0,0,0,255,0,0,0};
	if(n<8)return EBADMSG;
	unsigned id=wire32(p),tag=wire32(p+4)>>16,size=wire32(p+4)&65535;
	const uint8_t*v=p+8;
	if(size>n-8)return EBADMSG;
	switch(id){
		case 0x3003:
			if(n!=sizeof(channel_list)||memcmp(p,channel_list,n)||f->vdev)return EPROTO;
			f->channels=true;
			break;
		case 0x4001:
			if(!f->channels||n!=sizeof(domain)||memcmp(p,domain,n))return EPROTO;
			f->domain=true;
			break;
		case 0x5001:
			if(!f->channels||!f->domain||f->vdev||tag!=86||size!=20||wire32(v)||wire32(v+4)!=2)return EPROTO;
			f->vdev=true;
			break;
		case 0x5008:
			if(!f->vdev||tag!=95||size!=12||wire32(v+4)!=44)return EPROTO;
			break;
		case 0x5003:
		case 0x5004:{
			if(!f->vdev||tag!=88||size!=72||n!=112||wire32(p+80)!=0x00500018||wire32(p+84)!=2412)return EPROTO;
			static const uint8_t response[16]={0};
			return queue_event(f,0x5001,40,response,sizeof(response));
		}
		case 0x3001:{
			if(!f->domain||!f->channels||!f->vdev||tag!=77||size!=100||n!=172||
				(wire32(v)&0xf000)!=0xa000||wire32(v+4)!=0xa001||wire32(v+16)!=0x1ff||
				wire32(v+20)!=40||wire32(v+24)!=120||wire32(v+56)!=0x3c||
				wire32(v+64)!=1||wire32(p+108)!=0x00100004||wire32(p+112)!=2412||
				wire32(p+116)!=0x00130024||wire32(p+156)!=0x00130008||
				memcmp(p+160,"\xff\xff\xff\xff\xff\xff\0\0",8)||wire32(p+168)!=0x00110000)return EPROTO;
			uint32_t event[]={htole32(BIT(3)),0,htole32(2412),htole32(0xa001),htole32(wire32(v)),0};
			f->scans++;
			return queue_event(f,0x3001,36,event,sizeof(event));
		}
		case 0x3002:
			if(tag!=78||size!=16)return EPROTO;
			break;
		case 0x6001:{
			if(!f->vdev||f->peer||f->delete_pending||tag!=97||size!=16||wire32(v)||wire32(v+12)!=1)return EPROTO;
			f->peer=true,f->peer_id++,f->creates++;
			memcpy(f->address,v+4,6);
			uint8_t map[12]={3,0,f->peer_id,f->peer_id>>8};
			memcpy(map+4,f->address,6);
			return queue_receive(f,1,2,map,sizeof(map));
		}
		case 0x6002:
			if(!f->peer||tag!=98||size!=12||memcmp(v+4,f->address,6))return EPROTO;
			f->delete_pending=true,f->unmap_polls=0,f->deletes++;
			break;
		case 0x6005:
			if(!f->peer||f->delete_pending||tag!=101||size!=76||memcmp(v,f->address,6)||
				wire32(v+12)!=1||wire32(v+16)!=1||wire32(v+48)!=1)return EPROTO;
			f->associations++;
			break;
		case 0x5005:
			if(!f->peer||tag!=92||size!=16||memcmp(v+8,f->address,6))return EPROTO;
			break;
		case 0x5007:
			if(tag!=94||size!=4)return EPROTO;
			break;
		case 0x5006:{
			if(f->peer||tag!=93||size!=4)return EPROTO;
			uint32_t vdev=0;
			return queue_event(f,0x5002,41,&vdev,4);
		}
		case 0x5002:
			if(f->peer||tag!=87||size!=4)return EPROTO;
			f->vdev=false;
			break;
		case 0x7008:{
			if(!f->peer||tag!=422||size!=28||wire32(v+20)<24)return EPROTO;
			uint32_t done[]={wire32(v+4),0};
			done[0]=htole32(done[0]);
			return queue_event(f,0x7006,423,done,sizeof(done));
		}
		default:return ENOTSUP;
	}
	return 0;
}

static int firmware_commands(struct firmware_peer*f){
	struct ath10k_ce_ring*tx=&f->radio->ce.pipe[3].tx;
	if(f->firmware_error)return f->firmware_error;
	if(f->delete_pending&&!f->unmap_polls&&f->old_id){
		uint8_t stale[]={4,0,f->old_id,f->old_id>>8};
		int r=queue_receive(f,1,2,stale,sizeof(stale));
		if(r)return r;
	}
	if(f->delete_pending&&++f->unmap_polls>f->unmap_delay){
		uint8_t unmap[]={4,0,f->peer_id,f->peer_id>>8};
		int r=queue_receive(f,1,2,unmap,sizeof(unmap));
		if(r)return r;
		f->peer=f->delete_pending=false,f->old_id=f->peer_id;
	}
	while(f->regs[3][0x44/4]!=f->regs[3][0x3c/4]){
		unsigned slot=f->regs[3][0x44/4];
		const uint8_t*p=tx->slots[slot].data;
		size_t n=le16toh(tx->desc[slot].length);
		int r=n<8?EBADMSG:firmware_command(f,p+8,n-8);
		if(r){log_error("ath10k firmware command 0x%x: %d",n>=12?wire32(p+8):0,r);return f->firmware_error=r;}
		/* Return exactly the HTC credits consumed by this command. */
		if((r=queue_credits(f,(n+255)/256)))return r;
		f->regs[3][0x44/4]=(slot+1)&(tx->count-1);
	}
	return 0;
}

static int parser_test(void){
	char name[32];
	struct ath_tlv tlv;
	static const uint8_t truncated[]={1,0,32,0};
	struct ath_tlv_iter iter={truncated,sizeof(truncated)};
	int r=0;
	CHECK(!ath_board_filename(0xff,false,name,sizeof(name))&&!strcmp(name,"bdwlan.bin"));
	CHECK(!ath_board_filename(0x12,false,name,sizeof(name))&&!strcmp(name,"bdwlan.b12"));
	CHECK(!ath_board_filename(0x1234,false,name,sizeof(name))&&!strcmp(name,"bdwlan12.b34"));
	CHECK(!ath_board_filename(0x1234,true,name,sizeof(name))&&!strcmp(name,"bdwlan12.e34"));
	CHECK(ath_board_filename(0x10000,false,name,sizeof(name))==ERANGE);
	CHECK(ath_board_filename(0xff,false,name,4)==ENAMETOOLONG);
	CHECK(ath_tlv_next(&iter,&tlv)==EBADMSG&&!tlv.data);
out:
	return r;
}

static int transport_test(void){
	struct firmware_peer*f=zalloc(sizeof(*f));
	struct ieee80211_hw*hw=NULL;
	uint64_t now=timer_read_milliseconds();
	int r=ENOMEM,cleanup;
	if(!f)return r;
	f->ce=(struct ath10k_ce){.dev=&f->dev,.priv=f,.read=read_reg,.write=write_reg,
		.receive=receive_ce,.transmitted=transmitted};
	CHECK(!dma_set_mask_and_coherent(&f->dev,(UINT64_C(1)<<35)-1));
	CHECK(!ath10k_ce_alloc(&f->ce));
	ath10k_htc_init(&f->htc,&f->ce,now);
	f->htc.priv=f,f->htc.receive=receive_service;
	ath10k_wmi_init(&f->wmi,&f->htc,now);
	CHECK(!ath10k_ce_start(&f->ce));
	CHECK(ath10k_ce_free(&f->ce,false)==EBUSY);
	CHECK(!handshake(f,now)&&f->htc.state==ATH10K_HTC_RUNNING);
	CHECK(f->htc.endpoint[1].flow&&!f->htc.endpoint[2].flow);
	CHECK(!service_ready(f)&&f->wmi.state==ATH10K_WMI_ALLOCATE);
	CHECK(ath10k_wmi_poll(&f->wmi,now)==EAGAIN&&f->wmi.state==ATH10K_WMI_WAIT);
	CHECK(f->wmi.mem[0].size==320&&f->wmi.mem[0].id==7);
	CHECK(ath10k_wmi_free(&f->wmi,false)==EBUSY);
	struct ath10k_ce_ring*tx=&f->ce.pipe[3].tx;
	const uint8_t*init=tx->slots[(tx->write-1)&(tx->count-1)].data;
	CHECK(init[8]==1&&init[14]==74&&init[15]==0);
	consume_tx(f);
	CHECK(!firmware_ready(f)&&f->wmi.state==ATH10K_WMI_READY);
	CHECK(!ath10k_wmi_poll(&f->wmi,now));
	CHECK(!ath10k_htt_alloc(&f->htt,&f->wmi,now));
	CHECK(ath10k_htt_poll(&f->htt,now)==EAGAIN);
	static const uint8_t version[]={0,1,3,0};
	consume_tx(f);
	CHECK(!receive(f,1,2,version,sizeof(version))&&f->htt.state==ATH10K_HTT_BANK);
	CHECK(ath10k_htt_poll(&f->htt,now)==EAGAIN&&f->htt.state==ATH10K_HTT_RING);
	CHECK(!ath10k_htt_poll(&f->htt,now)&&f->htt.state==ATH10K_HTT_RUNNING);
	CHECK(ath10k_htt_free(&f->htt,false)==EBUSY);
	struct sk_buff*skb=alloc_skb(64,GFP_KERNEL);
	CHECK(skb);
	uint8_t*frame=skb_put_zero(skb,64);
	frame[0]=8,frame[1]=1;
	CHECK(!ath10k_htt_transmit(&f->htt,skb)&&f->htt.tx[0].busy);
	CHECK(f->htt.tx[0].data&&f->htt.tx[0].dma);
	static const uint8_t tx_complete[]={7,0,1,0,0,0};
	consume_tx(f);
	CHECK(!receive(f,1,2,tx_complete,sizeof(tx_complete))&&!f->htt.error&&!f->htt.tx[0].busy);
	CHECK(f->htt.transmitted==1);
	static const uint8_t mac[]={2,0xaa,0xbb,0xcc,0xdd,0xee};
	static const uint8_t ap[]={2,0xbb,0xcc,0xdd,0xee,0xff};
	hw=mac80211_hwsim_create(mac);
	CHECK(hw);
	f->htt.hw=hw,f->htt.frequency=2412;
	struct ath10k_rx_descriptor*desc=f->htt.rx[0].data;
	desc->attention=htole32(BIT(31));
	uint8_t*beacon=(uint8_t*)desc+sizeof(*desc);
	memset(beacon,0,48);
	beacon[0]=0x80;
	memset(beacon+4,255,6);
	memcpy(beacon+10,ap,6),memcpy(beacon+16,ap,6);
	beacon[32]=100,beacon[34]=1,beacon[36]=0,beacon[37]=4;
	memcpy(beacon+38,"test",4);
	uint8_t indication[20]={0x12,0,0,0,0,0,1,0};
	uint64_t address=htole64(f->htt.rx[0].dma);
	memcpy(indication+8,&address,8),indication[16]=46;
	consume_tx(f);
	CHECK(!receive(f,1,2,indication,sizeof(indication))&&!f->htt.error);
	ieee80211_flush_queues(hw);
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	bool found=cfg80211_get_bss(hw->wiphy,ap,2412)!=NULL;
	mutex_unlock(&hw->wiphy->lock);
	CHECK(found&&f->htt.received==1);
	memset(indication+8,0xff,8);
	CHECK(!receive(f,1,2,indication,sizeof(indication))&&f->htt.error==EBADMSG);
	f->htt.error=0;
	f->regs[0][0x44/4]=f->ce.pipe[0].tx.count;
	CHECK(ath10k_ce_poll(&f->ce)==EBADMSG);
	r=0;
out:
	f->htt.hw=NULL;
	if(hw)mac80211_hwsim_destroy(hw);
	if(f->htt.wmi&&(cleanup=ath10k_htt_free(&f->htt,true))&&!r)r=cleanup;
	if(f->wmi.htc&&(cleanup=ath10k_wmi_free(&f->wmi,true))&&!r)r=cleanup;
	if((cleanup=ath10k_ce_free(&f->ce,true))&&!r)r=cleanup;
	if(!dma_device_has_mappings(&f->dev))free(f);
	else if(!r)r=EBUSY;
	return r;
}

struct scan_test_context{bool immediate;unsigned cancelled,stopped;};
static int scan_start(struct ieee80211_hw*hw){(void)hw;return 0;}
static void scan_stop(struct ieee80211_hw*hw){((struct scan_test_context*)hw->priv)->stopped++;}
static int scan_config(struct ieee80211_hw*hw,uint32_t freq){(void)hw;(void)freq;return 0;}
static int scan_tx(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb){
	(void)hw;(void)vif;kfree_skb(skb);return 0;
}
static int scan_submit(struct ieee80211_hw*hw,struct cfg80211_scan_request*req){
	struct scan_test_context*c=hw->priv;
	ieee80211_scan_completed(hw,req->cookie+(c->immediate?0:1),false);
	return 0;
}
static void scan_cancel(struct ieee80211_hw*hw){((struct scan_test_context*)hw->priv)->cancelled++;}

static int scan_begin(struct ieee80211_hw*hw,uint64_t cookie){
	struct wiphy*p=hw->wiphy;
	mutex_lock_uninterruptible(&p->lock);
	p->scan_cookie=cookie,p->scanning=true;
	p->scan_req=(struct cfg80211_scan_request){.cookie=cookie,.n_channels=1,.freqs={2412},.active=true};
	int r=p->ops->scan(p,&p->scan_req);
	mutex_unlock(&p->lock);
	return r;
}

static bool scan_pending(struct ieee80211_hw*hw){
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	bool scanning=hw->wiphy->scanning;
	mutex_unlock(&hw->wiphy->lock);
	return scanning;
}

static int scan_completion_test(void){
	static const struct ieee80211_channel channel={.center_freq=2412,.max_power=20};
	static const struct ieee80211_ops ops={.start=scan_start,.stop=scan_stop,.config=scan_config,.tx=scan_tx,
		.hw_scan=scan_submit,.cancel_hw_scan=scan_cancel};
	struct ieee80211_hw*hw=ieee80211_alloc_hw(sizeof(struct scan_test_context),&ops);
	int r=0;
	if(!hw)return ENOMEM;
	hw->wiphy->channels=&channel,hw->wiphy->n_channels=1;
	memcpy(hw->wiphy->perm_addr,"\x02\x03\x04\x05\x06\x07",6);
	CHECK(!ieee80211_register_hw(hw));
	CHECK(!scan_begin(hw,42));
	CHECK(scan_pending(hw));
	ieee80211_scan_completed(hw,42,false);
	selftest_wait_while(scan_pending(hw))task_msleep(2);
	CHECK(!scan_pending(hw));
	((struct scan_test_context*)hw->priv)->immediate=true;
	CHECK(!scan_begin(hw,44));
	selftest_wait_while(scan_pending(hw))task_msleep(2);
	CHECK(!scan_pending(hw));
	((struct scan_test_context*)hw->priv)->immediate=false;
	CHECK(!scan_begin(hw,46));
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	hw->wiphy->ops->abort_scan(hw->wiphy);
	mutex_unlock(&hw->wiphy->lock);
	CHECK(((struct scan_test_context*)hw->priv)->cancelled==1);
	CHECK(scan_pending(hw));
	ieee80211_scan_completed(hw,47,true);
	CHECK(scan_pending(hw));
	ieee80211_scan_completed(hw,46,true);
	selftest_wait_while(scan_pending(hw))task_msleep(2);
	CHECK(!scan_pending(hw)&&((struct scan_test_context*)hw->priv)->cancelled==1);
	CHECK(!scan_begin(hw,48));
	CHECK(!netdev_set_up(hw->wiphy->wdev->netdev,false));
	CHECK(!scan_pending(hw)&&((struct scan_test_context*)hw->priv)->stopped==1);
	int unregister_status=ieee80211_unregister_hw(hw);
	if(!unregister_status)hw=NULL;
	CHECK(!unregister_status);
out:
	if(hw)ieee80211_unregister_hw(hw),ieee80211_free_hw(hw);
	return r;
}

static int scan_reset_test(void){
	static const struct ieee80211_channel channel={.center_freq=2412,.max_power=20};
	static const struct ieee80211_ops ops={.start=scan_start,.stop=scan_stop,.config=scan_config,.tx=scan_tx,
		.hw_scan=scan_submit,.cancel_hw_scan=scan_cancel};
	struct ath10k_core*ar=zalloc(sizeof(*ar));
	struct cfg80211_scan_tracker*tracker=NULL;
	device dev={0};
	int r=ENOMEM;
	if(!ar)return r;
	mutex_init(&ar->io,"ath10k-reset-test");
	ar->ce.dev=&dev,ar->snoc.stopped=true;
	CHECK((ar->hw=ieee80211_alloc_hw(sizeof(struct scan_test_context),&ops)));
	ar->hw->wiphy->channels=&channel,ar->hw->wiphy->n_channels=1;
	memcpy(ar->hw->wiphy->perm_addr,"\x02\x03\x04\x05\x06\x07",6);
	CHECK(!ieee80211_register_hw(ar->hw));
	ar->htt.hw=ar->hw;
	CHECK(!scan_begin(ar->hw,52)&&scan_pending(ar->hw));
	ar->scan_active=true,ar->scan_cookie=52;
	tracker=ar->hw->wiphy->scan_tracker;
	__atomic_add_fetch(&tracker->refs,1,__ATOMIC_RELAXED);
	CHECK(!ath10k_test_stop(ar)&&!ar->hw);
	CHECK(cfg80211_scan_tracker_completed(tracker,52));
	r=0;
out:
	if(ar->hw){
		ieee80211_scan_completed(ar->hw,52,true);
		ieee80211_flush_queues(ar->hw);
		ieee80211_unregister_hw(ar->hw);
		ieee80211_free_hw(ar->hw);
	}
	cfg80211_scan_tracker_put(tracker);
	free(ar);
	return r;
}

static int radio_step(struct firmware_peer*f){
	int r=0;
	mutex_lock_uninterruptible(&f->radio->io);
	for(unsigned i=0;i<6&&!r;i++)r=ath10k_pump(f->radio,timer_read_milliseconds());
	mutex_unlock(&f->radio->io);
	return r;
}

static int radio_management(struct firmware_peer*f,unsigned type,const uint8_t*ap){
	uint8_t packet[160],frame[48]={0};
	size_t used=4,len=type==0x80?46:30;
	uint32_t event=htole32(0x7001),header[10]={htole32(1),htole32(50)};
	header[4]=htole32(len);
	memcpy(packet,&event,4);
	frame[0]=type;
	memcpy(frame+4,f->radio->wmi.address,6),memcpy(frame+10,ap,6),memcpy(frame+16,ap,6);
	if(type==0x80){
		memset(frame+4,255,6),frame[32]=100,frame[34]=1,frame[37]=4;
		memcpy(frame+38,"test",4),frame[42]=1,frame[43]=2,frame[44]=0x82,frame[45]=0x84;
	}else if(type==0xb0)frame[26]=2;
	else frame[24]=1,frame[28]=1;
	int r=ath_tlv_put(packet,sizeof(packet),&used,44,header,sizeof(header));
	if(!r)r=ath_tlv_put(packet,sizeof(packet),&used,17,frame,(len+3)&~(size_t)3);
	if(!r)r=receive(f,2,1,packet,used);
	if(!r)ieee80211_flush_queues(f->radio->hw);
	return r;
}

static int radio_connect(struct firmware_peer*f,const uint8_t*ap){
	struct wiphy*p=f->radio->hw->wiphy;
	int r=radio_management(f,0x80,ap);
	if(r)return r;
	mutex_lock_uninterruptible(&p->lock);
	struct cfg80211_bss*bss=cfg80211_get_bss(p,ap,2412);
	struct cfg80211_auth_request auth={.bss=bss};
	r=bss?cfg80211_authenticate(p->wdev,&auth):ENOENT;
	mutex_unlock(&p->lock);
	if(r||(r=radio_step(f))||(r=radio_management(f,0xb0,ap)))return r;
	mutex_lock_uninterruptible(&p->lock);
	struct cfg80211_assoc_request assoc={.bss=&p->wdev->bss};
	r=cfg80211_associate(p->wdev,&assoc);
	mutex_unlock(&p->lock);
	if(r||(r=radio_step(f))||(r=radio_management(f,0x10,ap)))return r;
	return radio_step(f);
}

static int radio_test(bool close_scanning){
	struct firmware_peer*f=zalloc(sizeof(*f));
	struct ath10k_core*ar=zalloc(sizeof(*ar));
	uint8_t tree[512];
	fdt blob=tree;
	uint64_t now=timer_read_milliseconds();
	static const uint8_t ap[]={2,0xbb,0xcc,0xdd,0xee,0xff},other[]={2,1,1,1,1,1};
	int r=ENOMEM,cleanup;
	if(!f||!ar)goto out;
	f->radio=ar,ar->dev=&f->dev;
	mutex_init(&ar->io,"ath10k-test");
	CHECK(!fdt_create_empty_tree(tree,sizeof(tree)));
	fdt32_t limits[]={cpu_to_fdt32(2412000),cpu_to_fdt32(2412000),cpu_to_fdt32(5180000),cpu_to_fdt32(5180000)};
	CHECK(!fdt_setprop(tree,0,"ieee80211-freq-limit",limits,sizeof(limits)));
	f->dev.of=(of_node){.fdt=&blob,.node=0};
	ar->ce=(struct ath10k_ce){.dev=&f->dev,.priv=f,.read=read_reg,.write=write_reg,
		.receive=receive_ce,.transmitted=transmitted};
	CHECK(!dma_set_mask_and_coherent(&f->dev,(UINT64_C(1)<<35)-1));
	CHECK(!ath10k_ce_alloc(&ar->ce));
	ath10k_htc_init(&ar->htc,&ar->ce,now);
	ar->htc.priv=f,ar->htc.receive=receive_service;
	ath10k_wmi_init(&ar->wmi,&ar->htc,now);
	ar->wmi.priv=ar,ar->wmi.event=ath10k_radio_event;
	CHECK(!ath10k_ce_start(&ar->ce)&&!handshake(f,now));
	CHECK(!service_ready(f)&&ath10k_wmi_poll(&ar->wmi,now)==EAGAIN);
	struct ath10k_ce_ring*tx=&ar->ce.pipe[3].tx;
	unsigned credits=(le16toh(tx->desc[(tx->write-1)&(tx->count-1)].length)+255)/256;
	consume_tx(f);
	CHECK(!firmware_ready(f)&&!ath10k_htt_alloc(&ar->htt,&ar->wmi,now));
	CHECK(ath10k_htt_poll(&ar->htt,now)==EAGAIN);
	static const uint8_t version[]={0,1,3,0};
	consume_tx(f);
	CHECK(!receive(f,1,2,version,sizeof(version)));
	CHECK(ath10k_htt_poll(&ar->htt,now)==EAGAIN&&!ath10k_htt_poll(&ar->htt,now));
	consume_tx(f);
	CHECK(!ath10k_ce_poll(&ar->ce));
	CHECK(!queue_credits(f,credits)&&!ath10k_ce_poll(&ar->ce));
	f->emulate=true;
	for(unsigned i=0;i<64;i++)CHECK(!ath10k_wmi_command(&ar->wmi,0x4001,NULL,0));
	CHECK(ath10k_radio_register(ar)==EAGAIN&&!ar->hw);
	skb_queue_purge(&ar->wmi.tx);
	f->send_error=EIO;
	CHECK(ath10k_radio_register(ar)==EIO&&!ar->hw&&!ar->reported);
	f->send_error=ar->wmi.error=0;
	skb_queue_purge(&ar->wmi.tx);
	CHECK(!ath10k_radio_register(ar)&&!radio_step(f));
	CHECK(ar->n_channels==2&&ar->channels[0].center_freq==2412&&ar->channels[1].center_freq==5180);
	CHECK(f->channels&&f->domain&&f->vdev&&!f->firmware_error);
	if(close_scanning){
		/* The firmware never reports the cancelled scan, so closing waits out its bound. */
		CHECK(!scan_begin(ar->hw,45)&&!radio_step(f)&&f->scans==1&&scan_pending(ar->hw));
		CHECK(!ath10k_radio_unregister(ar)&&!ar->hw&&!ar->htt.hw);
		CHECK(!ar->wmi.error&&!ar->vdev_created&&!f->firmware_error);
		r=0;
		goto out;
	}
	CHECK(!scan_begin(ar->hw,42)&&!radio_step(f)&&f->scans==1&&scan_pending(ar->hw));
	CHECK(!radio_management(f,0x80,ap));
	uint32_t scan[]={htole32(BIT(1)),0,htole32(2412),htole32(0xa001),htole32(0xa02c),0};
	CHECK(!queue_event(f,0x3001,36,scan,sizeof(scan))&&!radio_step(f)&&scan_pending(ar->hw));
	scan[4]=htole32(0xa02b);
	CHECK(!queue_event(f,0x3001,36,scan,sizeof(scan))&&!radio_step(f));
	selftest_wait_while(scan_pending(ar->hw))task_msleep(2);
	CHECK(!scan_pending(ar->hw)&&!ar->scan_active);
	CHECK(!scan_begin(ar->hw,43)&&!radio_step(f)&&scan_pending(ar->hw));
	struct cfg80211_scan_request busy_request={.n_channels=1,.freqs={2412},.active=true};
	CHECK(ar->hw->wiphy->ops->scan(ar->hw->wiphy,&busy_request)==EBUSY&&
		ar->scan_active&&scan_pending(ar->hw));
	mutex_lock_uninterruptible(&ar->hw->wiphy->lock);
	ar->hw->wiphy->ops->abort_scan(ar->hw->wiphy);
	mutex_unlock(&ar->hw->wiphy->lock);
	CHECK(ar->scan_active&&scan_pending(ar->hw));
	ar->scan_deadline=timer_read_milliseconds()-1;
	ath10k_radio_poll(ar,timer_read_milliseconds());
	CHECK(ar->scan_cancelled&&scan_pending(ar->hw));
	/* Cancellation gets one bounded grace period before forced completion. */
	ar->scan_deadline=timer_read_milliseconds()-1;
	ath10k_radio_poll(ar,timer_read_milliseconds());
	selftest_wait_while(scan_pending(ar->hw))task_msleep(2);
	CHECK(!scan_pending(ar->hw)&&!ar->scan_active&&ar->htt.frequency==ar->frequency);
	CHECK(!scan_begin(ar->hw,44)&&!radio_step(f)&&scan_pending(ar->hw));
	ar->snoc.wlan_requested=true;
	CHECK(ath10k_test_stop(ar)==ENOTCONN);
	CHECK(ar->hw&&ar->scan_active&&scan_pending(ar->hw));
	CHECK(ar->hw->wiphy->closing);
	mutex_lock_uninterruptible(&ar->hw->wiphy->lock);
	struct cfg80211_scan_request closing_request={.n_channels=1,.freqs={2412},.active=true};
	int closing_scan=cfg80211_start_scan(ar->hw->wiphy,&closing_request);
	ar->hw->wiphy->closing=false;
	mutex_unlock(&ar->hw->wiphy->lock);
	CHECK(closing_scan==ENODEV);
	ar->snoc.wlan_requested=false;
	scan[0]=htole32(BIT(4)),scan[4]=htole32(ar->scan_id+1);
	CHECK(!queue_event(f,0x3001,36,scan,sizeof(scan))&&!radio_step(f)&&scan_pending(ar->hw));
	scan[0]=htole32(BIT(4)),scan[4]=htole32(ar->scan_id);
	CHECK(!queue_event(f,0x3001,36,scan,sizeof(scan))&&!radio_step(f));
	selftest_wait_while(scan_pending(ar->hw))task_msleep(2);
	CHECK(!scan_pending(ar->hw)&&!ar->scan_active);
	CHECK(!netdev_set_up(ar->hw->wiphy->wdev->netdev,true));
	CHECK(!radio_connect(f,ap)&&ar->associated&&f->creates==1&&f->associations==1);
	CHECK(!netdev_set_up(ar->hw->wiphy->wdev->netdev,false)&&!radio_step(f));
	CHECK(!f->peer&&!f->vdev&&ar->htt.peer_state==ATH10K_PEER_NONE&&!ar->vdev_created);
	CHECK(!memcmp(ar->htt.peer_address,"\0\0\0\0\0\0",6));
	CHECK(!netdev_set_up(ar->hw->wiphy->wdev->netdev,true)&&!radio_connect(f,ap));
	CHECK(ar->associated&&f->creates==2&&f->deletes==1&&f->associations==2);
	struct wiphy*p=ar->hw->wiphy;
	mutex_lock_uninterruptible(&p->lock);
	r=p->ops->disconnect(p,p->wdev,3);
	mutex_unlock(&p->lock);
	CHECK(!r);
	f->unmap_delay=6;
	CHECK(!radio_connect(f,other)&&f->unmap_polls>6&&f->creates==3&&f->deletes==2);
	uint8_t stale[]={4,0,f->old_id,f->old_id>>8};
	CHECK(!receive(f,1,2,stale,sizeof(stale))&&ar->htt.peer_state==ATH10K_PEER_MAPPED);
	CHECK(!memcmp(ar->htt.peer_address,other,6)&&ar->htt.peer_id==f->peer_id);
	f->send_error=EIO;
	CHECK(!netdev_set_up(p->wdev->netdev,false));
	CHECK(ar->wmi.error==EIO&&ar->vdev_created&&ar->htt.peer_state==ATH10K_PEER_DELETING);
	CHECK(netdev_set_up(p->wdev->netdev,true)==EIO&&f->creates==3);
	CHECK(!f->firmware_error);
	CHECK(!ath10k_radio_unregister(ar)&&!ar->hw&&!ar->htt.hw);
	r=0;
out:
	if(ar&&ar->hw)ath10k_radio_unregister(ar);
	if(ar&&ar->htt.wmi&&(cleanup=ath10k_htt_free(&ar->htt,true))&&!r)r=cleanup;
	if(ar&&ar->wmi.htc&&(cleanup=ath10k_wmi_free(&ar->wmi,true))&&!r)r=cleanup;
	if(ar&&f&&(cleanup=ath10k_ce_free(&ar->ce,true))&&!r)r=cleanup;
	if(f&&!dma_device_has_mappings(&f->dev))free(ar),free(f);
	else if(!f)free(ar);
	else if(!r)r=EBUSY;
	return r;
}

static int ath10k_transport_selftest(void){
	int r=parser_test();
	if(!r)r=transport_test();
	if(!r)r=radio_test(false);
	if(!r)r=radio_test(true);
	if(!r)r=scan_completion_test();
	return r?:scan_reset_test();
}

REGISTER_DRIVER_SELFTEST(ath10k_transport,"ath10k-transport","WCN3990 transport self test",ath10k_transport_selftest,SELFTEST_DEFAULT);
