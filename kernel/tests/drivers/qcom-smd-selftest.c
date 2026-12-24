/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMD channel framing, flow control and lifetime checks. */

#define TAG "qcom-smd-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdatomic.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../drivers/remoteproc/rpmsg/qcom-smd/qcom-smd.h"

#define TEST_FIFO_SIZE 128U
#define TEST_TIMEOUT_MS 100U

typedef struct smd_fixture{
	uint8_t info[88];
	uint8_t tx[TEST_FIFO_SIZE];
	uint8_t rx[TEST_FIFO_SIZE];
	qcom_smd_channel*channel;
	unsigned callbacks;
	size_t last_length;
	uint8_t last_data[64];
	int callback_result;
}smd_fixture;

typedef struct smd_send_job{
	qcom_smd_channel*channel;
	const void*data;
	size_t length;
	int result;
}smd_send_job;

typedef struct smd_race{
	qcom_smd_channel*channel;
	completion entered;
	completion release;
	_Atomic int destroy_started;
	_Atomic int destroy_done;
	_Atomic int rx_result;
}smd_race;

typedef struct smd_notify_fixture{
	qcom_smd_edge edge;
	completion ran;
	int result;
	int notify_wait;
	unsigned hook_calls;
	bool observed_removing;
}smd_notify_fixture;

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good){
		passed++;
		return true;
	}
	failed++;
	log_error("FAIL: %s",message);
	return false;
}

static uint32_t test_read_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void test_write_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

static int fixture_callback(
	qcom_smd_channel*channel,const void*data,size_t length,void*private
){
	smd_fixture*fixture=private;
	(void)channel;
	fixture->callbacks++;
	fixture->last_length=length;
	if(length<=sizeof(fixture->last_data)&&data)
		memcpy(fixture->last_data,data,length);
	return fixture->callback_result;
}

static qcom_smd_channel*fixture_open(smd_fixture*fixture,bool word){
	size_t info_size=word?sizeof(smd_channel_info_word_pair):
		sizeof(smd_channel_info_pair);
	memzero(fixture,sizeof(*fixture));
	fixture->channel=qcom_smd_channel_create(NULL,"test",fixture->info,info_size,
		word,fixture->tx,fixture->rx,TEST_FIFO_SIZE);
	if(!fixture->channel)return NULL;
	qcom_smd_info_set(fixture->channel,false,SMD_INFO_STATE,
		QCOM_SMD_CHANNEL_OPENED);
	if(qcom_smd_channel_open(fixture->channel,TEST_TIMEOUT_MS))return NULL;
	return fixture->channel;
}

static int ring_push(
	qcom_smd_channel*channel,bool receive,const void*data,size_t length
){
	uint8_t*ring=receive?channel->rx_fifo:channel->tx_fifo;
	uint32_t head=qcom_smd_info_get(channel,receive?false:true,SMD_INFO_HEAD);
	uint32_t tail=qcom_smd_info_get(channel,receive?false:true,SMD_INFO_TAIL);
	size_t used=(head-tail)&(uint32_t)(channel->fifo_size-1U),first;
	if(head>=channel->fifo_size||tail>=channel->fifo_size||
		used+length>channel->fifo_size-1U)return ENOSPC;
	first=MIN(length,(size_t)channel->fifo_size-head);
	memcpy(ring+head,data,first);
	if(first<length)memcpy(ring,(const uint8_t*)data+first,length-first);
	head=(head+(uint32_t)length)&(uint32_t)(channel->fifo_size-1U);
	qcom_smd_info_set(channel,receive?false:true,SMD_INFO_HEAD,head);
	return 0;
}

static int rx_packet(qcom_smd_channel*channel,const void*data,size_t length){
	uint8_t header[QCOM_SMD_PACKET_HEADER_LEN]={0};
	int r;
	test_write_le32(header,(uint32_t)length);
	if((r=ring_push(channel,true,header,sizeof(header))))return r;
	return length?ring_push(channel,true,data,length):0;
}

static int send_wait_worker(void*private){
	smd_send_job*job=private;
	job->result=qcom_smd_channel_send(job->channel,job->data,job->length,true);
	return 0;
}

static int destroy_worker(void*private){
	smd_race*race=private;
	atomic_store_explicit(&race->destroy_started,1,memory_order_release);
	(void)qcom_smd_channel_destroy(race->channel);
	atomic_store_explicit(&race->destroy_done,1,memory_order_release);
	return 0;
}

static int race_callback(
	qcom_smd_channel*channel,const void*data,size_t length,void*private
){
	smd_race*race=private;
	(void)channel;
	(void)data;
	(void)length;
	complete(&race->entered);
	(void)wait_for_completion_timeout(&race->release,TEST_TIMEOUT_MS);
	return 0;
}

static int rx_owner_worker(void*private){
	smd_race*race=private;
	int r=qcom_smd_channel_rx(race->channel,race_callback,race);
	atomic_store_explicit(&race->rx_result,r,memory_order_release);
	return 0;
}

static task*start_task(const char*name,int(*fn)(void*),void*private){
	task*t=task_create_kernel_ex(name,fn,private,TASK_PRIORITY_DEFAULT,false);
	if(!t)return NULL;
	if(task_start(t)){
		task_free(t);
		return NULL;
	}
	return t;
}

typedef struct smd_handshake_peer{
	qcom_smd_channel*channel;
	bool irq,stall;
}smd_handshake_peer;

static void handshake_work(work_struct*work){
	(void)work;
}

static void removing_notify_work(work_struct*work){
	smd_notify_fixture*fixture=container_of(work,smd_notify_fixture,edge.work);
	complete(&fixture->ran);
}

static void notify_teardown_hook(qcom_smd_edge*edge){
	smd_notify_fixture*fixture=container_of(edge,smd_notify_fixture,edge);
	fixture->hook_calls++;
	if(fixture->hook_calls==1U){
		fixture->result=qcom_smd_edge_notify(edge);
		fixture->notify_wait=wait_for_completion_timeout(
			&fixture->ran,TEST_TIMEOUT_MS
		);
	}else if(fixture->hook_calls==2U)
		fixture->observed_removing=edge->removing;
}

static void smd_notify_removal_case(void){
	smd_notify_fixture fixture={0};
	qcom_smd_channel channel={0};
	completion_init(&fixture.ran,"smd-removing-notify");
	spinlock_init(&fixture.edge.lock);
	INIT_WORK(&fixture.edge.work,removing_notify_work);
	fixture.edge.channels=&channel;
	channel.edge=&fixture.edge;
	channel.removing=true;
	fixture.edge.teardown_hook=notify_teardown_hook;
	check(qcom_smd_unregister_edge(&fixture.edge)==EBUSY,
		"teardown publishes removal before the edge work cancellation");
	check(fixture.hook_calls>=1U&&fixture.result==ENODEV,
		"a teardown notification is rejected after edge removal starts");
	check(fixture.notify_wait==ETIMEDOUT,
		"a rejected teardown notification does not complete queued work");
	check(wait_for_completion_timeout(&fixture.ran,TEST_TIMEOUT_MS)==ETIMEDOUT,
		"an SMD IRQ cannot queue work on a removing edge");
	(void)cancel_work_sync(&fixture.edge.work);
}

static void smd_notify_rollback_case(void){
	smd_notify_fixture fixture={0};
	qcom_smd_channel channel={0};
	completion_init(&fixture.ran,"smd-rollback-notify");
	spinlock_init(&fixture.edge.lock);
	INIT_WORK(&fixture.edge.work,removing_notify_work);
	fixture.edge.channels=&channel;
	channel.edge=&fixture.edge;
	channel.removing=true;
	fixture.edge.teardown_hook=notify_teardown_hook;
	check(qcom_smd_unregister_edge(&fixture.edge)==EBUSY,
		"an SMD edge rollback reports a retained busy channel");
	check(fixture.hook_calls>=2U&&!fixture.observed_removing,
		"rollback clears removal under the edge lock before IRQ reenable");
	check(fixture.notify_wait==ETIMEDOUT,
		"rollback notification does not complete queued work");
	check(wait_for_completion_timeout(&fixture.ran,TEST_TIMEOUT_MS)==ETIMEDOUT,
		"rollback notification does not queue work");
	(void)cancel_work_sync(&fixture.edge.work);
}

static int handshake_peer(void*private){
	smd_handshake_peer*peer=private;
	qcom_smd_channel*channel=peer->channel;
	for(unsigned phase=0;phase<(peer->irq&&!peer->stall?2U:1U);phase++){
		qcom_smd_channel_state state=phase?QCOM_SMD_CHANNEL_OPENED:QCOM_SMD_CHANNEL_OPENING;
		int error=wait_event_timeout(&channel->state_event,
			qcom_smd_info_get(channel,true,SMD_INFO_STATE)==state,1000);
		if(error)return error;
		qcom_smd_info_set(channel,false,SMD_INFO_STATE,state);
		if(peer->irq)qcom_smd_edge_notify(channel->edge);
		else schedule_work(&channel->edge->work);
	}
	return 0;
}

static int smd_irq_handshake_cases(void){
	/* Queue only, IRQ notified, then a peer that stops after its OPENING. */
	for(unsigned mode=0;mode<3;mode++){
		smd_fixture fixture={0};
		qcom_smd_edge edge={0};
		qcom_smd_channel*channel;
		smd_handshake_peer job={.irq=mode!=0,.stall=mode==2};
		bool opens=mode==1;
		task*peer;
		int result,code=0;
		spinlock_init(&edge.lock);
		INIT_WORK(&edge.work,handshake_work);
		channel=qcom_smd_channel_create(&edge,"irq-open",fixture.info,
			sizeof(smd_channel_info_word_pair),true,fixture.tx,fixture.rx,TEST_FIFO_SIZE);
		if(!check(channel!=NULL,"allocate an IRQ-driven SMD handshake"))return ENOMEM;
		job.channel=channel;
		peer=start_task("smd-irq-peer",handshake_peer,&job);
		if(!check(peer!=NULL,"start a peer that only signals the SMD IRQ")){
			qcom_smd_channel_destroy(channel);
			return ENOMEM;
		}
		result=qcom_smd_channel_open(channel,1000);
		check(result==(opens?0:ETIMEDOUT),opens?
			"IRQ state changes complete open without edge work refreshing them":
			job.stall?"a peer stopped at OPENING times the open out":
			"queue-only notification times out without resetting the kernel");
		check(!task_join(peer,&code)&&!code,"the IRQ handshake peer finishes");
		if(opens)check(
			qcom_smd_channel_get_state(channel,true)==QCOM_SMD_CHANNEL_OPENED&&
			qcom_smd_channel_get_state(channel,false)==QCOM_SMD_CHANNEL_OPENED,
			"both sides reach OPENED using IRQ notifications");
		else check(qcom_smd_channel_get_state(channel,false)==QCOM_SMD_CHANNEL_CLOSED,
			"an open timeout closes the local channel");
		log_debug("SMD opening control: mode %u result %d",mode,result);
		cancel_work_sync(&edge.work);
		check(!qcom_smd_channel_destroy(channel),"destroy the IRQ handshake channel");
	}
	return 0;
}

static int smd_word_copy_cases(void){
	smd_fixture fixture;
	qcom_smd_channel*channel;
	uint32_t input_storage[4]={0},output_storage[4]={0};
	uint8_t*input=(void*)input_storage,*output=(void*)output_storage;
	void*saved;
	for(size_t index=0;index<13;index++)input[index]=(uint8_t)index;
	channel=fixture_open(&fixture,true);
	if(!check(channel!=NULL,
		"open a word-access FIFO fixture"))return EIO;
	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,TEST_FIFO_SIZE-4U);
	qcom_smd_fifo_write_tx(channel,input+1,8);
	check(!memcmp(fixture.tx+TEST_FIFO_SIZE-4U,input+1,4)&&
		!memcmp(fixture.tx,input+5,4)&&
		qcom_smd_info_get(channel,true,SMD_INFO_HEAD)==4,
		"word FIFO writes wrap with an unaligned CPU source");
	memcpy(fixture.rx+TEST_FIFO_SIZE-4U,input+1,4);
	memcpy(fixture.rx,input+5,4);
	qcom_smd_info_set(channel,false,SMD_INFO_TAIL,TEST_FIFO_SIZE-4U);
	qcom_smd_info_set(channel,false,SMD_INFO_HEAD,4);
	qcom_smd_fifo_peek(channel,output+1,0,8);
	check(!memcmp(output+1,input+1,8)&&qcom_smd_fifo_rx_avail(channel)==8,
		"word FIFO reads wrap into an unaligned CPU destination");
	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,2);
	check(!qcom_smd_fifo_tx_avail(channel),
		"word FIFO rejects an unaligned remote-visible head");
	qcom_smd_info_set(channel,false,SMD_INFO_TAIL,2);
	check(!qcom_smd_fifo_rx_avail(channel),
		"word FIFO rejects an unaligned remote-visible tail");
	saved=channel->info;
	channel->info=(uint8_t*)saved+1;
	check(qcom_smd_info_validate(channel)==EINVAL,"SMD metadata requires aligned word fields");
	channel->info=saved;
	saved=channel->tx_fifo;
	channel->tx_fifo=(uint8_t*)saved+1;
	check(qcom_smd_info_validate(channel)==EINVAL,"word SMD requires an aligned FIFO mapping");
	channel->tx_fifo=saved;
	check(!qcom_smd_channel_destroy(channel),"destroy the word-access FIFO fixture");
	return 0;
}

static int smd_ring_cases(void){
	smd_fixture fixture;
	qcom_smd_channel*channel;
	uint8_t payload[16];
	uint8_t raw[10],header[QCOM_SMD_PACKET_HEADER_LEN];
	uint32_t tail,head;
	size_t packet_size;
	int r;
	for(unsigned i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(0x20+i);

	if(!check((channel=fixture_open(&fixture,true))!=NULL,
		"open a word-aligned SMD channel"))return EIO;
	check(qcom_smd_info_get(channel,true,SMD_INFO_STATE)==QCOM_SMD_CHANNEL_OPENED,
		"word-aligned channel publishes its open state");
	check(qcom_smd_fifo_validate(channel,6,&packet_size)==EINVAL,
		"word-aligned payloads reject a partial word");
	check(!qcom_smd_fifo_validate(channel,8,&packet_size)&&packet_size==28,
		"word-aligned packets include the 20-byte header");
	qcom_smd_channel_close(channel);
	check(qcom_smd_info_get(channel,true,SMD_INFO_STATE)==QCOM_SMD_CHANNEL_CLOSED,
		"closing a word-aligned channel publishes CLOSED to the peer");
	check(!qcom_smd_channel_destroy(channel),"destroy a word-aligned channel");

	if(!check((channel=fixture_open(&fixture,false))!=NULL,
		"open a byte-aligned SMD channel"))return EIO;
	check(!qcom_smd_fifo_validate(channel,TEST_FIFO_SIZE-21,&packet_size)&&
		packet_size==TEST_FIFO_SIZE-1,"the largest packet leaves one ring byte free");
	check(qcom_smd_fifo_validate(channel,TEST_FIFO_SIZE-20,&packet_size)==EINVAL,
		"oversized packets are rejected before any ring access");

	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,TEST_FIFO_SIZE-8);
	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,TEST_FIFO_SIZE-8);
	check(!qcom_smd_channel_send(channel,payload,10,false),
		"send a packet that wraps across the TX ring end");
	head=qcom_smd_info_get(channel,true,SMD_INFO_HEAD);
	check(head==22&&test_read_le32(fixture.tx+TEST_FIFO_SIZE-8)==10&&
		!memcmp(fixture.tx+12,payload,10),
		"wrapped TX header and payload remain contiguous to the remote");
	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,head);

	qcom_smd_info_set(channel,false,SMD_INFO_HEAD,TEST_FIFO_SIZE-4);
	qcom_smd_info_set(channel,false,SMD_INFO_TAIL,TEST_FIFO_SIZE-4);
	check(!rx_packet(channel,payload,8),"queue a packet that wraps in the RX ring");
	check(qcom_smd_channel_rx_avail(channel)==28,
		"a wrapped packet is visible as one complete frame");
	check(!qcom_smd_channel_rx(channel,fixture_callback,&fixture)&&
		fixture.callbacks==1&&fixture.last_length==8&&
		!memcmp(fixture.last_data,payload,8),
		"RX unwraps the packet before invoking the consumer");
	tail=qcom_smd_info_get(channel,false,SMD_INFO_TAIL);
	check(tail==24&&qcom_smd_channel_rx_avail(channel)==0,
		"RX advances only after the wrapped packet was accepted");

	test_write_le32(header,16);
	memcpy(raw,header,10);
	check(!ring_push(channel,true,raw,10),"queue a partial packet header");
	fixture.callbacks=0;
	check(!qcom_smd_channel_rx(channel,fixture_callback,&fixture)&&
		!fixture.callbacks&&qcom_smd_channel_rx_avail(channel)==10,
		"a partial header neither calls the consumer nor moves the tail");
	check(!ring_push(channel,true,header+10,10),"complete the packet header");
	check(!qcom_smd_channel_rx(channel,fixture_callback,&fixture)&&
		!fixture.callbacks&&qcom_smd_channel_rx_avail(channel)==20,
		"a complete header without payload remains unconsumed");
	check(!ring_push(channel,true,payload,2),"queue a partial payload");
	check(!qcom_smd_channel_rx(channel,fixture_callback,&fixture)&&
		!fixture.callbacks&&qcom_smd_channel_rx_avail(channel)==22,
		"a partial payload remains unconsumed");
	check(!ring_push(channel,true,payload+2,14),"complete the packet payload");
	check(qcom_smd_channel_rx(channel,fixture_callback,&fixture)==0&&
		fixture.callbacks==1&&fixture.last_length==16&&
		!memcmp(fixture.last_data,payload,16),
		"RX delivers a packet only after every payload byte arrived");
	check(qcom_smd_channel_rx_avail(channel)==0,
		"accepting the complete packet consumes exactly one frame");

	test_write_le32(header,TEST_FIFO_SIZE-20);
	check(!ring_push(channel,true,header,QCOM_SMD_PACKET_HEADER_LEN),
		"queue a corrupt oversized packet header");
	fixture.callbacks=0;
	r=qcom_smd_channel_rx(channel,fixture_callback,&fixture);
	check(r==EPROTO&&!fixture.callbacks&&qcom_smd_channel_rx_avail(channel)==20,
		"a corrupt packet is rejected without consuming its header");
	test_write_le32(fixture.rx+
		qcom_smd_info_get(channel,false,SMD_INFO_TAIL),4);
	check(!ring_push(channel,true,payload,4),"append a valid payload to the frame");
	check(!qcom_smd_channel_rx(channel,fixture_callback,&fixture)&&
		fixture.callbacks==1&&fixture.last_length==4,
		"a repaired packet can be parsed at the retained frame start");

	fixture.callback_result=-EIO;
	check(!rx_packet(channel,payload,4),"queue a valid packet for a failing consumer");
	r=qcom_smd_channel_rx(channel,fixture_callback,&fixture);
	check(r==-EIO&&fixture.callbacks==2&&qcom_smd_channel_rx_avail(channel)==24,
		"a rejected packet keeps its header and payload for retry");
	fixture.callback_result=0;
	check(!qcom_smd_channel_rx(channel,fixture_callback,&fixture)&&
		fixture.callbacks==3&&qcom_smd_channel_rx_avail(channel)==0,
		"retrying a rejected packet succeeds without duplicating data");
	qcom_smd_channel_close(channel);
	check(qcom_smd_info_get(channel,true,SMD_INFO_STATE)==QCOM_SMD_CHANNEL_CLOSED&&
		!qcom_smd_info_get(channel,true,SMD_INFO_HEAD)&&
		!qcom_smd_info_get(channel,false,SMD_INFO_TAIL),
		"closing a byte-aligned channel publishes CLOSED and resets both owned indices");
	check(!qcom_smd_channel_destroy(channel),"destroy the byte-aligned channel");
	return 0;
}

static int smd_flow_cases(void){
	smd_fixture fixture;
	qcom_smd_channel*channel;
	smd_send_job job={0};
	uint8_t payload[16]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
	uint32_t head,tail;
	task*worker;
	int code,r=0;
	if(!check((channel=fixture_open(&fixture,false))!=NULL,
		"open an SMD channel for flow control"))return EIO;
	check(!qcom_smd_channel_send(channel,payload,4,false),
		"send a packet into an empty TX ring");
	head=qcom_smd_info_get(channel,true,SMD_INFO_HEAD);
	tail=qcom_smd_info_get(channel,true,SMD_INFO_TAIL);
	check(head==24&&tail==0&&qcom_smd_channel_tx_avail(channel)==TEST_FIFO_SIZE-25,
		"the TX head advances by the header and payload");

	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,0);
	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,0);
	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,25);
	check(!qcom_smd_channel_send(channel,payload,4,false),"fill the TX ring exactly");
	check(qcom_smd_channel_tx_avail(channel)==0,
		"a full TX ring reports no room");
	check(qcom_smd_channel_send(channel,payload,4,false)==EAGAIN,
		"a non-blocking send returns EAGAIN under backpressure");
	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,
		qcom_smd_info_get(channel,true,SMD_INFO_HEAD));
	check(!qcom_smd_channel_send(channel,payload,4,false),
		"a send succeeds after the remote advances its tail");

	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,0);
	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,24);
	job=(smd_send_job){
		.channel=channel,.data=payload,.length=4,.result=INT32_MIN,
	};
	worker=start_task("smd-blocked-send",send_wait_worker,&job);
	if(!check(worker!=NULL,"start a blocking SMD sender")){
		r=EIO;
		goto out;
	}
	for(unsigned i=0;i<TEST_TIMEOUT_MS;i++){
		if(qcom_smd_info_get(channel,true,SMD_INFO_FBLOCKREADINTR)==0)break;
		task_msleep(1);
	}
	check(qcom_smd_info_get(channel,true,SMD_INFO_FBLOCKREADINTR)==0,
		"a blocked sender clears its read-interrupt request");
	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,
		qcom_smd_info_get(channel,true,SMD_INFO_HEAD));
	qcom_smd_info_set(channel,true,SMD_INFO_FBLOCKREADINTR,0);
	check(!qcom_smd_channel_rx(channel,NULL,NULL),
		"RX notification wakes blocked senders without a consumer callback");
	check(!task_join(worker,&code)&&!code&&job.result==0,
		"the blocked sender resumes after the remote frees space");
	worker=NULL;

	qcom_smd_info_set(channel,false,SMD_INFO_STATE,QCOM_SMD_CHANNEL_CLOSED);
	check(!qcom_smd_channel_rx(channel,NULL,NULL)&&
		qcom_smd_channel_get_state(channel,true)==QCOM_SMD_CHANNEL_CLOSED&&
		qcom_smd_channel_get_state(channel,false)==QCOM_SMD_CHANNEL_CLOSED,
		"a remote close moves the local channel to CLOSED");
	check(qcom_smd_channel_send(channel,payload,4,false)==EPIPE,
		"send on a remotely closed channel returns EPIPE");
	qcom_smd_info_set(channel,false,SMD_INFO_STATE,QCOM_SMD_CHANNEL_RESET_OPENING);
	check(!qcom_smd_channel_rx(channel,NULL,NULL)&&
		qcom_smd_channel_get_state(channel,false)==QCOM_SMD_CHANNEL_CLOSED,
		"RESET_OPENING on a closed channel remains recoverable");
	qcom_smd_info_set(channel,false,SMD_INFO_STATE,QCOM_SMD_CHANNEL_OPENED);
	check(!qcom_smd_channel_open(channel,TEST_TIMEOUT_MS),
		"a reset channel reopens after the remote returns to OPENED");
	qcom_smd_info_set(channel,false,SMD_INFO_STATE,QCOM_SMD_CHANNEL_RESET_OPENING);
	check(!qcom_smd_channel_rx(channel,NULL,NULL)&&
		qcom_smd_channel_get_state(channel,false)==QCOM_SMD_CHANNEL_OPENING&&
		qcom_smd_info_get(channel,true,SMD_INFO_STATE)==QCOM_SMD_CHANNEL_OPENING,
		"RESET_OPENING from OPENED restarts the opening handshake");
	check(!qcom_smd_channel_destroy(channel),"destroy the flow-control channel");
out:
	if(worker){
		qcom_smd_info_set(channel,true,SMD_INFO_TAIL,
			qcom_smd_info_get(channel,true,SMD_INFO_HEAD));
		qcom_smd_info_set(channel,true,SMD_INFO_FBLOCKREADINTR,0);
		(void)qcom_smd_channel_rx(channel,NULL,NULL);
		(void)task_join(worker,&code);
	}
	return r;
}

static int smd_lifecycle_cases(void){
	smd_fixture fixture;
	smd_race race={0};
	qcom_smd_channel*channel;
	uint8_t payload[4]={7,8,9,10};
	task*rx_worker=NULL,*destroy=NULL;
	int code,r=0,send_result;
	if(!check((channel=fixture_open(&fixture,false))!=NULL,
		"open an SMD channel for removal"))return EIO;
	if(!check(!rx_packet(channel,payload,sizeof(payload)),
		"queue a packet for an active callback"))r=EIO;
	race.channel=channel;
	completion_init(&race.entered,"smd-rx-entered");
	completion_init(&race.release,"smd-rx-release");
	rx_worker=start_task("smd-rx-race",rx_owner_worker,&race);
	if(!check(rx_worker!=NULL,"start an RX owner")){
		qcom_smd_channel_destroy(channel);
		return EIO;
	}
	if(check(wait_for_completion_timeout(&race.entered,TEST_TIMEOUT_MS)==0,
		"the RX owner enters the consumer callback")){
		destroy=start_task("smd-destroy",destroy_worker,&race);
		if(check(destroy!=NULL,"start removal during the callback")){
			for(unsigned i=0;i<TEST_TIMEOUT_MS;i++){
				if(atomic_load_explicit(&race.destroy_started,memory_order_acquire))break;
				task_msleep(1);
			}
			for(unsigned i=0;i<TEST_TIMEOUT_MS;i++){
				send_result=qcom_smd_channel_send(channel,payload,4,false);
				if(send_result==ENODEV)break;
				task_msleep(1);
			}
			check(send_result==ENODEV,
				"removal rejects new channel operations while a callback runs");
			check(!atomic_load_explicit(&race.destroy_done,memory_order_acquire),
				"removal waits for the active callback to return");
		}else r=EIO;
	}else r=EIO;
	complete(&race.release);
	if(destroy&&(!task_join(destroy,&code)&&!code))passed++;
	else if(destroy){
		failed++;
		log_error("FAIL: removal task exits cleanly");
	}
	if(!task_join(rx_worker,&code)&&!code)passed++;
	else{
		failed++;
		log_error("FAIL: RX owner task exits cleanly");
	}
	check(atomic_load_explicit(&race.destroy_done,memory_order_acquire),
		"removal completes after callback draining");
	if(!destroy&&channel)qcom_smd_channel_destroy(channel);
	return r;
}

static int qcom_smd_selftest(void){
	smd_notify_removal_case();
	smd_notify_rollback_case();
	smd_irq_handshake_cases();
	smd_word_copy_cases();
	smd_ring_cases();
	smd_flow_cases();
	smd_lifecycle_cases();
	log_info("Qualcomm SMD self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smd,"qcom-smd",
	"Qualcomm SMD channel protocol and lifetime",
	qcom_smd_selftest,SELFTEST_DEFAULT);
