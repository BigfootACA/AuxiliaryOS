/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-transport-test"
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/transport-internal.h"

static int transport_selftest(void){
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_transport*t=NULL;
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
	packet[0]=htole32(1|(4U<<16)),packet[1]=0,packet[2]=htole32(0x030100);
	check(!ath12k_htc_receive(t,packet,12)&&t->dp->htt_version&&!t->queued);
	check(ath12k_htc_receive(t,packet,12)==EPROTO);
	packet[0]=htole32(1|(1U<<16));
	check(ath12k_htc_receive(t,packet,9)==EBADMSG);
	packet[0]=htole32(2|(4U<<16)),packet[1]=0,packet[2]=htole32(ATH12K_WMI_DIAGNOSTIC);
	check(!ath12k_htc_receive(t,packet,12)&&!t->queued&&!t->dropped);
	packet[2]=htole32(0xabcdef);
	for(unsigned i=0;i<32;i++)check(!ath12k_htc_receive(t,packet,12));
	check(t->queued==32&&!t->dropped);
	check(!ath12k_htc_receive(t,packet,12)&&t->queued==32&&t->dropped==1&&t->overflow);
	check(!t->failed&&t->running);
	check(ath12k_transport_receive(&ar,&pipe,&skb)==EOVERFLOW&&!skb&&t->queued==32);
	for(unsigned i=0;i<32;i++){
		check(!ath12k_transport_receive(&ar,&pipe,&skb)&&pipe==ATH12K_HTC_WMI&&skb->len==4);
		kfree_skb(skb);
	}
	check(!t->queued&&ath12k_transport_receive(&ar,&pipe,&skb)==EAGAIN);
	check(!ath12k_htc_receive(t,packet,12)&&t->queued==1);
	check(!ath12k_transport_receive(&ar,&pipe,&skb)&&skb->len==4);
	kfree_skb(skb);
	t->state=ATH12K_TRANSPORT_READY;
	bool handled;
	uint32_t response[7]={htole32(0x5001),htole32((40U<<16)|16),htole32(4),0,0,htole32(1)};
	t->reply=(struct ath12k_wmi_expect){.event=0x5001,.tag=40,.id=3,.status_offset=12,.minimum=16};
	t->command_pending=true;
	check(!ath12k_control_event(t,response,24,&handled)&&!handled&&t->command_pending);
	response[2]=htole32(3);
	check(!ath12k_control_event(t,response,24,&handled)&&handled&&!t->command_pending);
	check(t->command_result==EREMOTEIO&&!wait_for_completion_timeout(&t->command_done,10));
	t->command_pending=true;
	response[1]=htole32((40U<<16)|12);
	check(ath12k_control_event(t,response,20,&handled)==EBADMSG&&t->command_pending);
	response[1]=htole32((40U<<16)|16),response[5]=0;
	check(!ath12k_control_event(t,response,24,&handled)&&handled&&!t->command_result);
	check(!wait_for_completion_timeout(&t->command_done,10));
	check(!ath12k_control_event(t,response,24,&handled)&&!handled);
	uint8_t management[64]={0xb0};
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
	check(ath12k_transport_quiesce(&ar,false)==EBUSY&&!t->running);
	check(t->dp&&t->dp->banks[0].cpu);
	check(ath12k_transport_send(&ar,ATH12K_HTC_WMI,payload,sizeof(payload))==ENOTCONN);
	check(!ath12k_transport_quiesce(&ar,true)&&!t->published&&!t->dp&&!t->management);
	check(!ath12k_transport_destroy(&ar)&&!ar.transport);
	t=NULL;
	log_info("ath12k transport self-test: %u checks passed",checks);
	r=0;
out:
	ar.bar=mapping;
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
