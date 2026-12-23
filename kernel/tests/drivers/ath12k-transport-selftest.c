/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-transport-test"
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include"../../drivers/net/wireless/ath/ath12k/transport-internal.h"
#include"../../drivers/net/wireless/ath/ath12k/radio-internal.h"

struct progress{
	struct ath12k_transport*t;
	delayed_work work;
	workqueue*queue;
	bool stop;
	int error;
};

static void idle_work(work_struct*work){(void)work;}

static void progress_work(work_struct*work){
	struct progress*p=container_of(to_delayed_work(work),struct progress,work);
	struct ath12k_transport*t=p->t;
	uint32_t trailer[]={htole32(2|BIT(9)|(8U<<16)),htole32(8),
		htole32(1|(4U<<8)),htole32(2|(1U<<8))};
	mutex_lock_uninterruptible(&t->lock);
	if(!t->endpoint[2].credits)p->error=ath12k_htc_receive(t,trailer,sizeof(trailer));
	*(uint32_t*)t->pipes[3].tx.remote.cpu=htole32(t->pipes[3].tx.position);
	if(!p->error)p->error=ath12k_ce_poll(t);
	mutex_unlock(&t->lock);
	if(!__atomic_load_n(&p->stop,__ATOMIC_ACQUIRE))queue_delayed_work(p->queue,&p->work,1);
}

static int test_start(struct ieee80211_hw*hw){(void)hw;return 0;}
static void test_stop(struct ieee80211_hw*hw){(void)hw;}
static int test_config(struct ieee80211_hw*hw,uint32_t frequency){(void)hw;(void)frequency;return 0;}
static int test_tx(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb){
	(void)hw;(void)vif;(void)skb;return EINVAL;
}
static const struct ieee80211_ops test_ops={.start=test_start,.stop=test_stop,.config=test_config,.tx=test_tx};

static int transport_selftest(void){
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_transport*t=NULL;
	struct ath12k_radio*radio=NULL;
	struct progress progress={0};
	bool state_locked=false;
	struct ath12k_ce_config config=ath12k_ce_wcn7850;
	struct ath12k_ce_host host[9];
	struct sk_buff*skb;
	uint32_t packet[8]={0},payload[2]={htole32(0x1234),0};
	uint32_t service[69]={0};
	unsigned checks=0,pipe;
	void*mapping=NULL;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev,.hw=ath12k_hw_params_find(0x17cb,0x1107,2),.bar_size=1U<<20};
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	mapping=ar.bar;
	spinlock_init(&ar.window_lock);
	t=zalloc(sizeof(*t));
	if(!t)goto out;
	memcpy(host,config.host,sizeof(host)),config.host=host;
	for(unsigned i=0;i<ARRAY_SIZE(host);i++){
		if(host[i].source)host[i].source=4;
		if(host[i].destination)host[i].destination=4;
	}
	t->ar=&ar,t->config=&config,t->msi=0x17a50040,t->msi_count=1;
	mutex_init(&t->lock,"ath12k-transport-test");
	mutex_init(&t->command_lock,"ath12k-command-test");
	completion_init(&t->command_done,"ath12k-command-test");
	skb_queue_head_init(&t->receive);
	ar.transport=t;
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	check(config.num_services==14);
	check(!ath12k_service_pipe(&config,ATH12K_HTC_WMI,2,&pipe)&&pipe==3);
	check(ath12k_service_pipe(&config,0x999,2,&pipe)==ENOENT);
	check(ath12k_service_pipe(&config,1,3,&pipe)==EINVAL);
	check(!ath12k_ce_alloc(t)&&!ath12k_ce_start(t));
	t->running=true;
	check(ath12k_ce_free(t,false)==EBUSY&&t->pipes[2].rxbuf);
	t->endpoint[0]=(struct ath12k_htc_endpoint){.connected=true,.service=1,.max_tx=256,.pipe=0};
	check(ath12k_htc_receive(t,packet,7)==EBADMSG);
	packet[0]=htole32(12U<<16),packet[2]=htole32(1|(12U<<16));
	packet[3]=htole32(256|(8U<<16)),packet[4]=0;
	check(!ath12k_htc_receive(t,packet,20)&&t->htc_ready&&t->credits==12);
	check(ath12k_htc_receive(t,packet,20)==EBADMSG);
	packet[2]=htole32(3|(ATH12K_HTC_HTT<<16)),packet[3]=htole32((1U<<8)|(256U<<16));
	check(ath12k_htc_receive(t,packet,20)==EBADMSG);
	t->waiting=ATH12K_HTC_HTT;
	check(!ath12k_htc_receive(t,packet,20)&&t->endpoint[1].connected&&!t->waiting);
	t->waiting=ATH12K_HTC_WMI;
	packet[2]=htole32(3|(ATH12K_HTC_WMI<<16)),packet[3]=htole32((2U<<8)|(2048U<<16));
	check(!ath12k_htc_receive(t,packet,20)&&t->endpoint[2].flow&&t->endpoint[2].credits==12);
	check(!ath12k_htc_send(t,ATH12K_HTC_WMI,payload,sizeof(payload))&&t->endpoint[2].credits==11);
	check(le32toh(((uint32_t*)t->pipes[3].txbuf[0].cpu)[0])==(2|BIT(8)|(8U<<16)));
	check(le32toh(((uint32_t*)t->pipes[3].tx.desc.cpu)[1])>>16==16);
	*(uint32_t*)t->pipes[3].tx.remote.cpu=htole32(t->pipes[3].tx.position);
	check(!ath12k_ce_poll(t)&&!t->pipes[3].txbuf[0].cpu);
	t->endpoint[2].credits=0;
	check(ath12k_htc_send(t,ATH12K_HTC_WMI,payload,sizeof(payload))==EAGAIN);
	packet[0]=htole32(2|BIT(9)|(8U<<16)),packet[1]=htole32(8);
	packet[2]=htole32(1|(4U<<8)),packet[3]=htole32(2|(12U<<8));
	check(!ath12k_htc_receive(t,packet,16)&&t->endpoint[2].credits==12&&!t->queued);
	check(ath12k_htc_receive(t,packet,16)==EBADMSG&&t->endpoint[2].credits==12);
	packet[1]=htole32(9);
	check(ath12k_htc_receive(t,packet,16)==EBADMSG);
	service[0]=htole32(2|(268U<<16)),service[2]=htole32(ATH12K_WMI_SERVICE_READY);
	service[3]=htole32((ATH12K_WMI_TAG_SERVICE<<16)|128);
	service[4+offsetof(struct ath12k_wmi_service,rf_chains)/4]=htole32(2);
	service[4+offsetof(struct ath12k_wmi_service,max_scan)/4]=htole32(64);
	service[4+offsetof(struct ath12k_wmi_service,max_macs)/4]=htole32(2);
	service[36]=htole32((ATH12K_WMI_ARRAY_U32<<16)|128);
	memcpy(t->pipes[2].rxbuf[0].cpu,service,sizeof(service));
	((uint32_t*)t->pipes[2].status.desc.cpu)[0]=htole32(sizeof(service)<<16);
	*(uint32_t*)t->pipes[2].status.remote.cpu=htole32(4);
	check(!ath12k_ce_poll(t)&&!t->queued);
	*(uint32_t*)t->pipes[2].rx.remote.cpu=htole32(2);
	check(!ath12k_ce_poll(t)&&t->queued==1&&t->service_seen);
	check(!ath12k_transport_receive(&ar,&pipe,&skb)&&pipe==ATH12K_HTC_WMI&&skb->len==268);
	kfree_skb(skb);
	check(!t->queued);
	packet[0]=htole32(9|(8U<<16));
	check(ath12k_htc_receive(t,packet,16)==EBADMSG);
	packet[0]=htole32(2|(9U<<16));
	check(ath12k_htc_receive(t,packet,16)==EBADMSG);
	packet[0]=htole32(2|BIT(12)|(8U<<16));
	check(ath12k_htc_receive(t,packet,16)==ENOTSUP);
	packet[0]=htole32(2|(1U<<16));
	check(ath12k_htc_receive(t,packet,9)==EBADMSG);
	t->dp=zalloc(sizeof(*t->dp));
	check(t->dp);
	t->dp->ar=&ar,t->dp->config=ar.hw->dp,t->dp->num_banks=1;
	t->dp->banks=zalloc(sizeof(*t->dp->banks));
	check(t->dp->banks&&!ath12k_dma_alloc(&dev,t->dp->banks,64));
	/* A key change waits for frames still in the TX ring. */
	t->dp->tx_posted=1;
	check(ath12k_transport_flush(&ar,20)==ETIMEDOUT);
	t->dp->tx_posted=0;
	check(!ath12k_transport_flush(&ar,20));
	packet[0]=htole32(0x00080001),packet[1]=htole32(0xd00);
	packet[2]=htole32(0x00037d00),packet[3]=htole32(0x00020405);
	check(!ath12k_htc_receive(t,packet,16)&&t->dp->htt_version&&!t->queued);
	check(ath12k_htc_receive(t,packet,16)==EPROTO);
	packet[0]=htole32(1|(1U<<16));
	check(ath12k_htc_receive(t,packet,9)==EBADMSG);
	{
		unsigned start=checks;
		t->htc_received=40,t->dp->htt_version=false;
		memset(t->t2h,0,sizeof(t->t2h));
		for(unsigned type=0;type<256;type++){
			packet[0]=htole32(1|(16U<<16)),packet[1]=0;
			packet[2]=htole32(type?type:3U<<16),packet[3]=htole32(0x03020102);
			packet[4]=htole32(0x00000504),packet[5]=0;
			check(!ath12k_htc_receive(t,packet,24)&&t->t2h[type].received==1);
			bool handled=type==0||type==3||type==4||type==0x1e||type==0x1f||type==0x2b;
			if(!handled){
				check(!ath12k_transport_receive(&ar,&pipe,&skb)&&pipe==ATH12K_HTC_HTT);
				ath12k_transport_discard(&ar,pipe,skb->data,skb->len);
				kfree_skb(skb);
			}
			check(t->t2h[type].handled==(unsigned)handled&&t->t2h[type].discarded==(unsigned)!handled&&!t->queued);
			check(t->t2h[type].min_length==16&&t->t2h[type].max_length==16&&!t->t2h[type].errors);
		}
		log_info("ath12k all T2H paths synthetic: %u checks passed",checks-start);
	}
	{
		uint64_t cookie=0x525800000000010fULL;
		uint32_t reply[]={htole32(0x1c),htole32(cookie),htole32(cookie>>32),htole32(15|(3U<<8)|BIT(11))};
		t->census_stats[0]=(struct ath12k_htt_stats){.cookie=cookie,.type=15,.pending=true};
		check(ath12k_census_htt(t,reply,sizeof(reply))&&!t->census_stats[0].pending&&t->census_stats[0].status==3);
		check(ath12k_census_htt(t,reply,sizeof(reply))&&t->census_late==1);
		t->census_stats[1]=(struct ath12k_htt_stats){.cookie=cookie+1,.type=2,.pending=true};
		t->census_stats[2]=(struct ath12k_htt_stats){.cookie=cookie+2,.type=41,.pending=true};
		t->census_deadline[1]=t->census_deadline[2]=1,t->census_started=1,t->census_phase=8;
		t->peer_stats_pending=true,t->peer_stats_deadline=1;
		t->wmi_stats_pending=true,t->wmi_stats_deadline=1;
		ath12k_census_tick(t,3001);
		check(!t->census_stats[1].pending&&!t->wmi_stats_pending&&t->wmi_stats_stopped&&t->running&&!t->failed);
		check(!t->census_stats[2].pending&&!t->peer_stats_pending&&t->peer_stats_stopped);
		uint32_t wmi[]={htole32(0x1d004),htole32((70U<<16)|44),htole32(12),0,0,0,0,0,0,htole32(1),0,0,0,htole32(17U<<16)};
		check(ath12k_census_wmi(t,wmi,sizeof(wmi))&&t->census_late==2&&!t->wmi_stats_pending&&t->wmi_stats_stopped);
		uint32_t rejected[]={htole32(0x1d004),htole32((70U<<16)|4),0};
		check(ath12k_census_wmi(t,rejected,sizeof(rejected))&&!t->wmi_stats_pending&&t->wmi_stats_stopped);
		for(unsigned phase=1;phase<=2;phase++)for(unsigned tag=0;tag<4;tag++){
			uint32_t array[21]={htole32(0x1c),htole32(cookie+1),htole32(cookie>>32),htole32(2|BIT(11)|(68U<<16))};
			array[4]=htole32((tag==0?29:tag==1?30:tag==2?77:78)|(64U<<12));
			for(unsigned i=0;i<16;i++)array[5+i]=htole32(phase*100+tag*16+i);
			t->census_phase=phase,t->census_stats[1]=(struct ath12k_htt_stats){.cookie=cookie+1,.type=2,.pending=true};
			check(ath12k_census_htt(t,array,sizeof(array))&&t->census_error_phase[tag]==phase);
			for(unsigned i=0;i<16;i++)check(t->census_errors[tag][i]==phase*100+tag*16+i);
		}
		bool ready=t->dp->ready;
		struct ath12k_ring*status=&t->dp->ring[ATH12K_DP_STATUS],saved_status=*status;
		uint32_t descriptors[56]={0},remote=0,local=0;
		*status=(struct ath12k_ring){.ar=&ar,.layout={.words=28,.destination=true,.firmware=true},
			.total=56,.count=2,.ready=true,.desc={.cpu=descriptors},.remote={.cpu=&remote},.local={.cpu=&local}};
		t->dp->ready=true,t->dp->queue_result=(struct ath12k_reo_result){.number=33,.pending=true};
		t->reo_number=33,t->reo_sample=1,t->reo_deadline=1,t->census_phase=8;
		ath12k_census_tick(t,3001);
		check(t->reo_stopped&&t->reo_number==33&&t->dp->queue_result.pending&&t->running&&!t->failed);
		uint32_t*entry=(uint32_t*)status->desc.cpu+status->position;
		memset(entry,0,status->layout.words*4);
		entry[0]=htole32((285U<<1)|(104U<<10));
		entry[t->dp->config->status_header]=htole32(33);
		*(uint32_t*)status->remote.cpu=htole32((status->position+status->layout.words)%status->total);
		ath12k_census_tick(t,3002);
		check(t->reo_stopped&&!t->reo_number&&!t->dp->queue_result.pending&&t->running&&!t->failed);
		*status=saved_status;
		t->dp->ready=ready,t->reo_sample=0,t->reo_stopped=false;
		t->census_started=0,t->census_phase=0,t->wmi_stats_stopped=false;
		t->peer_stats_stopped=false;
		memset(t->census_stats,0,sizeof(t->census_stats));
	}
	{
		struct ath12k_wmi_mode mode=t->wmi.modes[0];
		struct ath12k_wmi_mac_phy mac[2]={t->wmi.mac[0],t->wmi.mac[1]};
		unsigned modes=t->wmi.num_modes,macs=t->wmi.num_mac;
		bool extended=t->wmi.extended;
		t->wmi.extended=true,t->wmi.num_modes=1,t->wmi.num_mac=2;
		t->wmi.modes[0]=(struct ath12k_wmi_mode){.id=5,.phys=3};
		t->wmi.mac[0]=(struct ath12k_wmi_mac_phy){.mode=5,.phy=0,.pdev=1,.bands=1};
		t->wmi.mac[1]=(struct ath12k_wmi_mac_phy){.mode=5,.phy=1,.pdev=2,.bands=2};
		ath12k_transport_census_start(&ar,0,2412);
		check(!t->census_started);
		t->census_enabled=true;
		ath12k_transport_census_start(&ar,0,2412);
		check(t->census_started&&t->census_pdev==1);
		unsigned tids=t->dp->num_reorder,credits=t->endpoint[2].credits;
		bool peer_active=t->peer_active;
		t->dp->num_reorder=17,t->peer_active=true,t->reo_stopped=true;
		ath12k_census_tick(t,t->census_started);
		check(t->census_phase==1&&t->wmi_stats_pending&&t->census_stats[0].pending&&t->census_stats[1].pending);
		check(t->census_stats[2].pending&&t->census_stats[2].type==41);
		check(!t->reo_sample&&!t->reo_number&&!t->reo_issued&&!t->dp->queue_result.pending);
		for(unsigned i=0;i<t->config->num_host;i++)if(t->pipes[i].tx.ready)
			*(uint32_t*)t->pipes[i].tx.remote.cpu=htole32(t->pipes[i].tx.position);
		check(!ath12k_ce_poll(t));
		t->dp->num_reorder=tids,t->peer_active=peer_active,t->reo_stopped=false,t->endpoint[2].credits=credits;
		t->census_phase=0,t->wmi_stats_pending=false;
		memset(t->census_stats,0,sizeof(t->census_stats));
		t->census_started=0;
		ath12k_transport_census_start(&ar,1,5180);
		check(t->census_started&&t->census_pdev==2);
		t->census_started=t->census_next=0;
		t->wmi.extended=extended,t->wmi.num_modes=modes,t->wmi.num_mac=macs;
		t->wmi.modes[0]=mode,t->wmi.mac[0]=mac[0],t->wmi.mac[1]=mac[1];
	}
	packet[0]=htole32(2|(4U<<16)),packet[1]=0,packet[2]=htole32(ATH12K_WMI_DIAGNOSTIC);
	check(!ath12k_htc_receive(t,packet,12)&&!t->queued&&!t->dropped);
	packet[2]=htole32(0xabcdef);
	for(unsigned i=0;i<ATH12K_EVENT_LIMIT;i++)check(!ath12k_htc_receive(t,packet,12));
	check(t->queued==ATH12K_EVENT_LIMIT&&!t->dropped);
	check(!ath12k_htc_receive(t,packet,12)&&t->queued==ATH12K_EVENT_LIMIT&&t->dropped==1&&t->overflow);
	check(!t->failed&&t->running);
	check(ath12k_transport_receive(&ar,&pipe,&skb)==EOVERFLOW&&!skb&&t->queued==ATH12K_EVENT_LIMIT);
	for(unsigned i=0;i<ATH12K_EVENT_LIMIT;i++){
		check(!ath12k_transport_receive(&ar,&pipe,&skb)&&pipe==ATH12K_HTC_WMI&&skb->len==4);
		kfree_skb(skb);
	}
	check(!t->queued&&ath12k_transport_receive(&ar,&pipe,&skb)==EAGAIN);
	check(!ath12k_htc_receive(t,packet,12)&&t->queued==1);
	check(!ath12k_transport_receive(&ar,&pipe,&skb)&&skb->len==4);
	kfree_skb(skb);
	t->state=ATH12K_TRANSPORT_READY;
	{
		unsigned start=checks;
		uint32_t mgmt[28]={htole32(2|(104U<<16)),0,htole32(0x7001),
			htole32((ATH12K_WMI_TAG_MGMT_RX<<16)|68),htole32(1),htole32(45)};
		mgmt[8]=htole32(24),mgmt[21]=htole32((ATH12K_WMI_ARRAY_BYTES<<16)|24),mgmt[22]=htole32(0x80);
		check((radio=zalloc(sizeof(*radio))));
		radio->ar=&ar;
		skb_queue_head_init(&radio->state_events);
		check((radio->hw=ieee80211_alloc_hw(0,&test_ops)));
		check((radio->events_queue=alloc_ordered_workqueue("ath12k-event-test",0)));
		INIT_DELAYED_WORK(&radio->events_work,ath12k_radio_events);
		radio->hw->priv=radio;
		radio->scan_cookie=42,radio->scan_id=0xa02b,radio->pdev=1;
		t->endpoint[2].credits=12;
		ath12k_radio_test_cancel_scan(radio->hw);
		check(radio->scan_cookie==42&&radio->scan_cancelled&&!radio->failed);
		uint32_t scan_event[]={htole32(0x3001),htole32((ATH12K_WMI_TAG_SCAN<<16)|28),
			htole32(BIT(4)),0,0,htole32(0xa001),htole32(0xa02c),0,0};
		check((skb=alloc_skb(sizeof(scan_event),0)));
		skb_put_data(skb,scan_event,sizeof(scan_event));
		check(!ath12k_radio_test_event(radio,skb)&&radio->scan_cookie==42&&radio->scan_cancelled);
		((uint32_t*)skb->data)[6]=htole32(0xa02b);
		check(!ath12k_radio_test_event(radio,skb)&&!radio->scan_cookie&&radio->scan_cancelled);
		selftest_wait_while(radio->scan_cookie)task_yield();
		kfree_skb(skb),skb=NULL;
		*(uint32_t*)t->pipes[3].tx.remote.cpu=htole32(t->pipes[3].tx.position);
		check(!ath12k_ce_poll(t));
		struct cfg80211_scan_request request={.cookie=43,.n_channels=1,.freqs={2412},.active=true};
		radio->created=true;
		size_t bar_size=ar.bar_size;
		uint64_t completed=t->pipes[3].completed;
		ar.bar_size=0;
		int scan_error=ath12k_radio_test_start_scan(radio->hw,&request);
		ar.bar_size=bar_size;
		check(!scan_error&&radio->scan_cookie==43&&radio->failed&&t->failed);
		radio->scan_cookie=0,radio->failed=false,radio->created=false,t->failed=false;
		*(uint32_t*)t->pipes[3].tx.remote.cpu=htole32(t->pipes[3].tx.position);
		check(!ath12k_ce_poll(t));
		t->pipes[3].completed=completed;
		mutex_lock_uninterruptible(&radio->hw->wiphy->lock),state_locked=true;
		for(unsigned i=0;i<=ATH12K_EVENT_LIMIT;i++)check(!ath12k_htc_receive(t,mgmt,sizeof(mgmt)));
		check(t->overflow&&t->queued==ATH12K_EVENT_LIMIT);
		uint32_t reg[23]={htole32(2|(84U<<16)),0,htole32(0x3a001),
			htole32((609U<<16)|56),0,0,htole32(0x3030)};
		reg[16]=htole32(1),reg[18]=htole32((18U<<16)|16),reg[19]=htole32((608U<<16)|12);
		reg[20]=htole32(2402|(2482U<<16)),reg[21]=htole32(40|(20U<<16));
		check(!ath12k_htc_receive(t,reg,sizeof(reg))&&t->queued==ATH12K_EVENT_LIMIT);
		check(t->regulatory[0].generation==1&&t->regulatory[0].valid&&t->reg_blocked);
		queue_delayed_work(radio->events_queue,&radio->events_work,0);
		selftest_wait_while(__atomic_load_n(&radio->management_rx,__ATOMIC_RELAXED)<ATH12K_EVENT_LIMIT)task_msleep(1);
		check(__atomic_load_n(&radio->management_rx,__ATOMIC_RELAXED)==ATH12K_EVENT_LIMIT);
		packet[2]=htole32(0x3001);
		mutex_lock_uninterruptible(&t->lock);
		int receive=ath12k_htc_receive(t,packet,12);
		if(!receive)receive=ath12k_htc_receive(t,mgmt,sizeof(mgmt));
		mutex_unlock(&t->lock);
		check(!receive);
		selftest_wait_while(__atomic_load_n(&radio->management_rx,__ATOMIC_RELAXED)==ATH12K_EVENT_LIMIT)task_msleep(1);
		__atomic_store_n(&radio->stopping,true,__ATOMIC_RELEASE);
		cancel_delayed_work_sync(&radio->events_work);
		check(radio->management_rx==ATH12K_EVENT_LIMIT+1&&radio->state_events.qlen==1);
		check(radio->event_losses==1&&!radio->failed&&!t->failed&&t->running);
		check(t->regulatory[0].generation==1&&t->regulatory[0].valid&&!t->queued);
		t->regulatory[0].generation=0,t->regulatory[0].valid=false;
		t->reg_blocked=false;
		mutex_unlock(&radio->hw->wiphy->lock),state_locked=false;
		while((skb=skb_dequeue(&radio->state_events)))kfree_skb(skb);
		destroy_workqueue(radio->events_queue),ieee80211_free_hw(radio->hw),free(radio),radio=NULL;
		progress.t=t;
		check((progress.queue=alloc_ordered_workqueue("ath12k-credit-test",0)));
		INIT_DELAYED_WORK(&progress.work,progress_work);
		t->endpoint[2].credits=0;
		uint64_t before=t->pipes[3].completed;
		queue_delayed_work(progress.queue,&progress.work,0);
		for(unsigned tid=0;tid<ATH12K_DP_PEER_TIDS;tid++){
			static struct ath12k_wmi_command command;
			check(!ath12k_wmi_peer_reorder(&command,0,(uint8_t[]){2,1,2,3,4,5},tid,0x10000+tid*4096));
			check(!ath12k_transport_command_sync(&ar,&command));
			mutex_lock_uninterruptible(&t->lock);
			bool complete=t->pipes[3].completed==before+tid+1&&t->pipes[3].completed==t->pipes[3].submitted;
			mutex_unlock(&t->lock);
			check(complete);
		}
		__atomic_store_n(&progress.stop,true,__ATOMIC_RELEASE);
		cancel_delayed_work_sync(&progress.work);
		check(!progress.error&&!t->failed&&t->running);
		destroy_workqueue(progress.queue),progress.queue=NULL;
		log_info("ath12k event and credit progress: %u checks passed",checks-start);
	}
	{
		const uint64_t cookie=0x1234567827000001ULL;
		enum ath12k_qmi_state qmi_state=ar.qmi.state;
		uint32_t stats_reply[]={htole32(1|(16U<<16)),0,htole32(0x1c),
			htole32(cookie),htole32(cookie>>32),htole32(15|BIT(11))};
		unsigned position=t->pipes[4].tx.position,start=checks;
		check(ath12k_transport_sring_request(&ar,1,cookie)==EPERM&&t->pipes[4].tx.position==position);
		t->diagnostic=true,t->dp->htt_version=false;
		check(ath12k_transport_sring_request(&ar,1,cookie)==ENOTCONN);
		t->dp->htt_version=true;
		check(!ath12k_transport_sring_request(&ar,1,cookie)&&t->sring.pending&&t->sring.cookie==cookie);
		check(t->sring_result==EINPROGRESS&&t->sring_requests==1&&!t->command_pending);
		check(ath12k_transport_sring_request(&ar,1,cookie+1)==EBUSY);
		stats_reply[4]=htole32((cookie>>32)+1);
		check(!ath12k_htc_receive(t,stats_reply,sizeof(stats_reply))&&t->sring.pending&&t->queued==1);
		check(!ath12k_transport_receive(&ar,&pipe,&skb)&&pipe==ATH12K_HTC_HTT);
		kfree_skb(skb);
		stats_reply[0]=htole32(2|(16U<<16)),stats_reply[4]=htole32(cookie>>32);
		check(!ath12k_htc_receive(t,stats_reply,sizeof(stats_reply))&&t->sring.pending&&t->queued==1);
		check(!ath12k_transport_receive(&ar,&pipe,&skb)&&pipe==ATH12K_HTC_WMI);
		kfree_skb(skb);
		stats_reply[0]=htole32(1|(16U<<16)),stats_reply[5]=htole32(15|(3U<<8)|BIT(11));
		check(!ath12k_htc_receive(t,stats_reply,sizeof(stats_reply))&&!t->sring.pending&&t->sring.done);
		check(t->sring.status==3&&t->sring_result==EREMOTEIO&&!t->queued&&t->running&&!t->failed);
		check(ath12k_transport_sring_request(&ar,1,cookie)==EALREADY);
		*(uint32_t*)t->pipes[4].tx.remote.cpu=htole32(t->pipes[4].tx.position);
		check(!ath12k_ce_poll(t));
		check(!ath12k_transport_sring_request(&ar,1,cookie+1));
		stats_reply[3]=htole32(cookie+1),stats_reply[5]=htole32(15|BIT(11)|(4U<<16));
		check(!ath12k_htc_receive(t,stats_reply,sizeof(stats_reply))&&!t->sring.pending);
		check(t->sring_result==EBADMSG&&t->running&&!t->failed&&!t->queued);
		*(uint32_t*)t->pipes[4].tx.remote.cpu=htole32(t->pipes[4].tx.position);
		check(!ath12k_ce_poll(t));
		check(!ath12k_transport_sring_request(&ar,1,cookie+2));
		ar.qmi.state=ATH12K_QMI_FW_READY;
		check(!ath12k_transport_step(&ar,t->sring_deadline)&&!t->sring.pending);
		check(t->sring_result==ETIMEDOUT&&t->running&&!t->failed);
		ar.qmi.state=qmi_state;
		check(!ath12k_transport_sring_request(&ar,1,cookie+3));
		t->sring.pending=false;
		check(ath12k_transport_sring_request(&ar,1,cookie+4)==E2BIG);
		t->diagnostic=false;
		log_info("ath12k SRING transport synthetic: %u checks passed",checks-start);
	}
	bool handled;
	uint32_t reg_event[16]={htole32(0x3a001),htole32((609U<<16)|56),htole32(3),0,htole32(0x5355)};
	check(!ath12k_control_event(t,reg_event,sizeof(reg_event),&handled)&&handled);
	check(t->regulatory[0].generation==1&&t->regulatory[0].status==3&&!t->regulatory[0].valid);
	check(!ath12k_control_event(t,reg_event,sizeof(reg_event),&handled)&&t->regulatory[0].generation==2);
	reg_event[3]=htole32(1);
	check(!ath12k_control_event(t,reg_event,sizeof(reg_event),&handled)&&t->regulatory[1].generation==1);
	check(t->regulatory[0].generation==2);
	reg_event[2]=htole32(6);
	check(ath12k_control_event(t,reg_event,sizeof(reg_event),&handled)==EBADMSG&&t->regulatory[1].generation==1);
	check(t->reg_blocked&&t->failed&&!t->running);
	t->failed=false,t->running=true,t->reg_blocked=false;
	uint32_t response[7]={htole32(0x5001),htole32((40U<<16)|16),htole32(4),0,0,htole32(1)};
	t->reply=(struct ath12k_wmi_expect){.event=0x5001,.tag=40,.id=3,.status_offset=12,.minimum=16};
	t->command_pending=true;
	check(!ath12k_control_event(t,response,24,&handled)&&!handled&&t->command_pending);
	response[2]=htole32(3);
	check(!ath12k_control_event(t,response,24,&handled)&&handled&&!t->command_pending);
	check(t->command_result==EREMOTEIO&&t->command_done.done&&!selftest_wait_completion(&t->command_done));
	t->command_pending=true;
	response[1]=htole32((40U<<16)|12);
	check(ath12k_control_event(t,response,20,&handled)==EBADMSG&&t->command_pending);
	response[1]=htole32((40U<<16)|16),response[5]=0;
	check(!ath12k_control_event(t,response,24,&handled)&&handled&&!t->command_result);
	check(t->command_done.done&&!selftest_wait_completion(&t->command_done));
	check(!ath12k_control_event(t,response,24,&handled)&&!handled);
	uint32_t key_reply[]={htole32(0x5003),htole32((42U<<16)|24),0,0,0,htole32(3),htole32(1),0};
	t->reply=(struct ath12k_wmi_expect){.event=0x5003,.tag=42,.id=2,
		.id_offset=12,.status_offset=20,.minimum=24};
	t->command_pending=true;
	check(!ath12k_control_event(t,key_reply,sizeof(key_reply),&handled)&&!handled&&t->command_pending);
	key_reply[5]=htole32(2),key_reply[7]=htole32(9);
	check(!ath12k_control_event(t,key_reply,sizeof(key_reply),&handled)&&handled&&t->command_result==EREMOTEIO);
	t->command_pending=true;
	key_reply[1]=htole32((42U<<16)|20);
	check(ath12k_control_event(t,key_reply,28,&handled)==EBADMSG&&t->command_pending);
	key_reply[1]=htole32((42U<<16)|24),key_reply[7]=0;
	check(!ath12k_control_event(t,key_reply,sizeof(key_reply),&handled)&&handled&&!t->command_result);
	t->reply.id=0,t->command_pending=true;
	check(!ath12k_control_event(t,key_reply,sizeof(key_reply),&handled)&&!handled&&t->command_pending);
	key_reply[5]=0,key_reply[6]=0;
	check(!ath12k_control_event(t,key_reply,sizeof(key_reply),&handled)&&handled&&!t->command_result);
	uint32_t mode_reply[]={htole32(0x4010),htole32(0x02060010),0,0,htole32(1),0};
	t->reply=(struct ath12k_wmi_expect){.event=0x4010,.tag=518,
		.status_offset=UINT_MAX,.minimum=16};
	t->command_pending=true;
	check(!ath12k_control_event(t,mode_reply,sizeof(mode_reply),&handled)&&handled&&!t->command_pending);
	check(t->command_done.done&&!selftest_wait_completion(&t->command_done));
	t->command_pending=true;
	mode_reply[1]=htole32(0x02040010);
	check(ath12k_control_event(t,mode_reply,sizeof(mode_reply),&handled)==ENOENT&&t->command_pending);
	mode_reply[1]=htole32(0x0206000c);
	check(ath12k_control_event(t,mode_reply,20,&handled)==EBADMSG&&t->command_pending);
	uint32_t captured_dbs[]={htole32(0x00200202),htole32(0x1008),htole32(0x4010),
		htole32(0x02060010),0,0,htole32(1),0,htole32(0x6efd0401),htole32(0x00100202)};
	t->endpoint[2].credits=10;
	check(!ath12k_htc_receive(t,captured_dbs,sizeof(captured_dbs))&&
		!t->command_pending&&t->endpoint[2].credits==12&&t->dp->htt_version&&!t->queued);
	t->command_pending=false;
	t->peer_active=true,t->peer.vdev=0;
	memcpy(t->peer.address,(uint8_t[]){2,1,2,3,4,5},6);
	uint32_t peer_packet[]={htole32((16U<<16)|1),0,
		htole32(0x1e|(42U<<16)),htole32(0x03020102),htole32(0x12340504),htole32(0x789a)};
	check(!ath12k_htc_receive(t,peer_packet,sizeof(peer_packet))&&t->peer.mapped&&!t->queued);
	check(t->peer.id==42&&t->peer.ast==0x1234&&t->peer.hash==0x789a);
	peer_packet[2]=htole32(0x1f|(41U<<16));
	check(!ath12k_htc_receive(t,peer_packet,sizeof(peer_packet))&&t->peer.mapped);
	peer_packet[2]=htole32(0x1f|(42U<<16));
	check(!ath12k_htc_receive(t,peer_packet,sizeof(peer_packet))&&!t->peer.mapped);
	t->peer_active=false;
	ar.qmi.state=ATH12K_QMI_FW_READY;
	t->diagnostic=true;
	uint64_t now=timer_read_milliseconds();
	t->state=ATH12K_TRANSPORT_ECHO_PRE,t->deadline=now+1000;
	t->endpoint[2].credits=0;
	unsigned position=t->pipes[3].tx.position;
	check(ath12k_transport_step(&ar,now)==EAGAIN&&
		t->probe_cookie==0x230000&&!t->probe_wait&&!t->command_pending&&t->pipes[3].tx.position==position);
	t->endpoint[2].credits=1;
	check(ath12k_transport_step(&ar,now)==EAGAIN&&
		t->probe_wait&&t->command_pending&&t->pipes[3].tx.position!=position);
	position=t->pipes[3].tx.position;
	check(ath12k_transport_step(&ar,now)==EAGAIN&&t->pipes[3].tx.position==position);
	uint32_t echo_packet[]={htole32(0x000c0002),0,htole32(0x1d001),htole32(0x00360004),htole32(0x230001)};
	check(ath12k_htc_receive(t,echo_packet,sizeof(echo_packet))==EPROTO&&t->command_pending);
	echo_packet[0]=htole32(0x000c0001),echo_packet[4]=htole32(0x230000);
	check(!ath12k_htc_receive(t,echo_packet,sizeof(echo_packet))&&t->command_pending&&t->queued==1);
	check(!ath12k_transport_receive(&ar,&pipe,&skb)&&pipe==ATH12K_HTC_HTT&&skb->len==12);
	kfree_skb(skb);
	echo_packet[0]=htole32(0x000c0002);
	check(!ath12k_htc_receive(t,echo_packet,sizeof(echo_packet))&&!t->command_pending&&!t->queued);
	*(uint32_t*)t->pipes[3].tx.remote.cpu=htole32(position);
	check(ath12k_transport_step(&ar,now)==EAGAIN&&
		t->state==ATH12K_TRANSPORT_VERSION&&!t->probe_cookie&&!t->probe_wait);
	t->diagnostic=false;
	t->state=ATH12K_TRANSPORT_READY;
	uint8_t management[64]={0xb0};
	t->reg_blocked=true;
	check(ath12k_transport_mgmt(&ar,0,5180,management,sizeof(management))==EBUSY&&!t->failed);
	static struct ath12k_wmi_command blocked_command;
	uint32_t blocked_vdev=0;
	check(!ath12k_wmi_command(&blocked_command,ATH12K_WMI_VDEV_START,ATH12K_WMI_TAG_VDEV_START,&blocked_vdev,1));
	check(ath12k_transport_command(&ar,&blocked_command,NULL)==EBUSY&&!t->failed);
	check(ath12k_transport_reg_applied(&ar,0,1)==EAGAIN&&t->reg_blocked);
	check(!ath12k_transport_reg_applied(&ar,0,2)&&!t->reg_blocked);
	uint32_t valid_reg[21]={htole32(0x3a001),htole32((609U<<16)|56),0,0,htole32(0x3030)};
	valid_reg[14]=htole32(1),valid_reg[16]=htole32((18U<<16)|16),valid_reg[17]=htole32((608U<<16)|12);
	valid_reg[18]=htole32(2402|(2482U<<16)),valid_reg[19]=htole32(40|(20U<<16));
	check(!ath12k_control_event(t,valid_reg,sizeof(valid_reg),&handled)&&handled&&t->reg_blocked);
	check(t->regulatory[0].generation==3&&t->regulatory[0].valid&&!t->regulatory[0].status);
	struct ath12k_tx_request blocked_tx={0};
	check(ath12k_transport_tx(&ar,&blocked_tx,management,sizeof(management))==EBUSY&&!t->failed);
	check(ath12k_transport_reg_applied(&ar,0,2)==EAGAIN&&t->reg_blocked);
	check(!ath12k_transport_reg_applied(&ar,0,3)&&!t->reg_blocked);
	t->endpoint[2].credits=0;
	check(ath12k_transport_mgmt(&ar,0,5180,management,sizeof(management))==EAGAIN&&!t->mgmt_queued);
	t->endpoint[2].credits=12;
	check(!ath12k_transport_mgmt(&ar,0,5180,management,sizeof(management))&&t->mgmt_queued==1);
	struct ath12k_packet*owner=&t->management->packet[1];
	struct ath12k_packet*found;
	check(!ath12k_packet_lookup(t->management,owner->cookie,owner->dma,&found));
	response[0]=htole32(0x7006),response[1]=htole32((423U<<16)|20);
	response[2]=htole32(owner->cookie),response[3]=htole32(1),response[4]=0,response[5]=0,response[6]=0;
	check(!ath12k_control_event(t,response,sizeof(response),&handled)&&handled);
	check(t->mgmt_completed==1&&t->mgmt_failed==1);
	check(ath12k_control_event(t,response,sizeof(response),&handled)==EBADMSG);
	check(t->mgmt_completed==1&&t->mgmt_queued==1);
	ar.bar=NULL;
	check(ath12k_transport_mgmt(&ar,0,5180,management,sizeof(management))==EIO&&t->failed);
	ar.bar=mapping;
	owner=&t->management->packet[2];
	check(!ath12k_packet_lookup(t->management,owner->cookie,owner->dma,&found));
	t->sring=(struct ath12k_htt_stats){.cookie=0x27000005,.pending=true},t->sring_result=EINPROGRESS;
	check(ath12k_transport_quiesce(&ar,false)==EBUSY&&!t->running);
	check(!t->sring.pending&&t->sring_result==ENOTCONN&&!t->sring.done);
	check(t->dp&&t->dp->banks[0].cpu);
	check(ath12k_transport_send(&ar,ATH12K_HTC_WMI,payload,sizeof(payload))==ENOTCONN);
	check(!ath12k_transport_quiesce(&ar,true)&&!t->published&&!t->dp&&!t->management);
	check(!ath12k_transport_destroy(&ar)&&!ar.transport);
	t=NULL;
	check((radio=zalloc(sizeof(*radio))));
	radio->ar=&ar,radio->scan_cookie=42;
	skb_queue_head_init(&radio->state_events);
	check((radio->hw=ieee80211_alloc_hw(0,&test_ops)));
	check((radio->queue=alloc_ordered_workqueue("ath12k-reset-test",0)));
	INIT_DELAYED_WORK(&radio->work,idle_work);
	check((radio->events_queue=alloc_ordered_workqueue("ath12k-reset-events",0)));
	INIT_DELAYED_WORK(&radio->events_work,idle_work);
	ar.radio=radio;
	int reset_error=ath12k_pci_test_failed_reset(&ar);
	if(!ar.radio)radio=NULL;
	check(reset_error==EIO&&radio&&ar.radio==radio&&radio->scan_cookie==42);
	ar.radio=NULL;
	log_info("ath12k transport self-test: %u checks passed",checks);
	r=0;
out:
	ar.bar=mapping;
	if(progress.queue){
		__atomic_store_n(&progress.stop,true,__ATOMIC_RELEASE);
		cancel_delayed_work_sync(&progress.work);
		destroy_workqueue(progress.queue);
	}
	if(radio){
		__atomic_store_n(&radio->stopping,true,__ATOMIC_RELEASE);
		if(radio->events_queue){
			cancel_delayed_work_sync(&radio->events_work);
			destroy_workqueue(radio->events_queue);
		}
		if(radio->queue){cancel_delayed_work_sync(&radio->work);destroy_workqueue(radio->queue);}
		if(state_locked)mutex_unlock(&radio->hw->wiphy->lock);
		while((skb=skb_dequeue(&radio->state_events)))kfree_skb(skb);
		if(radio->hw)ieee80211_free_hw(radio->hw);
		free(radio);
	}
	if(t){
		int cleanup=ath12k_transport_quiesce(&ar,true);
		if(cleanup)return cleanup;
		ath12k_transport_destroy(&ar);
	}
	free(ar.bar);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_transport,"ath12k-transport","ath12k CE ownership and HTC protocol",transport_selftest,SELFTEST_DEFAULT);
