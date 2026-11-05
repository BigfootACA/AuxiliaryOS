/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_REMOTEPROC_RPMSG_QCOM_SMD_QCOM_SMD_H
#define KERNEL_DRIVERS_REMOTEPROC_RPMSG_QCOM_SMD_QCOM_SMD_H

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/wait-event.h>
#include<kernel/soc/qcom/smd.h>

#define SMD_INFO_BYTE_SIZE 20U
#define SMD_INFO_WORD_SIZE 44U

typedef struct smd_channel_info{
	uint32_t state;
	uint8_t fdsr;
	uint8_t fcts;
	uint8_t fcd;
	uint8_t fri;
	uint8_t fhead;
	uint8_t ftail;
	uint8_t fstate;
	uint8_t fblockreadintr;
	uint32_t tail;
	uint32_t head;
}smd_channel_info;

typedef struct smd_channel_info_word{
	uint32_t state;
	uint32_t fdsr;
	uint32_t fcts;
	uint32_t fcd;
	uint32_t fri;
	uint32_t fhead;
	uint32_t ftail;
	uint32_t fstate;
	uint32_t fblockreadintr;
	uint32_t tail;
	uint32_t head;
}smd_channel_info_word;

typedef struct smd_channel_info_pair{
	smd_channel_info tx;
	smd_channel_info rx;
}smd_channel_info_pair;

typedef struct smd_channel_info_word_pair{
	smd_channel_info_word tx;
	smd_channel_info_word rx;
}smd_channel_info_word_pair;

typedef enum smd_info_field{
	SMD_INFO_STATE,
	SMD_INFO_FDSR,
	SMD_INFO_FCTS,
	SMD_INFO_FCD,
	SMD_INFO_FRI,
	SMD_INFO_FHEAD,
	SMD_INFO_FTAIL,
	SMD_INFO_FSTATE,
	SMD_INFO_FBLOCKREADINTR,
	SMD_INFO_TAIL,
	SMD_INFO_HEAD,
}smd_info_field;

struct qcom_smd_edge{
	device*dev;
	const char*name;
	unsigned edge_id;
	unsigned remote_pid;
	int(*signal)(qcom_smd_edge*edge);
	qcom_smd_channel*channels;
	spinlock lock;
	bool removing;
};

struct qcom_smd_channel{
	qcom_smd_edge*edge;
	char name[QCOM_SMD_CHANNEL_NAME_LEN+1];
	void*info;
	size_t info_size;
	uint8_t*tx_fifo;
	uint8_t*rx_fifo;
	size_t fifo_size;
	uint8_t*bounce;
	mutex tx_lock;
	mutex rx_lock;
	spinlock state_lock;
	wait_queue state_event;
	wait_queue blockread_event;
	wait_queue drain_event;
	qcom_smd_channel_state state;
	qcom_smd_channel_state remote_state;
	size_t packet_size;
	qcom_smd_channel*next;
	_Atomic unsigned users;
	bool word;
	bool linked;
	bool removing;
};

extern uint32_t qcom_smd_info_get(
	qcom_smd_channel*channel,bool tx,smd_info_field field
);
extern void qcom_smd_info_set(
	qcom_smd_channel*channel,bool tx,smd_info_field field,uint32_t value
);
extern int qcom_smd_info_validate(qcom_smd_channel*channel);
extern int qcom_smd_fifo_validate(
	qcom_smd_channel*channel,size_t length,size_t*packet_size
);
extern size_t qcom_smd_fifo_rx_avail(qcom_smd_channel*channel);
extern size_t qcom_smd_fifo_tx_avail(qcom_smd_channel*channel);
extern void qcom_smd_fifo_peek(
	qcom_smd_channel*channel,void*data,unsigned offset,size_t length
);
extern void qcom_smd_fifo_advance_rx(qcom_smd_channel*channel,size_t length);
extern void qcom_smd_fifo_write_tx(
	qcom_smd_channel*channel,const void*data,size_t length
);

#endif
