/* SPDX-License-Identifier: GPL-2.0-only */

#include<errno.h>
#include<stdlib.h>
#include<kernel/net/qrtr.h>
#include<kernel/net/qrtr-mhi.h>

#define QRTR_MHI_MTU (QRTR_MAX_PAYLOAD+32U)

struct qrtr_mhi{
	qrtr_endpoint ep;
	mhi_controller*cntrl;
	unsigned ul,dl;
	bool started;
};

typedef struct qrtr_mhi_rx{
	qrtr_mhi*qdev;
	uint8_t data[QRTR_MHI_MTU];
}qrtr_mhi_rx;

static void qrtr_mhi_ul(mhi_controller*c,unsigned channel,const mhi_result*result){
	(void)c;(void)channel;
	kfree_skb(result->cookie);
}

static void qrtr_mhi_dl(mhi_controller*c,unsigned channel,const mhi_result*result){
	qrtr_mhi_rx*rx=result->cookie;
	qrtr_mhi*qdev=rx->qdev;
	if(result->transaction_status==ENOTCONN){free(rx);return;}
	if(!result->transaction_status)
		(void)qrtr_endpoint_post(&qdev->ep,rx->data,result->bytes_xferd);
	if(mhi_queue_buf(c,channel,rx->data,sizeof(rx->data),rx))free(rx);
}

static int qrtr_mhi_xmit(qrtr_endpoint*ep,struct sk_buff*skb){
	qrtr_mhi*qdev=ep->priv;
	int r=mhi_queue_buf(qdev->cntrl,qdev->ul,skb->data,skb->len,skb);
	if(r)kfree_skb(skb);
	return r;
}

int qrtr_mhi_probe(qrtr_mhi**out,mhi_controller*c,unsigned ul,unsigned dl){
	qrtr_mhi*qdev;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if(!c||ul==dl)return EINVAL;
	if(!(qdev=zalloc(sizeof(*qdev))))return ENOMEM;
	qdev->cntrl=c,qdev->ul=ul,qdev->dl=dl;
	qdev->ep=(qrtr_endpoint){.xmit=qrtr_mhi_xmit,.priv=qdev};
	if((r=mhi_prepare_for_transfer(c,ul,qrtr_mhi_ul))||
		(r=mhi_prepare_for_transfer(c,dl,qrtr_mhi_dl))||
		(r=qrtr_endpoint_register(&qdev->ep,QRTR_EP_NID_AUTO))){free(qdev);return r;}
	*out=qdev;
	return 0;
}

int qrtr_mhi_start(qrtr_mhi*qdev){
	unsigned count;
	int r;
	if(!qdev)return EINVAL;
	if(qdev->started)return EALREADY;
	count=mhi_get_free_desc_count(qdev->cntrl,qdev->dl);
	if(!count||!mhi_get_free_desc_count(qdev->cntrl,qdev->ul))return EAGAIN;
	qdev->started=true;
	for(unsigned i=0;i<count;i++){
		qrtr_mhi_rx*rx=malloc(sizeof(*rx));
		if(!rx)return ENOMEM;
		rx->qdev=qdev;
		r=mhi_queue_buf(qdev->cntrl,qdev->dl,rx->data,sizeof(rx->data),rx);
		if(r){free(rx);return r;}
	}
	return qrtr_endpoint_hello(&qdev->ep);
}

int qrtr_mhi_remove(qrtr_mhi*qdev){
	if(!qdev)return EINVAL;
	if(!mhi_is_quiesced(qdev->cntrl))return EBUSY;
	qrtr_endpoint_unregister(&qdev->ep);
	free(qdev);
	return 0;
}
