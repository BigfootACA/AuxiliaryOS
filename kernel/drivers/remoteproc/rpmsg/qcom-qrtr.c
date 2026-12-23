/* SPDX-License-Identifier: GPL-2.0-only */
/* RPMsg IPC router transport, derived from Linux net/qrtr/smd.c. */

#define TAG "qcom-qrtr"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/net/qrtr.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

#define QCOM_QRTR_MAX_FRAME (QRTR_MAX_PAYLOAD+32U)

typedef struct qcom_rpmsg_qrtr{
	qrtr_endpoint endpoint;
	rpmsg_endpoint*channel;
	delayed_work hello;
	completion callbacks_drained;
	unsigned callbacks;
	unsigned hello_attempts;
	bool stopping,hello_done;
}qcom_rpmsg_qrtr;

/* Serialize callback entry with removal even when RPMsg cannot quiesce RX. */
static spinlock state_lock=spinlock_initiator;

static bool qcom_qrtr_stopping(qcom_rpmsg_qrtr*transport){
	uintn_t flags=spinlock_lock_irqsave(&state_lock);
	bool stopping=transport->stopping;
	spinlock_unlock_irqrestore(&state_lock,flags);
	return stopping;
}

static void qcom_qrtr_callback_done(qcom_rpmsg_qrtr*transport){
	uintn_t flags=spinlock_lock_irqsave(&state_lock);
	transport->callbacks--;
	if(transport->stopping&&!transport->callbacks)
		complete_all(&transport->callbacks_drained);
	spinlock_unlock_irqrestore(&state_lock,flags);
}

static void qcom_qrtr_hello(work_struct*work){
	qcom_rpmsg_qrtr*transport=container_of(
		to_delayed_work(work),qcom_rpmsg_qrtr,hello
	);
	int result;
	if(__atomic_load_n(&transport->hello_done,__ATOMIC_ACQUIRE)||qcom_qrtr_stopping(transport))return;
	result=qrtr_endpoint_hello(&transport->endpoint);
	if(!result)__atomic_store_n(&transport->hello_done,true,__ATOMIC_RELEASE);
	else if(result!=ENODEV&&!qcom_qrtr_stopping(transport)&&
		__atomic_add_fetch(&transport->hello_attempts,1U,__ATOMIC_RELAXED)<3U)
		schedule_delayed_work(&transport->hello,100);
}

static int qcom_qrtr_xmit(qrtr_endpoint*endpoint,struct sk_buff*packet){
	qcom_rpmsg_qrtr*transport=endpoint->priv;
	int result=rpmsg_trysend(transport->channel,packet->data,packet->len);
	kfree_skb(packet);
	return result;
}

static int qcom_qrtr_receive(
	rpmsg_device*rpdev,const void*data,size_t length,void*private,uint32_t source
){
	qcom_rpmsg_qrtr*transport;
	uintn_t flags;
	int result;
	(void)private;
	(void)source;
	if(!rpdev)return -EAGAIN;
	flags=spinlock_lock_irqsave(&state_lock);
	transport=__atomic_load_n(&rpdev->driver_private,__ATOMIC_ACQUIRE);
	if(!transport||transport->stopping){
		spinlock_unlock_irqrestore(&state_lock,flags);
		return -EAGAIN;
	}
	transport->callbacks++;
	spinlock_unlock_irqrestore(&state_lock,flags);
	if(!data||!length||length>QCOM_QRTR_MAX_FRAME)
		result=length>QCOM_QRTR_MAX_FRAME?EMSGSIZE:EINVAL;
	else result=qrtr_endpoint_post(&transport->endpoint,data,length);
	/* A HELLO that gave up is tried again once the peer is heard; before the callback drains. */
	if(!__atomic_load_n(&transport->hello_done,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&transport->hello_attempts,0U,__ATOMIC_RELAXED);
		(void)mod_delayed_work(system_wq,&transport->hello,0);
	}
	qcom_qrtr_callback_done(transport);
	if(result==EINVAL||result==EBADMSG||result==EPROTONOSUPPORT||
	   result==ENOENT||result==EEXIST||result==ENOSPC||result==ENODEV||result==EMSGSIZE)return 0;
	/* Negative keeps the packet in an SMD FIFO for another try. */
	return result?-result:0;
}

static int qcom_qrtr_probe(rpmsg_device*rpdev){
	qcom_rpmsg_qrtr*transport;
	int result;
	if(!rpdev||!rpdev->endpoint)return EINVAL;
	if(!(transport=zalloc(sizeof(*transport))))return ENOMEM;
	transport->channel=rpdev->endpoint;
	transport->endpoint=(qrtr_endpoint){
		.xmit=qcom_qrtr_xmit,.priv=transport,
	};
	completion_init(&transport->callbacks_drained,"qcom-qrtr-callbacks");
	INIT_DELAYED_WORK(&transport->hello,qcom_qrtr_hello);
	if((result=qrtr_endpoint_register(&transport->endpoint,QRTR_EP_NID_AUTO))!=0){
		free(transport);
		return result;
	}
	__atomic_store_n(&rpdev->driver_private,transport,__ATOMIC_RELEASE);
	schedule_delayed_work(&transport->hello,0);
	return 0;
}

static void qcom_qrtr_remove(rpmsg_device*rpdev){
	qcom_rpmsg_qrtr*transport=rpdev?__atomic_load_n(&rpdev->driver_private,__ATOMIC_ACQUIRE):NULL;
	uintn_t flags;
	if(!transport)return;
	flags=spinlock_lock_irqsave(&state_lock);
	transport->stopping=true;
	if(!transport->callbacks)complete_all(&transport->callbacks_drained);
	spinlock_unlock_irqrestore(&state_lock,flags);
	/*
	 * A running callback may queue the HELLO work, so drain them first. A QRTR
	 * client's receive() runs inside one: removing from there waits for itself.
	 */
	(void)wait_for_completion_uninterruptible(&transport->callbacks_drained);
	cancel_delayed_work_sync(&transport->hello);
	qrtr_endpoint_unregister(&transport->endpoint);
	flags=spinlock_lock_irqsave(&state_lock);
	__atomic_store_n(&rpdev->driver_private,NULL,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&state_lock,flags);
	free(transport);
}

static rpmsg_driver qcom_qrtr_driver={
	.name="IPCRTR",
	.probe=qcom_qrtr_probe,
	.remove=qcom_qrtr_remove,
	.callback=qcom_qrtr_receive,
};

REGISTER_RPMSG_DRIVER(qcom_qrtr_driver);
