/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMD RPMsg endpoint operations. */

#define TAG "qcom-smd"
#include"qcom-smd.h"

#define SMD_OPEN_TIMEOUT_MS 1000U

static void qcom_smd_destroy_ept(rpmsg_endpoint*ept);
static void qcom_smd_quiesce_ept(rpmsg_endpoint*ept);
static int qcom_smd_send(rpmsg_endpoint*ept,const void*data,size_t length);
static int qcom_smd_sendto(
	rpmsg_endpoint*ept,const void*data,size_t length,uint32_t destination
);
static int qcom_smd_trysend(rpmsg_endpoint*ept,const void*data,size_t length);
static int qcom_smd_trysendto(
	rpmsg_endpoint*ept,const void*data,size_t length,uint32_t destination
);

static const rpmsg_endpoint_ops qcom_smd_endpoint_ops={
	.quiesce=qcom_smd_quiesce_ept,
	.destroy_ept=qcom_smd_destroy_ept,
	.send=qcom_smd_send,
	.sendto=qcom_smd_sendto,
	.trysend=qcom_smd_trysend,
	.trysendto=qcom_smd_trysendto,
};

static rpmsg_endpoint*qcom_smd_create_ept(
	rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,
	const rpmsg_channel_info*channel
){
	qcom_smd_device*qsdev;
	qcom_smd_endpoint*endpoint;
	qcom_smd_channel*smd;
	int r;
	if(unlikely(!rpdev||!callback||!channel))return (SETERR(EINVAL),NULL);
	qsdev=container_of(rpdev,qcom_smd_device,rpdev);
	if(unlikely(!(smd=qcom_smd_find_channel(qsdev->edge,channel->name))))
		return (SETERR(ENOENT),NULL);
	if(smd->rpdev!=rpdev||qsdev->endpoint)return (SETERR(EBUSY),NULL);
	if(!(endpoint=zalloc(sizeof(*endpoint))))return (SETERR(ENOMEM),NULL);
	endpoint->channel=smd;
	endpoint->callback=callback,endpoint->private=private;
	endpoint->ept.rpdev=rpdev;
	endpoint->ept.callback=callback;
	endpoint->ept.private=private;
	endpoint->ept.address=RPMSG_ADDR_ANY;
	endpoint->ept.ops=&qcom_smd_endpoint_ops;
	qsdev->endpoint=endpoint;
	qcom_smd_trace(smd,"endpoint open begin");
	if((r=qcom_smd_channel_open(smd,SMD_OPEN_TIMEOUT_MS))!=0){
		device_trace_probe_printf(qsdev->edge->dev,
			"SMD %s: endpoint open failed %d",smd->name,r);
		qsdev->endpoint=NULL;
		free(endpoint);
		SETERR(r);
		return NULL;
	}
	qcom_smd_trace(smd,"endpoint open complete");
	return &endpoint->ept;
}

static void qcom_smd_quiesce_ept(rpmsg_endpoint*ept){
	qcom_smd_endpoint*endpoint=container_of(ept,qcom_smd_endpoint,ept);
	qcom_smd_device*qsdev=container_of(ept->rpdev,qcom_smd_device,rpdev);
	(void)mutex_lock_uninterruptible(&endpoint->channel->rx_lock);
	endpoint->callback=NULL;
	if(qsdev->endpoint==endpoint)qsdev->endpoint=NULL;
	mutex_unlock(&endpoint->channel->rx_lock);
}

static void qcom_smd_destroy_ept(rpmsg_endpoint*ept){
	qcom_smd_endpoint*endpoint;
	qcom_smd_device*qsdev;
	if(unlikely(!ept))return;
	endpoint=container_of(ept,qcom_smd_endpoint,ept);
	qcom_smd_quiesce_ept(ept);
	if(endpoint->channel){
		qcom_smd_channel_close(endpoint->channel);
		if(ept->rpdev){
			qsdev=container_of(ept->rpdev,qcom_smd_device,rpdev);
			if(qsdev->endpoint==endpoint)qsdev->endpoint=NULL;
		}
	}
	free(endpoint);
}

static int qcom_smd_send(rpmsg_endpoint*ept,const void*data,size_t length){
	qcom_smd_endpoint*endpoint=container_of(ept,qcom_smd_endpoint,ept);
	return qcom_smd_channel_send(endpoint->channel,data,length,true);
}

static int qcom_smd_sendto(
	rpmsg_endpoint*ept,const void*data,size_t length,uint32_t destination
){
	(void)destination;
	return qcom_smd_send(ept,data,length);
}

static int qcom_smd_trysend(rpmsg_endpoint*ept,const void*data,size_t length){
	qcom_smd_endpoint*endpoint=container_of(ept,qcom_smd_endpoint,ept);
	return qcom_smd_channel_send(endpoint->channel,data,length,false);
}

static int qcom_smd_trysendto(
	rpmsg_endpoint*ept,const void*data,size_t length,uint32_t destination
){
	(void)destination;
	return qcom_smd_trysend(ept,data,length);
}

static int qcom_smd_announce_create(rpmsg_device*rpdev){
	qcom_smd_device*qsdev;
	if(unlikely(!rpdev))return EINVAL;
	qsdev=container_of(rpdev,qcom_smd_device,rpdev);
	return qcom_smd_edge_notify(qsdev->edge);
}

const rpmsg_device_ops qcom_smd_device_ops={
	.create_ept=qcom_smd_create_ept,
	.announce_create=qcom_smd_announce_create,
};

int qcom_smd_endpoint_rx(
	qcom_smd_channel*channel,const void*data,size_t length,void*private
){
	qcom_smd_endpoint*endpoint=private;
	(void)channel;
	if(!endpoint||!endpoint->callback)return EINVAL;
	return endpoint->callback(
		endpoint->ept.rpdev,data,length,endpoint->private,RPMSG_ADDR_ANY
	);
}
