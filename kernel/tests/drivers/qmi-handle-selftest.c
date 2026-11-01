/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qmi-handle-test"
#include<errno.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/soc/qcom/qmi.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../drivers/net/wireless/ath/common/wlfw.h"

typedef struct qmi_peer{
	qrtr_endpoint ep;
	uint32_t port;
	unsigned indications;
	unsigned datas;
	const void*indication_data;
	bool blocked;
}qmi_peer;

static const qmi_elem_info response_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},
	{.data_type=QMI_EOTI},
};

static int qmi_peer_service(qmi_peer*p,unsigned type,unsigned version,unsigned instance,unsigned port){
	uint32_t packet[]={1,type,17,QRTR_PORT_CTRL,0,20,QRTR_LOCAL_NODE,QRTR_PORT_CTRL,
		type,0x45,version|(instance<<8),17,port};
	for(unsigned i=0;i<ARRAY_SIZE(packet);i++)packet[i]=htole32(packet[i]);
	return qrtr_endpoint_post(&p->ep,packet,sizeof(packet));
}

static int qmi_peer_control(qmi_peer*p,unsigned type){
	return qmi_peer_service(p,type,1,1,42);
}

static int qmi_peer_xmit(qrtr_endpoint*ep,struct sk_buff*skb){
	qmi_peer*p=ep->priv;
	uint32_t header[8];
	memcpy(header,skb->data,sizeof(header));
	bool data=le32toh(header[1])==QRTR_TYPE_DATA,ack=data&&le32toh(header[4]);
	if(data){p->port=le32toh(header[3]);p->datas++;}
	kfree_skb(skb);
	if(data&&p->blocked)return EAGAIN;
	if(ack){
		uint32_t resume[]={1,QRTR_TYPE_RESUME_TX,17,QRTR_PORT_CTRL,0,20,
			QRTR_LOCAL_NODE,QRTR_PORT_CTRL,QRTR_TYPE_RESUME_TX,17,42,0,0};
		for(unsigned i=0;i<ARRAY_SIZE(resume);i++)resume[i]=htole32(resume[i]);
		return qrtr_endpoint_post(ep,resume,sizeof(resume));
	}
	return 0;
}

static int qmi_peer_reply(qmi_peer*p,unsigned port,unsigned type,unsigned txn,unsigned id,bool result){
	uint8_t packet[48]={0};
	uint32_t header[]={1,1,17,port,0,result?14:7,QRTR_LOCAL_NODE,p->port};
	for(unsigned i=0;i<ARRAY_SIZE(header);i++)header[i]=htole32(header[i]);
	memcpy(packet,header,sizeof(header));
	uint8_t*msg=packet+32;
	msg[0]=type;
	msg[1]=txn;
	msg[2]=txn>>8;
	msg[3]=id;
	msg[4]=id>>8;
	msg[5]=result?7:0;
	msg[7]=2;
	msg[8]=4;
	return qrtr_endpoint_post(&p->ep,packet,result?48:40);
}

static void qmi_peer_indication(void*priv,unsigned id,const void*data,size_t len){
	qmi_peer*p=priv;
	p->indication_data=data;
	if(id==0x38&&len==7&&data&&((const uint8_t*)data)[6]==0)
		p->indications++;
}

#define CHECK(_expr) do{if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)

static int qmi_handle_selftest(void){
	qmi_peer p={0};
	qmi_handle*qmi=NULL;
	qmi_txn first={0},second={0};
	qmi_response_type_v01 a={1,1},b={1,1};
	qrtr_service selected;
	int r;
	p.ep=(qrtr_endpoint){.xmit=qmi_peer_xmit,.priv=&p};
	if((r=qrtr_endpoint_register(&p.ep,17)))return r;
	if((r=qmi_handle_init(&qmi,7000,qmi_peer_indication,&p)))goto out;
	CHECK(qmi_connect_service(qmi,0x45,1,1,17)==ENOENT);
	CHECK(!qmi_peer_control(&p,QRTR_TYPE_NEW_SERVER));
	CHECK(qmi_connect_service(qmi,0x45,1,1,18)==ENOENT);
	CHECK(!qmi_connect_service(qmi,0x45,1,1,17));
	p.blocked=true;
	{
		qmi_txn download={0};
		qmi_response_type_v01 download_resp={1,1};
		uint8_t data[10]={1,2,3,4,5,6,7,8,9,10};
		uint8_t original[10];
		size_t sent=0;
		unsigned datas=p.datas;
		memcpy(original,data,sizeof(data));
		CHECK(!ath_wlfw_download(qmi,&download,&download_resp,data,
					sizeof(data),0,1,2,3,false,&sent)&&
		      sent==sizeof(data));
		CHECK(download.request&&download.request_len&&!download.sent);
		CHECK(p.datas==datas+1);
		qmi_txn_cancel(&download);
		CHECK(qmi_txn_result(&download)==ECANCELED);
		CHECK(!download.request&&!download.request_len&&!download.sent);
		CHECK(!memcmp(data,original,sizeof(data)));
		memset(data,0xff,sizeof(data));
		p.blocked=false;
		CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
		CHECK(p.datas==datas+1);
		CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,download.id,0x25,true));
		CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
		CHECK(download_resp.result==1&&download_resp.error==1);
		p.blocked=true;
	}
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	CHECK(!first.sent&&first.request&&qmi_txn_result(&first)==EAGAIN);
	CHECK(qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000)==EINVAL);
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds())&&!first.sent);
	p.blocked=false;
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds())&&first.sent&&!first.request);
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x24,true));
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds())&&!qmi_txn_result(&first));
	p.blocked=true;
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	CHECK(!qmi_handle_poll(qmi,first.deadline)&&qmi_txn_result(&first)==ETIMEDOUT&&!first.request);
	p.blocked=false;
	a=b=(qmi_response_type_v01){1,1};
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(qmi_txn_init(qmi,&first,response_ei,&a)==EBUSY);
	CHECK(!qmi_txn_init(qmi,&second,response_ei,&b));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	CHECK(!qmi_send_request(qmi,&second,0x34,0,NULL,NULL,1000));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,second.id,0x34,true));
	CHECK(!qmi_peer_reply(&p,43,QMI_RESPONSE,first.id,0x24,true));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x25,true));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id+10,0x24,true));
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
	CHECK(!qmi_txn_result(&second)&&!b.result&&!b.error);
	CHECK(qmi_txn_result(&first)==EAGAIN&&a.result==1);
	CHECK(!qmi_peer_reply(&p,42,QMI_INDICATION,0,0x38,false));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x24,true));
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
	CHECK(p.indication_data);
	CHECK(!qmi_txn_result(&first)&&!a.result&&p.indications==1);
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x24,false));
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
	CHECK(qmi_txn_result(&first)==EBADMSG);
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x24,true));
	CHECK(!qmi_handle_poll(qmi,first.deadline));
	CHECK(qmi_txn_result(&first)==ETIMEDOUT);
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	qmi_txn_cancel(&first);
	CHECK(qmi_txn_result(&first)==ECANCELED);
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x24,true));
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
	CHECK(qmi_txn_result(&first)==ECANCELED);
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	CHECK(!qmi_peer_control(&p,QRTR_TYPE_DEL_SERVER));
	CHECK(qmi_handle_poll(qmi,timer_read_milliseconds())==ENETRESET);
	CHECK(qmi_txn_result(&first)==ENETRESET);
	CHECK(!qmi_peer_control(&p,QRTR_TYPE_NEW_SERVER));
	CHECK(!qmi_connect_service(qmi,0x45,1,1,17));
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	for(unsigned i=0;i<65;i++)CHECK(!qmi_peer_reply(&p,42,QMI_INDICATION,0,0x38,false));
	CHECK(qmi_handle_poll(qmi,timer_read_milliseconds())==ENOBUFS);
	CHECK(qmi_txn_result(&first)==ENOBUFS);
	CHECK(!qmi_connect_service(qmi,0x45,1,1,17));
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	qmi_handle_release(qmi);
	qmi=NULL;
	CHECK(qmi_txn_result(&first)==ENOTCONN);
	CHECK(!qmi_peer_control(&p,QRTR_TYPE_DEL_SERVER));
	CHECK(!qmi_handle_init(&qmi,7000,qmi_peer_indication,&p));
	CHECK(!qmi_add_lookup(qmi,0x45,0,0,QRTR_NODE_BCAST));
	CHECK(qmi_handle_poll(qmi,0)==ENOENT);
	CHECK(qmi_get_service(qmi,&selected)==ENOTCONN);
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_NEW_SERVER,2,7,42));
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_NEW_SERVER,3,8,43));
	CHECK(qmi_handle_poll(qmi,0)==EADDRINUSE);
	CHECK(!qmi_add_lookup(qmi,0x45,0,7,17));
	CHECK(!qmi_handle_poll(qmi,0));
	CHECK(!qmi_get_service(qmi,&selected)&&selected.version==2&&selected.instance==7);
	CHECK(qmi_add_lookup(qmi,0x45,0,0,17)==EBUSY);
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_send_request(qmi,&first,0x24,0,NULL,NULL,1000));
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_NEW_SERVER,2,7,42));
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
	CHECK(qmi_txn_result(&first)==EAGAIN);
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_DEL_SERVER,2,7,42));
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_NEW_SERVER,2,7,42));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x24,true));
	CHECK(qmi_handle_poll(qmi,timer_read_milliseconds())==ENETRESET);
	CHECK(qmi_txn_result(&first)==ENETRESET);
	CHECK(!qmi_handle_poll(qmi,0));
	CHECK(!qmi_txn_init(qmi,&second,response_ei,&b));
	CHECK(second.id>first.id);
	CHECK(!qmi_send_request(qmi,&second,0x24,0,NULL,NULL,1000));
	CHECK(!qmi_peer_reply(&p,42,QMI_RESPONSE,first.id,0x24,true));
	CHECK(!qmi_handle_poll(qmi,timer_read_milliseconds()));
	CHECK(qmi_txn_result(&second)==EAGAIN);
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_DEL_SERVER,2,7,42));
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_NEW_SERVER,4,7,44));
	CHECK(qmi_handle_poll(qmi,0)==ENETRESET);
	CHECK(qmi_txn_result(&second)==ENETRESET);
	CHECK(!qmi_handle_poll(qmi,0));
	CHECK(!qmi_get_service(qmi,&selected)&&selected.version==4&&selected.address.port==44);
	CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
	CHECK(!qmi_peer_control(&p,QRTR_TYPE_BYE));
	CHECK(qmi_handle_poll(qmi,0)==ENETRESET&&qmi_txn_result(&first)==ENETRESET);
	CHECK(qmi_handle_poll(qmi,0)==ENOENT);
	CHECK(!qmi_peer_service(&p,QRTR_TYPE_NEW_SERVER,4,7,44));
	CHECK(!qmi_handle_poll(qmi,0));
	for(unsigned index=first.id;index<UINT16_MAX;index++){
		CHECK(!qmi_txn_init(qmi,&first,response_ei,&a));
		qmi_txn_cancel(&first);
	}
	CHECK(first.id==UINT16_MAX);
	CHECK(qmi_txn_init(qmi,&first,response_ei,&a)==ENOSPC);
	qmi_handle_release(qmi);
	qmi=NULL;
	CHECK(!qmi_handle_init(&qmi,7000,NULL,NULL));
	CHECK(!qmi_connect_service(qmi,0x45,0,7,17));
	CHECK(!qmi_get_service(qmi,&selected)&&selected.version==4);
	r=0;
out:
	qmi_handle_release(qmi);
	qrtr_endpoint_unregister(&p.ep);
	return r;
}

REGISTER_DRIVER_SELFTEST(qmi_handle,"qmi-handle","QMI transactions self test",qmi_handle_selftest,SELFTEST_DEFAULT);
