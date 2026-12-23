/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _QRTR_PRIVATE_H
#define _QRTR_PRIVATE_H

#include<errno.h>
#include<endian.h>
#include<kernel/net/qrtr.h>
#include<kernel/core/idr.h>
#include<kernel/task/sync.h>

#define QRTR_MAX_NODES 512U
#define QRTR_MAX_SERVERS 256U
#define QRTR_MAX_FLOWS 256U

typedef struct qrtr_ref{
	struct kref ref;
	completion done;
}qrtr_ref;

typedef struct qrtr_server{
	qrtr_service service;
	struct qrtr_server*next;
}qrtr_server;

typedef struct qrtr_flow{
	uint32_t port;
	unsigned pending;
	uint64_t generation;
	bool retry;
	struct qrtr_flow*next;
}qrtr_flow;

struct qrtr_node{
	qrtr_ref ref;
	qrtr_endpoint*ep;
	uint32_t nid;
	bool hello;
	unsigned num_servers,num_flows;
	qrtr_server*servers;
	qrtr_flow*flows;
	qrtr_node*next;
};

struct qrtr_client{
	qrtr_ref ref;
	qrtr_address address;
	qrtr_receive_fn receive;
	void*priv;
	qrtr_node_down_fn node_down;
	void*node_down_priv;
};

extern mutex qrtr_lock;
extern qrtr_node*qrtr_nodes;
extern qrtr_server*qrtr_local_servers;
extern void qrtr_ns_remove(qrtr_node*node);
extern int qrtr_ns_message(qrtr_node*node,unsigned type,const qrtr_ctrl_pkt*pkt);

#endif
