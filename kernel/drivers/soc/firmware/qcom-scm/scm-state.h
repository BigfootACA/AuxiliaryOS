/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_STATE_H
#define _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_STATE_H

#include<defines.h>
#include<kernel/soc/dma-handoff.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/reboot.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/qcom/tzmem.h>
#include"qcom-scm-call.h"

#define QCOM_SCM_EXT_SLOT_SIZE             64U
#define QCOM_SCM_EXT_SLOT_COUNT            MIN(PAGE_SIZE/QCOM_SCM_EXT_SLOT_SIZE,64U)
#define QCOM_SCM_SHM_SELF_OWNER            BIT(1)
#define QCOM_SCM_SHM_SELF_OWNER_PERM_SHIFT 2U
#define QCOM_SCM_SHM_NUM_VM_SHIFT          9U

typedef enum qcom_scm_dload_source{
	QCOM_SCM_DLOAD_DEFAULT,
	QCOM_SCM_DLOAD_EXPLICIT,
	QCOM_SCM_DLOAD_INVALID,
}qcom_scm_dload_source;

typedef struct qcom_scm_state{
	device*dev;
	clk*clocks[3];
	icc_path*path;
	qcom_scm_convention convention;
	completion*waitq;
	completion idle;
	spinlock ext_lock;
	spinlock tzmem_lock;
	mutex bw_lock;
	void*ext_pool;
	dma_addr_t ext_pool_dma;
	/* Firmware reads call buffers only during the synchronous SMC. */
	device_dma_handoff handoff;
	qcom_tzmem_pool*tzmem_pool;
	uint64_t ext_slots;
	unsigned waitq_count;
	unsigned waitq_irq;
	/* Callers sleeping until TZ wakes their wait queue. */
	unsigned waitq_waiters;
	unsigned active_calls;
	unsigned bw_users;
	unsigned tzmem_external_pools;
	uint32_t shm_bridge_vmid;
	uint64_t dload_address;
	int dload_dt_error;
	qcom_scm_dload_source dload_source;
	uint32_t dload_requested;
	uint32_t dload_panic_mode;
	bool dload_sdi_disable;
	reset_controller reset;
	bool ready;
	bool removing;
	bool irq_registered;
	bool irq_mapping_owned;
	bool shm_bridge_enabled;
	bool reset_registered;
	bool reboot_registered;
	bool panic_registered;
	bool dload_service_available;
	/* Who kept a TZ context SCM state must outlive (none: NULL). */
	const char*handoff_retained;
}qcom_scm_state;

extern qcom_scm_state*qcom_scm_state_get(bool require_ready);
extern qcom_scm_state*qcom_scm_state_acquire(bool require_ready);
extern void qcom_scm_state_release(qcom_scm_state*scm);
extern int qcom_scm_state_publish(qcom_scm_state*scm);
extern void qcom_scm_state_unpublish(qcom_scm_state*scm);
extern void qcom_scm_state_set_ready(qcom_scm_state*scm,bool ready);
extern void qcom_scm_state_quiesce(qcom_scm_state*scm);
extern void qcom_scm_state_resume(qcom_scm_state*scm);
/* Close SCM to new callers for the handoff: EBUSY while a call sleeps on a TZ
 * wait queue, EAGAIN while another holder still uses SCM. */
extern int qcom_scm_state_close_for_handoff(qcom_scm_state*scm);
/* A context TZ may still reference: the handoff keeps SCM state for it. */
extern void qcom_scm_handoff_retain(qcom_scm_state*scm,const char*owner);
/* qcom_scm.handoff_release=1: return the SHM bridges and wait-queue IRQ. */
extern int qcom_scm_handoff_release_state(qcom_scm_state*scm);
extern bool qcom_scm_handoff_release_enabled(void);

extern int qcom_scm_call_state(qcom_scm_state*scm,const qcom_scm_desc*desc,qcom_scm_res*res,bool atomic,bool clocks);
extern int qcom_scm_call_state_with_transport(
	qcom_scm_state*scm,const qcom_scm_desc*desc,qcom_scm_res*res,
	bool atomic,bool clocks,const qcom_scm_test_transport*transport
);
extern int qcom_scm_set_download_mode_state(qcom_scm_state*scm,uint32_t mode);
extern int qcom_scm_set_download_mode_state_with_transport(
	qcom_scm_state*scm,uint32_t mode,const qcom_scm_test_transport*transport,
	uint32_t*bits
);
extern int qcom_scm_set_boot_addr_state_with_transport(
	qcom_scm_state*scm,uint64_t entry,uint32_t cpu_mask,uint32_t flags,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_parse_download_mode(const char*value,uint32_t*mode);
extern qcom_scm_dload_source qcom_scm_select_download_mode(
	const char*cmdline,uint32_t*mode
);
extern uint32_t qcom_scm_apply_download_policy(qcom_scm_state*scm,const char*cmdline);
extern void qcom_scm_probe_download_mode(
	qcom_scm_state*scm,const char*cmdline,const qcom_scm_test_transport*transport
);
extern void qcom_scm_panic_state(qcom_scm_state*scm,const qcom_scm_test_transport*transport);
extern void qcom_scm_panic(void*data,unsigned event);
extern void qcom_scm_shutdown_state(qcom_scm_state*scm,const qcom_scm_test_transport*transport);
extern int qcom_scm_call_atomic_early(const qcom_scm_desc*desc,qcom_scm_res*res);
extern int qcom_scm_result_status(uint64_t result);
extern int qcom_scm_probe_convention(qcom_scm_state*scm);
extern int qcom_scm_probe_convention_with_transport(
	qcom_scm_state*scm,const qcom_scm_test_transport*transport
);
extern bool qcom_scm_is_call_available_state(qcom_scm_state*scm,uint32_t service,uint32_t command);
extern bool qcom_scm_is_call_available_state_with_transport(
	qcom_scm_state*scm,uint32_t service,uint32_t command,
	const qcom_scm_test_transport*transport
);

extern int qcom_scm_setup_waitq(qcom_scm_state*scm);
extern int qcom_scm_wait_for_wq_completion_state(qcom_scm_state*scm,uint32_t wq_ctx);
extern int qcom_scm_release_waitq(qcom_scm_state*scm);
extern int qcom_scm_get_clocks(qcom_scm_state*scm);
extern void qcom_scm_put_clocks(qcom_scm_state*scm);
extern int qcom_scm_find_dload_address(qcom_scm_state*scm);
extern int qcom_scm_disable_sdi(void);
extern int qcom_scm_disable_sdi_state_with_transport(qcom_scm_state*scm,const qcom_scm_test_transport*transport);
extern int qcom_scm_power_call_state_with_transport(qcom_scm_state*scm,uint32_t command,const qcom_scm_test_transport*transport);
extern int qcom_scm_disable_pmic_arbiter(void);
extern int qcom_scm_deassert_ps_hold(void);
extern void qcom_scm_reboot(kern_reboot_notify_data*data);
extern int qcom_scm_early_attach_with(device*dev,const qcom_scm_test_transport*transport);
extern qcom_scm_state*qcom_scm_early_state(void);
extern void qcom_scm_early_release(void);

extern int qcom_scm_pas_auth_and_reset_state(qcom_scm_state*scm,uint32_t pas_id);
extern int qcom_scm_assign_mem_state_with_transport(
	qcom_scm_state*scm,uint64_t address,size_t size,uint64_t*source,
	const qcom_scm_vmperm*destination,unsigned destination_count,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_mem_protect_video_var_state_with_transport(
	qcom_scm_state*scm,uint32_t cp_start,uint32_t cp_size,uint32_t nonpixel_start,uint32_t nonpixel_size,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_derive_sw_secret_state_with_transport(
	qcom_scm_state*scm,
	const uint8_t*input,size_t input_size,uint8_t*output,size_t output_size,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_pas_init_image_state_with_transport(
	qcom_scm_state*scm,uint32_t pas_id,const void*metadata,size_t size,
	qcom_scm_pas_context*context,const qcom_scm_test_transport*transport
);
extern int qcom_scm_pas_metadata_release_state_with_transport(
	qcom_scm_pas_context*context,qcom_scm_state*scm,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_pas_prepare_and_auth_reset_state_with_transport(
	qcom_scm_state*scm,qcom_scm_pas_context*context,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_shm_bridge_create_state(
	qcom_scm_state*scm,uint64_t pfn_and_ns_perm,uint64_t ipfn_and_s_perm,
	uint64_t size_and_flags,uint64_t ns_vmids,uint64_t*handle
);
extern int qcom_scm_shm_bridge_create_state_with_transport(
	qcom_scm_state*scm,uint64_t pfn_and_ns_perm,uint64_t ipfn_and_s_perm,
	uint64_t size_and_flags,uint64_t ns_vmids,uint64_t*handle,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_shm_bridge_create_region_state(
	qcom_scm_state*scm,uint64_t address,size_t size,uint64_t*handle,
	bool*shared
);
extern int qcom_scm_shm_bridge_delete_state(qcom_scm_state*scm,uint64_t handle);
extern int qcom_scm_shm_bridge_delete_state_with_transport(
	qcom_scm_state*scm,uint64_t handle,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_shm_bridge_encode(
	uint64_t address,size_t size,uint32_t vmid,uint64_t*pfn_and_ns_perm,
	uint64_t*ipfn_and_s_perm,uint64_t*size_and_flags,uint64_t*ns_vmids
);
extern bool qcom_scm_shm_bridge_blacklisted_tree(fdt tree);
extern int qcom_scm_shm_bridge_enable_result(bool available,int call_error,uint64_t result);
extern int qcom_scm_setup_ext_pool(qcom_scm_state*scm);
extern int qcom_scm_release_ext_pool(qcom_scm_state*scm);

#endif
