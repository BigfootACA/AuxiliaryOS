/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm shared memory driver channel interfaces. */

#ifndef _KERNEL_SOC_QCOM_SMD_H
#define _KERNEL_SOC_QCOM_SMD_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/remoteproc/remoteproc.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct qcom_smd_edge qcom_smd_edge;
typedef struct qcom_smd_channel qcom_smd_channel;
typedef struct qcom_rproc_smd qcom_rproc_smd;

#define QCOM_SMD_PACKET_HEADER_LEN 20U
#define QCOM_SMD_ALLOC_TBL_COUNT   2U
#define QCOM_SMD_ALLOC_TBL_SIZE    64U
#define QCOM_SMD_CHANNEL_NAME_LEN  20U
#define QCOM_SMD_FLAGS_EDGE_MASK   0xffU
#define QCOM_SMD_FLAGS_STREAM      BIT(8)
#define QCOM_SMD_FLAGS_PACKET      BIT(9)

typedef enum qcom_smd_channel_state{
	QCOM_SMD_CHANNEL_CLOSED,
	QCOM_SMD_CHANNEL_OPENING,
	QCOM_SMD_CHANNEL_OPENED,
	QCOM_SMD_CHANNEL_FLUSHING,
	QCOM_SMD_CHANNEL_CLOSING,
	QCOM_SMD_CHANNEL_RESET,
	QCOM_SMD_CHANNEL_RESET_OPENING,
}qcom_smd_channel_state;

typedef struct __attribute__((packed)) qcom_smd_alloc_entry{
	uint8_t name[QCOM_SMD_CHANNEL_NAME_LEN];
	uint32_t cid;
	uint32_t flags;
	uint32_t ref_count;
}qcom_smd_alloc_entry;

typedef int(*qcom_smd_rx_callback)(
	qcom_smd_channel*channel,const void*data,size_t length,void*private
);

struct qcom_rproc_smd{
	remoteproc_subdev subdev;
	device*parent;
	of_node*node;
	qcom_smd_edge*edge;
	bool added;
};

extern qcom_smd_edge*qcom_smd_register_edge(device*parent,of_node*node);
extern int qcom_smd_unregister_edge(qcom_smd_edge*edge);
extern qcom_smd_channel*qcom_smd_find_channel(
	qcom_smd_edge*edge,const char*name
);

extern qcom_smd_channel*qcom_smd_channel_create(
	qcom_smd_edge*edge,const char*name,void*info,size_t info_size,bool word,
	void*tx_fifo,void*rx_fifo,size_t fifo_size
);
extern int qcom_smd_channel_destroy(qcom_smd_channel*channel);
extern int qcom_smd_channel_open(qcom_smd_channel*channel,uint64_t timeout_ms);
extern void qcom_smd_channel_close(qcom_smd_channel*channel);
extern int qcom_smd_channel_rx(
	qcom_smd_channel*channel,qcom_smd_rx_callback callback,void*private
);
extern int qcom_smd_channel_send(
	qcom_smd_channel*channel,const void*data,size_t length,bool wait
);
extern size_t qcom_smd_channel_tx_avail(qcom_smd_channel*channel);
extern size_t qcom_smd_channel_rx_avail(qcom_smd_channel*channel);
extern qcom_smd_channel_state qcom_smd_channel_get_state(
	qcom_smd_channel*channel,bool remote
);

extern int qcom_smd_remoteproc_init(
	remoteproc*rproc,qcom_rproc_smd*subdevice
);
extern int qcom_smd_remoteproc_deinit(
	remoteproc*rproc,qcom_rproc_smd*subdevice
);

#endif
