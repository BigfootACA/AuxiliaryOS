/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm GLINK native and SMEM transport interfaces. */

#ifndef _KERNEL_QCOM_GLINK_H
#define _KERNEL_QCOM_GLINK_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/remoteproc/remoteproc.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct qcom_glink qcom_glink;
typedef struct qcom_glink_smem qcom_glink_smem;
typedef struct qcom_glink_pipe qcom_glink_pipe;
typedef struct qcom_rproc_glink qcom_rproc_glink;

#define GLINK_FEATURE_INTENT_REUSE BIT(0)
#define GLINK_FEATURE_MIGRATION    BIT(1)
#define GLINK_FEATURE_TRACER_PKT   BIT(2)

struct qcom_glink_pipe{
	size_t length;
	size_t(*avail)(qcom_glink_pipe*pipe);
	void(*peek)(qcom_glink_pipe*pipe,void*data,unsigned offset,size_t count);
	void(*advance)(qcom_glink_pipe*pipe,size_t count);
	void(*write)(
		qcom_glink_pipe*pipe,const void*header,size_t header_length,
		const void*data,size_t data_length
	);
	int(*write_notify)(qcom_glink_pipe*pipe);
	void(*kick)(qcom_glink_pipe*pipe);
};

struct qcom_rproc_glink{
	remoteproc_subdev subdev;
	device*parent;
	of_node*node;
	qcom_glink_smem*edge;
	const char*ssr_name;
	uint32_t remote_pid;
	bool added;
};

extern qcom_glink*qcom_glink_native_probe(
	device*dev,of_node*node,unsigned long features,qcom_glink_pipe*rx,
	qcom_glink_pipe*tx,bool intentless
);
extern int qcom_glink_native_remove(qcom_glink*glink);
extern void qcom_glink_native_rx(qcom_glink*glink);

extern qcom_glink_smem*qcom_glink_smem_register(device*parent,of_node*node);
extern qcom_glink_smem*qcom_glink_smem_register_for_remote(
	device*parent,of_node*node,uint32_t remote_pid
);
extern int qcom_glink_smem_unregister(qcom_glink_smem*edge);
/* Only while the remote processor is stopped. */
extern int qcom_glink_smem_reset(uint32_t remote_pid);

extern int qcom_glink_remoteproc_init(
	remoteproc*rproc,qcom_rproc_glink*subdevice,const char*ssr_name
);
extern int qcom_glink_remoteproc_deinit(
	remoteproc*rproc,qcom_rproc_glink*subdevice
);

#endif
