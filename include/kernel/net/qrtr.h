/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_NET_QRTR_H
#define _KERNEL_NET_QRTR_H

#include<kernel/core/skbuff.h>

#define QRTR_NODE_BCAST UINT32_MAX
#define QRTR_PORT_CTRL (UINT32_MAX-1)
#define QRTR_EP_NID_AUTO UINT32_MAX
#define QRTR_LOCAL_NODE 1U
#define QRTR_MAX_PAYLOAD 65500U

typedef enum qrtr_pkt_type{
	QRTR_TYPE_DATA=1,QRTR_TYPE_HELLO,QRTR_TYPE_BYE,
	QRTR_TYPE_NEW_SERVER,QRTR_TYPE_DEL_SERVER,QRTR_TYPE_DEL_CLIENT,
	QRTR_TYPE_RESUME_TX,QRTR_TYPE_EXIT,QRTR_TYPE_PING,
	QRTR_TYPE_NEW_LOOKUP,QRTR_TYPE_DEL_LOOKUP,
}qrtr_pkt_type;

typedef struct qrtr_address{
	uint32_t node,port;
}qrtr_address;

typedef void(*qrtr_node_down_fn)(void*priv,uint32_t node);

typedef struct qrtr_service{
	uint32_t service,version,instance;
	qrtr_address address;
	uint64_t generation;
}qrtr_service;

typedef struct qrtr_ctrl_pkt{
	uint32_t cmd;
	union{
		struct{uint32_t service,instance,node,port;}server;
		struct{uint32_t node,port;}client;
	};
}qrtr_ctrl_pkt;

typedef struct qrtr_node qrtr_node;
typedef struct qrtr_client qrtr_client;
typedef struct qrtr_endpoint{
	/* xmit consumes skb on both success and error. */
	int(*xmit)(struct qrtr_endpoint*ep,struct sk_buff*skb);
	void*priv;
	qrtr_node*node;
}qrtr_endpoint;

typedef void(*qrtr_receive_fn)(void*priv,const qrtr_address*source,const void*data,size_t len);

/* Task context. Stop ingress before unregister; do not close from callbacks. */
extern int qrtr_endpoint_register(qrtr_endpoint*ep,uint32_t nid);
extern void qrtr_endpoint_unregister(qrtr_endpoint*ep);
extern int qrtr_endpoint_hello(qrtr_endpoint*ep);
extern int qrtr_endpoint_post(qrtr_endpoint*ep,const void*data,size_t len);
extern int qrtr_client_open(qrtr_client**out,qrtr_receive_fn receive,void*priv);
extern void qrtr_client_close(qrtr_client*client);
extern int qrtr_client_set_node_down(
	qrtr_client*client,qrtr_node_down_fn callback,void*priv
);
extern qrtr_address qrtr_client_address(const qrtr_client*client);
extern int qrtr_server_publish(qrtr_client*client,uint32_t service,uint32_t version,uint32_t instance);
extern int qrtr_server_unpublish(qrtr_client*client,uint32_t service,uint32_t version,uint32_t instance);
extern int qrtr_send(qrtr_client*client,const qrtr_address*dest,const void*data,size_t len);
/* Zero filters match all; count is capacity on entry and match count on return. */
extern int qrtr_lookup(uint32_t service,uint32_t version,uint32_t instance,qrtr_service*out,size_t*count);

#endif
