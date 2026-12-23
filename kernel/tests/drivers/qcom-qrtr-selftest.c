/* SPDX-License-Identifier: GPL-2.0-only */
/* RPMsg IPC router discovery, transactions and transport lifetime. */

#define TAG "qcom-qrtr-test"
#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/soc/qcom/qmi.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

#define TEST_NODE 73U
#define TEST_SERVICE 0x409U
#define TEST_PORT 42U

typedef struct qrtr_rpmsg_peer{
	device parent;
	rpmsg_device rpdev;
	rpmsg_endpoint endpoint;
	mutex receive_lock;
	completion entered,release,unregistering,hello;
	unsigned sends,destroys,quiesces,received;
	unsigned hellos,hello_failures;
	unsigned node_down;
	uint32_t node_down_id;
	uint32_t hello_destination;
	qrtr_address last_source;
	uint8_t last_message[32];
	size_t last_length;
	bool blocked,answer_qmi,enabled,block_receive,unregistered;
}qrtr_rpmsg_peer;

static unsigned passed,failed;

static bool check(bool condition,const char*message){
	if(condition){passed++;return true;}
	failed++;
	log_error("FAIL: %s",message);
	return false;
}

static uint32_t read32(const void*pointer){
	uint32_t word;
	memcpy(&word,pointer,sizeof(word));
	return le32toh(word);
}

static void write32(void*pointer,uint32_t word){
	word=htole32(word);
	memcpy(pointer,&word,sizeof(word));
}

static void write16(void*pointer,uint16_t word){
	word=htole16(word);
	memcpy(pointer,&word,sizeof(word));
}

static int peer_receive(qrtr_rpmsg_peer*peer,const void*packet,size_t length){
	int result;
	(void)mutex_lock_uninterruptible(&peer->receive_lock);
	if(!peer->enabled)result=ENODEV;
	else result=peer->endpoint.callback(&peer->rpdev,packet,length,
		peer->endpoint.private,RPMSG_ADDR_ANY);
	mutex_unlock(&peer->receive_lock);
	return result;
}

static int peer_packet(
	qrtr_rpmsg_peer*peer,bool version3,unsigned type,unsigned source_port,
	unsigned destination_port,const void*payload,size_t length
){
	uint8_t packet[128]={0};
	size_t header=version3?16U:32U;
	if(length>sizeof(packet)-header)return EMSGSIZE;
	if(version3){
		packet[0]=3,packet[1]=type;
		write32(packet+4,length);
		write16(packet+8,TEST_NODE);
		write16(packet+10,source_port==QRTR_PORT_CTRL?0xfffeU:source_port);
		write16(packet+12,QRTR_LOCAL_NODE);
		write16(packet+14,destination_port==QRTR_PORT_CTRL?0xfffeU:destination_port);
	}else{
		uint32_t header_words[]={1,type,TEST_NODE,source_port,0,length,
			QRTR_LOCAL_NODE,destination_port};
		for(unsigned index=0;index<ARRAY_SIZE(header_words);index++)
			write32(packet+index*sizeof(uint32_t),header_words[index]);
	}
	memcpy(packet+header,payload,length);
	return peer_receive(peer,packet,header+round_up(length,4U));
}

static int peer_confirm_data(
	qrtr_rpmsg_peer*peer,unsigned source_port,unsigned destination_port,
	const void*payload,size_t length
){
	uint8_t packet[128]={0};
	if(length>sizeof(packet)-16U)return EMSGSIZE;
	packet[0]=3,packet[1]=QRTR_TYPE_DATA,packet[2]=1;
	write32(packet+4,length);
	write16(packet+8,TEST_NODE);
	write16(packet+10,source_port==QRTR_PORT_CTRL?0xfffeU:source_port);
	write16(packet+12,QRTR_LOCAL_NODE);
	write16(packet+14,destination_port==QRTR_PORT_CTRL?0xfffeU:destination_port);
	memcpy(packet+16,payload,length);
	return peer_receive(peer,packet,16U+round_up(length,4U));
}

static int peer_server(qrtr_rpmsg_peer*peer,bool version3,unsigned command){
	uint32_t control[]={command,TEST_SERVICE,0x101,TEST_NODE,TEST_PORT};
	for(unsigned index=0;index<ARRAY_SIZE(control);index++)
		control[index]=htole32(control[index]);
	return peer_packet(peer,version3,command,QRTR_PORT_CTRL,
		QRTR_PORT_CTRL,control,sizeof(control));
}

static int peer_send(rpmsg_endpoint*endpoint,const void*data,size_t length){
	qrtr_rpmsg_peer*peer=endpoint->rpdev->transport_private;
	const uint8_t*bytes=data;
	peer->sends++;
	if(peer->blocked)return EAGAIN;
	if(length<32||read32(bytes)!=1)return EINVAL;
	if(read32(bytes+4)==QRTR_TYPE_HELLO){
		peer->hellos++;
		peer->hello_destination=read32(bytes+24);
		if(peer->hello_failures){peer->hello_failures--;return EAGAIN;}
		complete(&peer->hello);
	}
	if(read32(bytes+4)==QRTR_TYPE_DATA&&peer->answer_qmi&&length>=40){
		const uint8_t*request=bytes+32;
		uint8_t response[14]={QMI_RESPONSE};
		memcpy(response+1,request+1,4);
		response[5]=7,response[7]=2,response[8]=4;
		return peer_packet(peer,false,QRTR_TYPE_DATA,TEST_PORT,
			read32(bytes+12),response,sizeof(response));
	}
	return 0;
}

static void peer_quiesce(rpmsg_endpoint*endpoint){
	qrtr_rpmsg_peer*peer=endpoint->rpdev->transport_private;
	(void)mutex_lock_uninterruptible(&peer->receive_lock);
	peer->enabled=false,peer->quiesces++;
	mutex_unlock(&peer->receive_lock);
}

static void peer_destroy(rpmsg_endpoint*endpoint){
	qrtr_rpmsg_peer*peer=endpoint->rpdev->transport_private;
	peer->destroys++,peer->enabled=false;
	endpoint->callback=NULL;
}

static const rpmsg_endpoint_ops peer_endpoint_ops={
	.quiesce=peer_quiesce,.destroy_ept=peer_destroy,
	.send=peer_send,.trysend=peer_send,
};

static rpmsg_endpoint*peer_create(
	rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,
	const rpmsg_channel_info*channel
){
	qrtr_rpmsg_peer*peer=rpdev->transport_private;
	(void)channel;
	peer->endpoint=(rpmsg_endpoint){
		.rpdev=rpdev,.callback=callback,.private=private,
		.address=RPMSG_ADDR_ANY,.ops=&peer_endpoint_ops,
	};
	peer->enabled=true;
	return &peer->endpoint;
}

static const rpmsg_device_ops peer_device_ops={.create_ept=peer_create};

static int peer_init(qrtr_rpmsg_peer*peer){
	memzero(peer,sizeof(*peer));
	strlcpy(peer->parent.id,"qrtr-rpmsg-test",sizeof(peer->parent.id));
	mutex_init(&peer->receive_lock,"qrtr-rpmsg-rx");
	completion_init(&peer->entered,"qrtr-consumer-entered");
	completion_init(&peer->release,"qrtr-consumer-release");
	completion_init(&peer->unregistering,"qrtr-unregistering");
	completion_init(&peer->hello,"qrtr-hello");
	peer->hello_failures=1;
	peer->rpdev=(rpmsg_device){
		.parent=&peer->parent,.src=RPMSG_ADDR_ANY,.dst=RPMSG_ADDR_ANY,
		.ops=&peer_device_ops,.transport_private=peer,
	};
	strlcpy(peer->rpdev.id.name,"IPCRTR",sizeof(peer->rpdev.id.name));
	return rpmsg_device_register(&peer->rpdev);
}

static void client_receive(
	void*context,const qrtr_address*source,const void*data,size_t length
){
	qrtr_rpmsg_peer*peer=context;
	peer->received++,peer->last_source=*source,peer->last_length=length;
	if(length<=sizeof(peer->last_message))memcpy(peer->last_message,data,length);
	if(peer->block_receive){
		complete(&peer->entered);
		(void)wait_for_completion_uninterruptible(&peer->release);
	}
}

static void client_node_down(void*context,uint32_t node){
	qrtr_rpmsg_peer*peer=context;
	peer->node_down++,peer->node_down_id=node;
}

static const qmi_elem_info response_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},
	{.data_type=QMI_EOTI},
};

static void qmi_cases(qrtr_rpmsg_peer*peer){
	qmi_handle*qmi=NULL;
	qmi_txn transaction={0};
	qmi_response_type_v01 response={1,1};
	unsigned sends=peer->sends;
	if(!check(!qmi_handle_init(&qmi,128,NULL,NULL),"create a QMI client over RPMsg QRTR"))
		return;
	if(!check(!qmi_connect_service(qmi,TEST_SERVICE,1,1,TEST_NODE),
		"discover the announced QMI service"))goto out;
	peer->answer_qmi=true;
	if(check(!qmi_txn_init(qmi,&transaction,response_ei,&response),
		"allocate a QMI transaction on the RPMsg service")){
		check(!qmi_send_request(qmi,&transaction,0x21,0,NULL,NULL,1000)&&
			!qmi_handle_poll(qmi,timer_read_milliseconds())&&
			!qmi_txn_result(&transaction)&&!response.result&&!response.error,
			"QMI request and response complete through the RPMsg bridge");
	}
	peer->blocked=true;
	if(check(!qmi_txn_init(qmi,&transaction,response_ei,&response),
		"allocate a backpressured QMI transaction")){
		check(!qmi_send_request(qmi,&transaction,0x21,0,NULL,NULL,1000)&&
			!transaction.sent&&qmi_txn_result(&transaction)==EAGAIN,
			"RPMsg EAGAIN keeps the QMI request pending");
		peer->blocked=false;
		check(!qmi_handle_poll(qmi,timer_read_milliseconds())&&
			!qmi_handle_poll(qmi,timer_read_milliseconds())&&
			!qmi_txn_result(&transaction),
			"QMI retries the RPMsg request after backpressure clears");
	}
	check(peer->sends>=sends+3,"QRTR emits the initial and retried requests");
out:
	peer->blocked=false,peer->answer_qmi=false;
	qmi_handle_release(qmi);
}

static int incoming_worker(void*argument){
	qrtr_rpmsg_peer*peer=argument;
	static const uint32_t payload=0x12345678U;
	return peer_packet(peer,false,QRTR_TYPE_DATA,TEST_PORT,
		peer->last_source.port,&payload,sizeof(payload));
}

static int remove_worker(void*argument){
	qrtr_rpmsg_peer*peer=argument;
	int result;
	complete(&peer->unregistering);
	result=rpmsg_device_unregister(&peer->rpdev);
	__atomic_store_n(&peer->unregistered,true,__ATOMIC_RELEASE);
	return result;
}

static void remove_case(qrtr_rpmsg_peer*peer,qrtr_client*client){
	task*incoming=NULL,*remove=NULL;
	int code=-1,result;
	peer->block_receive=true;
	peer->last_source=qrtr_client_address(client);
	incoming=task_create_kernel_ex("qrtr-rx-race",incoming_worker,peer,
		TASK_PRIORITY_DEFAULT,false);
	result=incoming?task_start(incoming):ENOMEM;
	if(!check(!result,"start an incoming QRTR packet")){
		if(incoming)task_free(incoming);
		return;
	}
	if(check(!wait_for_completion_timeout(&peer->entered,1000),
		"the QRTR client holds an incoming callback")){
		remove=task_create_kernel_ex("qrtr-remove-race",remove_worker,peer,
			TASK_PRIORITY_DEFAULT,false);
		result=remove?task_start(remove):ENOMEM;
		if(check(!result,"remove the RPMsg bridge during the QRTR callback")){
			check(!wait_for_completion_timeout(&peer->unregistering,1000),
				"the bridge removal worker starts");
			task_msleep(10);
			check(!__atomic_load_n(&peer->unregistered,__ATOMIC_ACQUIRE)&&
				peer->rpdev.driver_private,
				"bridge removal retains its context until the callback returns");
		}else{
			if(remove)task_free(remove);
			remove=NULL;
		}
	}
	complete(&peer->release);
	check(!task_join(incoming,&code)&&!code,"the incoming QRTR packet completes");
	if(remove){
		check(!task_join(remove,&code)&&!code,"bridge removal drains the QRTR callback");
		check(!peer->rpdev.driver_private&&peer->destroys==1&&peer->quiesces==1,
			"bridge teardown clears consumer state and destroys the endpoint once");
	}
	peer->block_receive=false;
}

static int qcom_qrtr_selftest(void){
	qrtr_rpmsg_peer*peer=zalloc(sizeof(*peer));
	qrtr_client*client=NULL;
	qrtr_service service;
	size_t count=1;
	static const uint8_t payload[7]={1,2,3,4,5,6,7};
	uint8_t invalid[32]={0};
	qrtr_address destination={TEST_NODE,TEST_PORT};
	if(!check(peer!=NULL,"allocate the RPMsg QRTR peer"))return ENOMEM;
	if(!check(!peer_init(peer),"register the IPCRTR RPMsg channel"))goto out;
	if(!check(peer->rpdev.driver_private&&peer->rpdev.endpoint,
		"the IPCRTR consumer binds the channel"))goto out;
	check(peer->rpdev.transport_private==peer&&peer->endpoint.private==&peer->rpdev,
		"QRTR preserves the transport and callback private conventions");
	check(!wait_for_completion_timeout(&peer->hello,1000)&&peer->hellos==2&&
		peer->hello_destination==QRTR_NODE_BCAST,
		"the bridge initiates HELLO and retries initial transport backpressure");
	check(!peer_server(peer,false,QRTR_TYPE_NEW_SERVER),
		"a v1 control packet announces the QMI service");
	check(!qrtr_lookup(TEST_SERVICE,1,1,&service,&count)&&count==1&&
		service.address.node==TEST_NODE&&service.address.port==TEST_PORT,
		"the RPMsg service is visible through QRTR lookup");
	qmi_cases(peer);
	if(check(!qrtr_client_open(&client,client_receive,peer),"open a direct QRTR client")){
		qrtr_address address=qrtr_client_address(client);
		check(!qrtr_client_set_node_down(client,client_node_down,peer),
			"register a remote-node offline callback");
		check(!peer_packet(peer,true,QRTR_TYPE_DATA,TEST_PORT,address.port,
			payload,sizeof(payload))&&peer->received==1&&
			peer->last_length==sizeof(payload)&&
			!memcmp(peer->last_message,payload,sizeof(payload)),
			"a v3 packet reaches the QRTR client through RPMsg");
		unsigned received=peer->received;
		peer->blocked=true;
		check(!peer_confirm_data(peer,TEST_PORT,address.port,payload,sizeof(payload))&&
			peer->received==received+1,
			"a failed RESUME_TX acknowledgement does not redeliver consumed DATA");
		peer->blocked=false;
		check(!peer_receive(peer,invalid,sizeof(invalid)),
			"malformed packets are consumed without breaking the RPMsg channel");
		check(!peer_receive(peer,invalid,QRTR_MAX_PAYLOAD+33U),
			"oversized RPMsg ingress is bounded and consumed");
		peer->blocked=true;
		check(qrtr_send(client,&destination,payload,sizeof(payload))==EAGAIN,
			"direct QRTR sends propagate RPMsg backpressure");
		peer->blocked=false;
		check(!qrtr_send(client,&destination,payload,sizeof(payload)),
			"direct QRTR sends recover after backpressure");
		{
			uint32_t bye=htole32(QRTR_TYPE_BYE);
			unsigned before=peer->node_down;
			check(!peer_packet(peer,false,QRTR_TYPE_BYE,QRTR_PORT_CTRL,
				QRTR_PORT_CTRL,&bye,sizeof(bye))&&peer->node_down==before+1U&&
				peer->node_down_id==TEST_NODE,
				"a remote BYE notifies clients that the modem went offline");
		}
		remove_case(peer,client);
		check(qrtr_send(client,&destination,payload,sizeof(payload))==ENODEV,
			"a disconnected RPMsg service is no longer routable");
	}
	if(peer->rpdev.registered)(void)rpmsg_device_unregister(&peer->rpdev);
	count=1;
	check(!qrtr_lookup(TEST_SERVICE,1,1,&service,&count)&&!count,
		"disconnect removes the remote service");
	if(check(!rpmsg_device_register(&peer->rpdev)&&peer->rpdev.driver_private,
		"the IPCRTR channel reconnects with fresh consumer context")){
		check(!wait_for_completion_timeout(&peer->hello,1000),
			"reconnecting the IPCRTR channel restarts the HELLO handshake");
		check(!peer_server(peer,true,QRTR_TYPE_NEW_SERVER),
			"a v3 control packet republishes the service after reconnect");
		count=1;
		check(!qrtr_lookup(TEST_SERVICE,1,1,&service,&count)&&count==1,
			"lookup finds the reconnected service");
		check(!peer_server(peer,false,QRTR_TYPE_DEL_SERVER),
			"the remote peer can delete its service");
	}
	if(peer->rpdev.registered)(void)rpmsg_device_unregister(&peer->rpdev);
	peer->hello_failures=UINT_MAX;
	peer->hellos=0;
	completion_init(&peer->hello,"qrtr-hello-bounded-retry");
	if(check(!rpmsg_device_register(&peer->rpdev)&&peer->rpdev.driver_private,
		"the IPCRTR channel starts another HELLO attempt")){
		task_msleep(400);
		unsigned attempts=peer->hellos;
		task_msleep(200);
		check(attempts==3U&&peer->hellos==attempts,
			"persistent HELLO errors stop after bounded retries without periodic wakeups");
		peer->hello_failures=0;
		check(!peer_server(peer,false,QRTR_TYPE_NEW_SERVER)&&
			!wait_for_completion_timeout(&peer->hello,1000)&&peer->hellos==attempts+1U,
			"a packet from the peer rearms a HELLO that had given up");
	}
out:
	if(peer->rpdev.registered)(void)rpmsg_device_unregister(&peer->rpdev);
	if(client)qrtr_client_close(client);
	free(peer);
	log_info("Qualcomm RPMsg QRTR self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qrtr,"qcom-qrtr",
	"Qualcomm RPMsg QRTR discovery, transactions and lifetime",
	qcom_qrtr_selftest,SELFTEST_DEFAULT);
