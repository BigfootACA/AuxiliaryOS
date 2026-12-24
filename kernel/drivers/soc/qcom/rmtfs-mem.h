/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _QCOM_RMTFS_MEM_H
#define _QCOM_RMTFS_MEM_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-handoff.h>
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
	int(*assign)(uint64_t address,size_t size,uint64_t*source,const qcom_scm_vmperm*destination,unsigned count);
	device_handoff_participant handoff;
	char name[32];
	void*ipcbus;
	/* The modem on this node was told the address and has not gone offline since. */
	uint32_t lent_node;
	bool lent;
	bool registered;
	bool assignment_active;
	bool ready;
	bool removing;
}qcom_rmtfs_mem;

/* Only for a buffer from the DMA allocator; a carveout stays with the remote. */
extern int rmtfs_handoff_register(qcom_rmtfs_mem*mem);
extern int rmtfs_handoff_unregister(qcom_rmtfs_mem*mem);
extern int rmtfs_ipcbus_register(qcom_rmtfs_mem*mem);
extern void rmtfs_ipcbus_unregister(qcom_rmtfs_mem*mem);
/* One node at a time has the buffer. Both run under the service lock. */
extern bool rmtfs_lend(qcom_rmtfs_mem*mem,uint32_t node);
extern void rmtfs_lend_end(qcom_rmtfs_mem*mem,uint32_t node);
/* Stop giving out the address, or EBUSY while a running modem may still use it. */
extern int rmtfs_service_hold(qcom_rmtfs_mem*mem);
extern int rmtfs_service_register(qcom_rmtfs_mem*mem);
extern void rmtfs_service_unregister(qcom_rmtfs_mem*mem);

#endif
