/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_QSEE_LOG_H
#define KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_QSEE_LOG_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

typedef struct qsee_log_data{
	device*dev;
	void*buffer;
	dma_addr_t dma;
	size_t size;
	uint64_t version;
	uint64_t bridge_handle;
	device_dma_handoff handoff;
	mutex lock;
	delayed_work poll;
	ipcbus_kchannel*data;
	ipcbus_kproperty*state;
	size_t cursor;
	bool dma_handoff_registered;
	bool published;
	bool available;
	bool secure_registered;
	bool was_listening;
}qsee_log_data;

extern int qsee_log_stream_init(qsee_log_data*log,const char*path,uint64_t version);
extern void qsee_log_stream_start(qsee_log_data*log);
extern void qsee_log_stream_stop(qsee_log_data*log);
extern void qsee_log_stream_destroy(qsee_log_data*log);
extern void qsee_log_flush(qsee_log_data*log);

#endif
