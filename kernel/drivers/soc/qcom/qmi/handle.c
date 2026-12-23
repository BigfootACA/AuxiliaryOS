/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/soc/qcom/qmi.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>

#define QMI_MAX_PENDING 32U
#define QMI_MAX_RX 64U

struct qmi_handle{
	qrtr_client*client;
	qrtr_service service;
	uint32_t lookup_id,lookup_version,lookup_instance,lookup_node;
	struct sk_buff_head rx;
	qmi_txn*pending;
	qmi_indication_fn indication;
	qmi_request_fn request_handler;
	void*priv;
	void*request_priv;
	workqueue*server_wq;
	work_struct server_work;
	size_t max_msg_len;
	unsigned next_id,count;
	int rx_error;
	bool connected;
	bool server_mode;
};

static void qmi_server_dispatch(work_struct*work){
	qmi_handle*qmi=container_of(work,qmi_handle,server_work);
	struct sk_buff*skb;
	while((skb=skb_dequeue(&qmi->rx))){
		qmi_header hdr;
		qrtr_address source;
		memcpy(&hdr,skb->data,sizeof(hdr));
		memcpy(&source,skb->cb,sizeof(source));
		if(hdr.type==QMI_REQUEST&&
			le16toh(hdr.msg_len)==skb->len-sizeof(hdr)&&
			qmi->request_handler){
			qmi->request_handler(
				qmi,&source,le16toh(hdr.txn_id),
				le16toh(hdr.msg_id),skb->data,skb->len,
				qmi->request_priv
			);
		}
		kfree_skb(skb);
	}
}

static void qmi_receive(void*priv,const qrtr_address*source,const void*data,size_t len){
	qmi_handle*qmi=priv;
	struct sk_buff*skb=NULL;
	if(len>=sizeof(qmi_header)&&len<=qmi->max_msg_len){
		skb=alloc_skb(len,GFP_KERNEL);
		if(skb){
			memcpy(skb_put(skb,len),data,len);
			memcpy(skb->cb,source,sizeof(*source));
		}
	}
	bool schedule_server=false;
	uintn_t flags=spinlock_lock_irqsave(&qmi->rx.lock);
	if(qmi->connected&&source->node==qmi->service.address.node&&source->port==qmi->service.address.port){
		if(!skb)qmi->rx_error=len>qmi->max_msg_len?EMSGSIZE:len<sizeof(qmi_header)?EBADMSG:ENOMEM;
		else if(qmi->rx.qlen==QMI_MAX_RX)qmi->rx_error=ENOBUFS;
		else{__skb_queue_tail(&qmi->rx,skb);skb=NULL;}
	}else if(qmi->server_mode&&skb&&qmi->rx.qlen<QMI_MAX_RX){
		__skb_queue_tail(&qmi->rx,skb);
		skb=NULL;
		schedule_server=true;
	}
	spinlock_unlock_irqrestore(&qmi->rx.lock,flags);
	if(schedule_server&&qmi->server_wq)queue_work(qmi->server_wq,&qmi->server_work);
	kfree_skb(skb);
}

int qmi_handle_init(qmi_handle**out,size_t max_msg_len,qmi_indication_fn indication,void*priv){
	qmi_handle*qmi;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if(max_msg_len<sizeof(qmi_header)||max_msg_len>QRTR_MAX_PAYLOAD)return EINVAL;
	if(!(qmi=zalloc(sizeof(*qmi))))return ENOMEM;
	qmi->max_msg_len=max_msg_len;
	qmi->indication=indication;
	qmi->priv=priv;
	skb_queue_head_init(&qmi->rx);
	if((r=qrtr_client_open(&qmi->client,qmi_receive,qmi))){free(qmi);return r;}
	*out=qmi;
	return 0;
}

int qmi_handle_set_peer_down(qmi_handle*qmi,qmi_peer_down_fn callback,void*priv){
	if(!qmi)return EINVAL;
	return qrtr_client_set_node_down(qmi->client,callback,priv);
}

static void qmi_txn_complete(qmi_txn*txn,int result){
	qmi_handle*qmi=txn->handle;
	qmi_txn**at;
	if(!qmi)return;
	for(at=&qmi->pending;*at&&*at!=txn;at=&(*at)->next){}
	if(*at){*at=txn->next;qmi->count--;}
	free(txn->request),txn->request=NULL,txn->request_len=0;
	txn->handle=NULL;
	txn->next=NULL;
	txn->result=result;
	txn->complete=true;
}

static void qmi_disconnect(qmi_handle*qmi,int error){
	uintn_t flags=spinlock_lock_irqsave(&qmi->rx.lock);
	qmi->connected=false;
	qmi->rx_error=0;
	spinlock_unlock_irqrestore(&qmi->rx.lock,flags);
	skb_queue_purge(&qmi->rx);
	while(qmi->pending)qmi_txn_complete(qmi->pending,error);
}

void qmi_handle_release(qmi_handle*qmi){
	if(!qmi)return;
	qmi_disconnect(qmi,ENOTCONN);
	qrtr_client_close(qmi->client);
	if(qmi->server_wq){
		flush_workqueue(qmi->server_wq);
		destroy_workqueue(qmi->server_wq);
	}
	skb_queue_purge(&qmi->rx);
	free(qmi);
}

int qmi_handle_set_request_handler(qmi_handle*qmi,qmi_request_fn handler,void*priv){
	if(!qmi||!handler)return EINVAL;
	if(qmi->connected||qmi->server_mode)return EBUSY;
	qmi->server_wq=alloc_ordered_workqueue("qmi-server",0);
	if(!qmi->server_wq)return ENOMEM;
	INIT_WORK(&qmi->server_work,qmi_server_dispatch);
	uintn_t flags=spinlock_lock_irqsave(&qmi->rx.lock);
	qmi->request_handler=handler;
	qmi->request_priv=priv;
	qmi->server_mode=true;
	spinlock_unlock_irqrestore(&qmi->rx.lock,flags);
	return 0;
}

int qmi_add_server(qmi_handle*qmi,uint32_t service,uint32_t version,uint32_t instance){
	if(!qmi||!service||!qmi->server_mode)return EINVAL;
	return qrtr_server_publish(qmi->client,service,version,instance);
}

int qmi_send_response(
	qmi_handle*qmi,const qrtr_address*dest,uint16_t txn_id,unsigned msg_id,
	size_t max_len,const qmi_elem_info*ei,const void*response
){
	void*msg=NULL;
	size_t len=max_len;
	int r;
	if(!qmi||!dest||max_len>qmi->max_msg_len-sizeof(qmi_header))return EINVAL;
	if((r=qmi_encode_message(&msg,QMI_RESPONSE,msg_id,&len,txn_id,ei,response)))return r;
	r=qrtr_send(qmi->client,dest,msg,len);
	free(msg);
	return r;
}

static int qmi_find_service(uint32_t id,uint32_t version,uint32_t instance,uint32_t node,qrtr_service*out){
	qrtr_service services[32];
	size_t count=ARRAY_SIZE(services);
	unsigned matches=0;
	int r=qrtr_lookup(id,version,instance,services,&count);
	if(r)return r;
	for(size_t i=0;i<count;i++)if(node==QRTR_NODE_BCAST||services[i].address.node==node){
		*out=services[i];
		matches++;
	}
	return matches==1?0:matches?EADDRINUSE:ENOENT;
}

static int qmi_select_service(qmi_handle*qmi,uint32_t id,uint32_t version,uint32_t instance,uint32_t node){
	qrtr_service service;
	int r;
	if(!qmi||!id)return EINVAL;
	if((r=qmi_find_service(id,version?QMI_SERVICE_VERSION_MAJOR(version):0,
		instance,node,&service)))return r;
	uintn_t flags=spinlock_lock_irqsave(&qmi->rx.lock);
	qmi->service=service;
	qmi->connected=true;
	spinlock_unlock_irqrestore(&qmi->rx.lock,flags);
	return 0;
}

int qmi_connect_service(qmi_handle*qmi,uint32_t id,uint32_t version,uint32_t instance,uint32_t node){
	if(!qmi||!id)return EINVAL;
	if(qmi->connected||qmi->pending||qmi->lookup_id)return EBUSY;
	return qmi_select_service(qmi,id,version,instance,node);
}

int qmi_add_lookup(qmi_handle*qmi,uint32_t id,uint32_t version,uint32_t instance,uint32_t node){
	if(!qmi||!id)return EINVAL;
	if(qmi->connected||qmi->pending)return EBUSY;
	qmi->lookup_id=id,qmi->lookup_version=version;
	qmi->lookup_instance=instance,qmi->lookup_node=node;
	return 0;
}

int qmi_get_service(qmi_handle*qmi,qrtr_service*out){
	if(!qmi||!out)return EINVAL;
	if(!qmi->connected)return ENOTCONN;
	*out=qmi->service;
	return 0;
}

int qmi_txn_init(qmi_handle*qmi,qmi_txn*txn,const qmi_elem_info*ei,void*response){
	if(!qmi||!txn||!ei||!response)return EINVAL;
	if(!qmi->connected)return ENOTCONN;
	if(qmi->count==QMI_MAX_PENDING||qmi->next_id==UINT16_MAX)return ENOSPC;
	for(qmi_txn*t=qmi->pending;t;t=t->next)if(t==txn)return EBUSY;
	*txn=(qmi_txn){.handle=qmi,.next=qmi->pending,.ei=ei,.response=response,.id=++qmi->next_id};
	qmi->pending=txn;
	qmi->count++;
	return 0;
}

int qmi_send_request(qmi_handle*qmi,qmi_txn*txn,unsigned msg_id,size_t max_len,
	const qmi_elem_info*ei,const void*request,unsigned timeout_ms){
	void*msg=NULL;
	size_t len=max_len;
	int r;
	if(!qmi||!txn||txn->handle!=qmi||txn->sent||txn->request||!timeout_ms)return EINVAL;
	if(max_len>qmi->max_msg_len-sizeof(qmi_header))return EMSGSIZE;
	if((r=qmi_encode_message(&msg,QMI_REQUEST,msg_id,&len,txn->id,ei,request)))return r;
	txn->msg_id=msg_id;
	txn->deadline=timer_read_milliseconds()+timeout_ms;
	r=qrtr_send(qmi->client,&qmi->service.address,msg,len);
	if(r==EAGAIN){txn->request=msg,txn->request_len=len;return 0;}
	free(msg);
	if(r)qmi_txn_complete(txn,r);
	else txn->sent=true;
	return r;
}

void qmi_txn_cancel(qmi_txn*txn){
	if(txn&&txn->handle)qmi_txn_complete(txn,ECANCELED);
}

int qmi_txn_result(const qmi_txn*txn){
	if(!txn)return EINVAL;
	return txn->complete?txn->result:EAGAIN;
}

int qmi_handle_poll(qmi_handle*qmi,uint64_t now){
	qrtr_service service;
	struct sk_buff*skb;
	int r;
	if(!qmi)return EINVAL;
	if(!qmi->connected){
		if(!qmi->lookup_id)return ENOTCONN;
		return qmi_select_service(qmi,qmi->lookup_id,qmi->lookup_version,
			qmi->lookup_instance,qmi->lookup_node);
	}
	if(qmi->lookup_id)
		r=qmi_find_service(qmi->lookup_id,qmi->lookup_version,qmi->lookup_instance,
			qmi->lookup_node,&service);
	else r=qmi_find_service(qmi->service.service,qmi->service.version,qmi->service.instance,
		qmi->service.address.node,&service);
	if(r||service.generation!=qmi->service.generation){
		qmi_disconnect(qmi,ENETRESET);
		return ENETRESET;
	}
	uintn_t flags=spinlock_lock_irqsave(&qmi->rx.lock);
	r=qmi->rx_error;
	spinlock_unlock_irqrestore(&qmi->rx.lock,flags);
	if(r){qmi_disconnect(qmi,r);return r;}
	while((skb=skb_dequeue(&qmi->rx))){
		qmi_header hdr;
		memcpy(&hdr,skb->data,sizeof(hdr));
		unsigned id=le16toh(hdr.msg_id);
		if(le16toh(hdr.msg_len)!=skb->len-sizeof(hdr)){kfree_skb(skb);qmi_disconnect(qmi,EBADMSG);return EBADMSG;}
		if(hdr.type==QMI_RESPONSE){
			qmi_txn*t;
			for(t=qmi->pending;t&&t->id!=le16toh(hdr.txn_id);t=t->next){}
			if(t&&t->sent&&t->msg_id==id){
				r=now>=t->deadline?ETIMEDOUT:qmi_decode_message(skb->data,skb->len,t->ei,t->response);
				qmi_txn_complete(t,r);
			}
		}else if(hdr.type==QMI_INDICATION&&qmi->indication)
			qmi->indication(qmi->priv,id,skb->data,skb->len);
		kfree_skb(skb);
	}
	for(qmi_txn*t=qmi->pending,*next;t;t=next){
		next=t->next;
		if((t->sent||t->request)&&now>=t->deadline){qmi_txn_complete(t,ETIMEDOUT);continue;}
		if(t->request){
			r=qrtr_send(qmi->client,&qmi->service.address,t->request,t->request_len);
			if(r==EAGAIN)continue;
			if(r){qmi_txn_complete(t,r);continue;}
			free(t->request),t->request=NULL,t->request_len=0,t->sent=true;
		}
	}
	return 0;
}
