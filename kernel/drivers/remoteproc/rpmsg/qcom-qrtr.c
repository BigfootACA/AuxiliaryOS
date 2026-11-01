/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm IPC router transport over RPMsg, derived from net/qrtr/smd.c. */

#define TAG "qcom-qrtr"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/net/qrtr.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/task/workqueue.h>

typedef struct qcom_rpmsg_qrtr{
	qrtr_endpoint endpoint;
	rpmsg_endpoint*channel;
	delayed_work hello;
	unsigned hello_attempts;
	bool hello_done;
}qcom_rpmsg_qrtr;

static void qcom_qrtr_hello(work_struct*work){
	qcom_rpmsg_qrtr*transport=container_of(to_delayed_work(work),qcom_rpmsg_qrtr,hello);
	int result;
	if(__atomic_load_n(&transport->hello_done,__ATOMIC_ACQUIRE))return;
	result=qrtr_endpoint_hello(&transport->endpoint);
	if(!result)__atomic_store_n(&transport->hello_done,true,__ATOMIC_RELEASE);
	else if(result!=ENODEV&&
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
	qcom_rpmsg_qrtr*transport=rpdev->driver_private;
	int result;
	(void)private;
	(void)source;
	if(!transport)return -EAGAIN;
	result=qrtr_endpoint_post(&transport->endpoint,data,length);
	if(!__atomic_load_n(&transport->hello_done,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&transport->hello_attempts,0U,__ATOMIC_RELAXED);
		(void)mod_delayed_work(system_wq,&transport->hello,0);
	}
	if(result==EINVAL||result==EBADMSG||result==EPROTONOSUPPORT||
	   result==ENOENT||result==EEXIST||result==ENOSPC||result==ENODEV)return 0;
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
	INIT_DELAYED_WORK(&transport->hello,qcom_qrtr_hello);
	if((result=qrtr_endpoint_register(&transport->endpoint,QRTR_EP_NID_AUTO))!=0){
		free(transport);
		return result;
	}
	rpdev->driver_private=transport;
	schedule_delayed_work(&transport->hello,0);
	return 0;
}

static void qcom_qrtr_remove(rpmsg_device*rpdev){
	qcom_rpmsg_qrtr*transport=rpdev->driver_private;
	if(!transport)return;
	cancel_delayed_work_sync(&transport->hello);
	qrtr_endpoint_unregister(&transport->endpoint);
	rpdev->driver_private=NULL;
	free(transport);
}

static rpmsg_driver qcom_qrtr_driver={
	.name="IPCRTR",
	.probe=qcom_qrtr_probe,
	.remove=qcom_qrtr_remove,
	.callback=qcom_qrtr_receive,
};

REGISTER_RPMSG_DRIVER(qcom_qrtr_driver);
