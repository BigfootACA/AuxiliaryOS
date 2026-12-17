/* SPDX-License-Identifier: GPL-2.0-only */

#include<errno.h>
#include<endian.h>
#include<kernel/net/qrtr.h>
#include<kernel/tests/selftest.h>

typedef struct qrtr_test{
	qrtr_endpoint ep;
	struct sk_buff*sent;
	qrtr_client*client;
	unsigned received,hello,resume;
	bool bad,fail_confirm;
}qrtr_test;

static uint32_t qrtr_test_word(const void*ptr){
	uint32_t word;
	memcpy(&word,ptr,sizeof(word));
	return le32toh(word);
}

static int qrtr_test_xmit(qrtr_endpoint*ep,struct sk_buff*skb){
	qrtr_test*t=ep->priv;
	if(skb->len<32||qrtr_test_word(skb->data)!=1)t->bad=true;
	else{
		unsigned type=qrtr_test_word(skb->data+4);
		if(type==QRTR_TYPE_HELLO)t->hello++;
		if(type==QRTR_TYPE_RESUME_TX)t->resume++;
	}
	kfree_skb(t->sent);
	t->sent=skb;
	if(t->fail_confirm&&qrtr_test_word(skb->data+4)==QRTR_TYPE_DATA&&qrtr_test_word(skb->data+16)){
		qrtr_address dest={7,42};
		t->fail_confirm=false;
		int r=qrtr_send(t->client,&dest,"abc",3);
		return r?r:EIO;
	}
	return 0;
}

static void qrtr_test_receive(void*priv,const qrtr_address*source,const void*data,size_t len){
	qrtr_test*t=priv;
	if(source->node!=7||source->port!=42||len!=3||memcmp(data,"qmi",3))t->bad=true;
	t->received++;
}

static int qrtr_test_control(qrtr_test*t,unsigned type,uint32_t service,uint32_t instance,uint32_t node,uint32_t port){
	uint32_t packet[]={
		htole32(1),htole32(type),htole32(7),htole32(QRTR_PORT_CTRL),0,
		htole32(20),htole32(QRTR_LOCAL_NODE),htole32(QRTR_PORT_CTRL),
		htole32(type),htole32(service),htole32(instance),htole32(node),htole32(port),
	};
	return qrtr_endpoint_post(&t->ep,packet,sizeof(packet));
}

static int qrtr_selftest(void){
	qrtr_test t={0};
	qrtr_client*client=NULL;
	qrtr_service service;
	qrtr_address local,dest={7,42};
	uint8_t packet[36]={0};
	uint32_t header[]={1,1,7,42,1,3,QRTR_LOCAL_NODE,0};
	size_t count;
	int r;
	t.ep=(qrtr_endpoint){.xmit=qrtr_test_xmit,.priv=&t};
	if((r=qrtr_endpoint_register(&t.ep,QRTR_EP_NID_AUTO)))return r;
	if((r=qrtr_client_open(&client,qrtr_test_receive,&t)))goto out;
	t.client=client;
	local=qrtr_client_address(client);
	if((r=qrtr_test_control(&t,QRTR_TYPE_HELLO,0,0,0,0)))goto out;
	if(t.hello!=1){r=EIO;goto out;}
	if((r=qrtr_test_control(&t,QRTR_TYPE_HELLO,0,0,0,0)))goto out;
	if(t.hello!=1){r=EIO;goto out;}
	if((r=qrtr_test_control(&t,QRTR_TYPE_NEW_SERVER,0x45,0x102,7,42)))goto out;
	count=1;
	if((r=qrtr_lookup(0x45,2,1,&service,&count)))goto out;
	if(count!=1||service.address.node!=7||service.address.port!=42){r=EIO;goto out;}
	count=0;
	if(qrtr_lookup(0x45,2,1,NULL,&count)!=ENOSPC||count!=1){r=EIO;goto out;}
	for(unsigned i=0;i<10;i++){
		if((r=qrtr_send(client,&dest,"abc",3)))goto out;
		if(t.sent->len!=36||memcmp(t.sent->data+32,"abc\0",4)||
			qrtr_test_word(t.sent->data+16)!=(i==4)){r=EIO;goto out;}
	}
	if(qrtr_send(client,&dest,"abc",3)!=EAGAIN){r=EIO;goto out;}
	if((r=qrtr_test_control(&t,QRTR_TYPE_RESUME_TX,7,42,0,0)))goto out;
	if((r=qrtr_send(client,&dest,"abc",3)))goto out;
	if((r=qrtr_test_control(&t,QRTR_TYPE_RESUME_TX,7,42,0,0)))goto out;
	for(unsigned i=0;i<4;i++)if((r=qrtr_send(client,&dest,"abc",3)))goto out;
	t.fail_confirm=true;
	if(qrtr_send(client,&dest,"abc",3)!=EIO){r=EIO;goto out;}
	if((r=qrtr_send(client,&dest,"abc",3)))goto out;
	if(qrtr_test_word(t.sent->data+16)!=1){r=EIO;goto out;}
	header[7]=local.port;
	for(unsigned i=0;i<8;i++)header[i]=htole32(header[i]);
	memcpy(packet,header,sizeof(header));
	memcpy(packet+32,"qmi",3);
	if((r=qrtr_endpoint_post(&t.ep,packet,sizeof(packet))))goto out;
	if(t.received!=1||t.resume!=1){r=EIO;goto out;}
	for(unsigned i=0;i<sizeof(packet);i++)
		if(!qrtr_endpoint_post(&t.ep,packet,i)){r=EIO;goto out;}
	packet[20]=9;
	if(!qrtr_endpoint_post(&t.ep,packet,sizeof(packet))){r=EIO;goto out;}
	memset(packet,0,sizeof(packet));
	packet[0]=3,packet[1]=1,packet[4]=3;
	packet[8]=7,packet[10]=42,packet[12]=QRTR_LOCAL_NODE;
	packet[14]=local.port,packet[15]=local.port>>8;
	memcpy(packet+16,"qmi",3);
	if((r=qrtr_endpoint_post(&t.ep,packet,20)))goto out;
	if(t.received!=2||t.bad){r=EIO;goto out;}
	packet[3]=255;
	if(!qrtr_endpoint_post(&t.ep,packet,20)){r=EIO;goto out;}
	if((r=qrtr_test_control(&t,QRTR_TYPE_BYE,0,0,0,0)))goto out;
	count=1;
	if(qrtr_lookup(0x45,0,0,&service,&count)||count){r=EIO;goto out;}
	memset(packet,0,sizeof(packet));
	packet[0]=3,packet[1]=QRTR_TYPE_HELLO,packet[4]=4;
	packet[8]=7,packet[10]=0xfe,packet[11]=0xff;
	packet[12]=0xff,packet[13]=0xff,packet[14]=0xfe,packet[15]=0xff;
	packet[16]=QRTR_TYPE_HELLO;
	if((r=qrtr_endpoint_post(&t.ep,packet,20)))goto out;
	if(t.hello!=2){r=EIO;goto out;}
	{
		uint32_t body[]={
			htole32(QRTR_TYPE_NEW_SERVER),htole32(0x46),
			htole32(0x201),htole32(7),htole32(43),
		};
		memset(packet,0,sizeof(packet));
		packet[0]=3,packet[1]=QRTR_TYPE_NEW_SERVER,packet[4]=sizeof(body);
		packet[8]=7,packet[10]=0xfe,packet[11]=0xff;
		packet[12]=0xff,packet[13]=0xff,packet[14]=0xfe,packet[15]=0xff;
		memcpy(packet+16,body,sizeof(body));
		if((r=qrtr_endpoint_post(&t.ep,packet,16+sizeof(body))))goto out;
		count=1;
		if((r=qrtr_lookup(0x46,1,2,&service,&count)))goto out;
		if(count!=1||service.address.node!=7||service.address.port!=43){r=EIO;goto out;}
	}
	/* Local server publication, lookup, and loopback delivery. */
	if((r=qrtr_server_publish(client,0x777,1,3)))goto out;
	if(qrtr_server_publish(client,0x777,1,3)!=EEXIST){r=EIO;goto out;}
	count=1;
	if((r=qrtr_lookup(0x777,1,3,&service,&count)))goto out;
	if(count!=1||service.address.node!=QRTR_LOCAL_NODE||service.address.port!=local.port){r=EIO;goto out;}
	if((r=qrtr_server_unpublish(client,0x777,1,3)))goto out;
	count=1;
	if(qrtr_lookup(0x777,1,3,&service,&count)||count){r=EIO;goto out;}
	r=0;
out:
	qrtr_client_close(client);
	qrtr_endpoint_unregister(&t.ep);
	kfree_skb(t.sent);
	return r;
}

REGISTER_DRIVER_SELFTEST(qrtr,"qrtr","QRTR router and name service self test",qrtr_selftest,SELFTEST_DEFAULT);
