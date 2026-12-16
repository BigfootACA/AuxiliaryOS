// SPDX-License-Identifier: GPL-2.0-only

#define TAG "qrtr-smd"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/workqueue.h>
#include<kernel/net/qrtr.h>
#include<kernel/remoteproc/rpmsg.h>

typedef struct qrtr_smd_packet{
	struct qrtr_smd_packet*next;
	size_t len;
	uint8_t data[];
}qrtr_smd_packet;

typedef struct qrtr_smd_dev{
	qrtr_endpoint ep;
	rpmsg_device*rpdev;
	rpmsg_endpoint*channel;
	workqueue*wq;
	work_struct work;
	spinlock lock;
	qrtr_smd_packet*head;
	qrtr_smd_packet*tail;
	bool hello_sent;
	bool stopping;
}qrtr_smd_dev;

static int qrtr_smd_xmit(qrtr_endpoint*ep,struct sk_buff*skb){
	qrtr_smd_dev*qdev=ep->priv;
	int r=rpmsg_send(qdev->channel,skb->data,skb->len);
	kfree_skb(skb);
	return r;
}

static void qrtr_smd_work(work_struct*work){
	qrtr_smd_dev*qdev=container_of(work,qrtr_smd_dev,work);
	if(!qdev->hello_sent&&!__atomic_load_n(&qdev->stopping,__ATOMIC_ACQUIRE)){
		qdev->hello_sent=true;
		int r=qrtr_endpoint_hello(&qdev->ep);
		if(r)log_debug("HELLO on %s failed: %s",qdev->rpdev->id.name,strerror(r));
	}
	for(;;){
		qrtr_smd_packet*pkt;
		uintn_t flags=spinlock_lock_irqsave(&qdev->lock);
		pkt=qdev->head;
		if(pkt){
			qdev->head=pkt->next;
			if(!qdev->head)qdev->tail=NULL;
		}
		spinlock_unlock_irqrestore(&qdev->lock,flags);
		if(!pkt)break;
		if(!__atomic_load_n(&qdev->stopping,__ATOMIC_ACQUIRE)){
			int r=qrtr_endpoint_post(&qdev->ep,pkt->data,pkt->len);
			if(r&&r!=ENOENT)log_debug("post len=%zu failed: %s",pkt->len,strerror(r));
		}
		free(pkt);
	}
}

static int qrtr_smd_callback(
	rpmsg_device*rpdev,const void*data,size_t len,void*priv,uint32_t addr
){
	qrtr_smd_dev*qdev=__atomic_load_n(&rpdev->driver_private,__ATOMIC_ACQUIRE);
	qrtr_smd_packet*pkt;
	uintn_t flags;
	(void)priv;
	(void)addr;
	if(!qdev||__atomic_load_n(&qdev->stopping,__ATOMIC_ACQUIRE))return EAGAIN;
	if(!data||!len||len>QRTR_MAX_PAYLOAD+64U)return EINVAL;
	pkt=malloc(sizeof(*pkt)+len);
	if(!pkt)return ENOMEM;
	pkt->next=NULL;
	pkt->len=len;
	memcpy(pkt->data,data,len);
	flags=spinlock_lock_irqsave(&qdev->lock);
	if(qdev->tail)qdev->tail->next=pkt;
	else qdev->head=pkt;
	qdev->tail=pkt;
	spinlock_unlock_irqrestore(&qdev->lock,flags);
	queue_work(qdev->wq,&qdev->work);
	return 0;
}

static int qrtr_smd_probe(rpmsg_device*rpdev){
	qrtr_smd_dev*qdev;
	int r;
	if(!rpdev||!rpdev->endpoint)return EINVAL;
	if(!(qdev=zalloc(sizeof(*qdev))))return ENOMEM;
	qdev->rpdev=rpdev;
	qdev->channel=rpdev->endpoint;
	spinlock_init(&qdev->lock);
	INIT_WORK(&qdev->work,qrtr_smd_work);
	qdev->wq=alloc_ordered_workqueue("qrtr-smd",0);
	if(!qdev->wq){
		r=errno?:ENOMEM;
		free(qdev);
		return r;
	}
	qdev->ep=(qrtr_endpoint){.xmit=qrtr_smd_xmit,.priv=qdev};
	if((r=qrtr_endpoint_register(&qdev->ep,QRTR_EP_NID_AUTO))){
		destroy_workqueue(qdev->wq);
		free(qdev);
		return r;
	}
	__atomic_store_n(&rpdev->driver_private,qdev,__ATOMIC_RELEASE);
	queue_work(qdev->wq,&qdev->work);
	log_debug("registered QRTR RPMsg endpoint on %s",rpdev->id.name);
	return 0;
}

static void qrtr_smd_remove(rpmsg_device*rpdev){
	qrtr_smd_dev*qdev;
	qrtr_smd_packet*pkt;
	if(!rpdev)return;
	qdev=__atomic_exchange_n(&rpdev->driver_private,NULL,__ATOMIC_ACQ_REL);
	if(!qdev)return;
	__atomic_store_n(&qdev->stopping,true,__ATOMIC_RELEASE);
	destroy_workqueue(qdev->wq);
	while((pkt=qdev->head)){
		qdev->head=pkt->next;
		free(pkt);
	}
	qdev->tail=NULL;
	qrtr_endpoint_unregister(&qdev->ep);
	free(qdev);
}

static const rpmsg_device_id qrtr_smd_ids[]={
	{"IPCRTR"},
	{{0}},
};

static rpmsg_driver qrtr_smd_driver={
	.name="qcom-smd-qrtr",
	.id_table=qrtr_smd_ids,
	.probe=qrtr_smd_probe,
	.remove=qrtr_smd_remove,
	.callback=qrtr_smd_callback,
};

REGISTER_RPMSG_DRIVER(qrtr_smd_driver);
