/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _QCOM_RMTFS_MEM_H
#define _QCOM_RMTFS_MEM_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/qcom/scm.h>

#define RMTFS_MAX_VMIDS  2U
#define RMTFS_MAX_PERMS  (RMTFS_MAX_VMIDS+1U)

typedef struct qcom_rmtfs_mem{
	device*dev;
	spinlock lock;
	void*base;
	void*dma_cpu;
	dma_addr_t dma_addr;
	size_t dma_size;
	uint64_t physical;
	size_t size;
	uint32_t client_id;
	unsigned users;
	unsigned target_count;
	qcom_scm_vmperm target[RMTFS_MAX_PERMS];
	uint64_t ownership;
	char name[32];
	void*ipcbus;
	bool registered;
	bool assignment_active;
	bool ready;
	bool removing;
}qcom_rmtfs_mem;

extern int rmtfs_ipcbus_register(qcom_rmtfs_mem*mem);
extern void rmtfs_ipcbus_unregister(qcom_rmtfs_mem*mem);
extern int rmtfs_service_register(qcom_rmtfs_mem*mem);
extern void rmtfs_service_unregister(qcom_rmtfs_mem*mem);

#endif
