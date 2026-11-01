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

typedef struct qcom_rpmsg_qrtr{
	qrtr_endpoint endpoint;
	rpmsg_endpoint*channel;
}qcom_rpmsg_qrtr;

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
	if((result=qrtr_endpoint_register(&transport->endpoint,QRTR_EP_NID_AUTO))!=0){
		free(transport);
		return result;
	}
	rpdev->driver_private=transport;
	return 0;
}

static void qcom_qrtr_remove(rpmsg_device*rpdev){
	qcom_rpmsg_qrtr*transport=rpdev->driver_private;
	if(!transport)return;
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
