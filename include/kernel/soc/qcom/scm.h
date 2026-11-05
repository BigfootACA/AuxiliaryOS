/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm Secure Channel Manager call interface.
 */

#ifndef _KERNEL_QCOM_SCM_H
#define _KERNEL_QCOM_SCM_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>

typedef struct qcom_tzmem_pool qcom_tzmem_pool;

#define QCOM_SCM_MAX_ARGS 10U
#define QCOM_SCM_MAX_RETS 3U

typedef enum qcom_scm_convention{
	QCOM_SCM_CONVENTION_UNKNOWN,
	QCOM_SCM_CONVENTION_LEGACY,
	QCOM_SCM_CONVENTION_ARM_32,
	QCOM_SCM_CONVENTION_ARM_64,
}qcom_scm_convention;

typedef enum qcom_scm_arg_type{
	QCOM_SCM_VAL,
	QCOM_SCM_RO,
	QCOM_SCM_RW,
	QCOM_SCM_BUFVAL,
}qcom_scm_arg_type;

#define QCOM_SCM_ARGS_IMPL(num,a,b,c,d,e,f,g,h,i,j,...) (\
	(((a)&0x3U)<<4)|(((b)&0x3U)<<6)|(((c)&0x3U)<<8)|\
	(((d)&0x3U)<<10)|(((e)&0x3U)<<12)|(((f)&0x3U)<<14)|\
	(((g)&0x3U)<<16)|(((h)&0x3U)<<18)|(((i)&0x3U)<<20)|\
	(((j)&0x3U)<<22)|((num)&0xfU))
#define QCOM_SCM_ARGS(...) QCOM_SCM_ARGS_IMPL(__VA_ARGS__,0,0,0,0,0,0,0,0,0,0)

typedef struct qcom_scm_desc{
	uint32_t svc;
	uint32_t cmd;
	uint32_t arginfo;
	uint64_t args[QCOM_SCM_MAX_ARGS];
	uint32_t owner;
	bool no_retry;
}qcom_scm_desc;

typedef struct qcom_scm_res{
	uint64_t result[QCOM_SCM_MAX_RETS];
}qcom_scm_res;

typedef struct qcom_scm_vmperm{
	uint32_t vmid;
	uint32_t perm;
}qcom_scm_vmperm;

typedef enum qcom_scm_ice_cipher{
	QCOM_SCM_ICE_CIPHER_AES_128_XTS=0,
	QCOM_SCM_ICE_CIPHER_AES_128_CBC=1,
	QCOM_SCM_ICE_CIPHER_AES_256_XTS=3,
	QCOM_SCM_ICE_CIPHER_AES_256_CBC=4,
}qcom_scm_ice_cipher;

typedef struct qcom_scm_pas_context{
	device*dev;
	device*metadata_dev;
	qcom_tzmem_pool*metadata_pool;
	uint32_t pas_id;
	uint64_t mem_phys;
	size_t mem_size;
	void*metadata;
	uint64_t metadata_dma;
	size_t metadata_size;
	uint64_t metadata_bridge;
	uint64_t firmware_bridge;
	int firmware_bridge_result;
	bool metadata_bridged;
	bool metadata_tzmem;
	bool firmware_bridged;
	bool use_tzmem;
	bool use_shm_bridge;
}qcom_scm_pas_context;

#define QCOM_SCM_VMID_HLOS                    0x03U
#define QCOM_SCM_VMID_SSC_Q6                  0x05U
#define QCOM_SCM_VMID_ADSP_Q6                 0x06U
#define QCOM_SCM_VMID_MSS_MSA                 0x0fU
#define QCOM_SCM_VMID_WLAN                    0x18U
#define QCOM_SCM_VMID_WLAN_CE                 0x19U
#define QCOM_SCM_VMID_CDSP                    0x1eU
#define QCOM_SCM_VMID_SELF_OWNER              UINT32_MAX

#define QCOM_SCM_PERM_EXEC                    0x01U
#define QCOM_SCM_PERM_WRITE                   0x02U
#define QCOM_SCM_PERM_READ                    0x04U
#define QCOM_SCM_PERM_RW \
	(QCOM_SCM_PERM_READ|QCOM_SCM_PERM_WRITE)
#define QCOM_SCM_PERM_RWX \
	(QCOM_SCM_PERM_RW|QCOM_SCM_PERM_EXEC)

#define QCOM_SCM_SMC_FNID(service,command) \
	(((((service)&0xffU)<<8)|((command)&0xffU)))
#define QCOM_SCM_LEGACY_FNID(service,command) \
	((((service)&0x3fU)<<10)|((command)&0x3ffU))

#define QCOM_SCM_SVC_BOOT                    0x01U
#define QCOM_SCM_BOOT_SET_ADDR               0x01U
#define QCOM_SCM_BOOT_SDI_CONFIG             0x09U
#define QCOM_SCM_BOOT_SET_REMOTE_STATE       0x0aU
#define QCOM_SCM_BOOT_SET_DLOAD_MODE         0x10U
#define QCOM_SCM_BOOT_SET_ADDR_MC            0x11U

#define QCOM_SCM_BOOT_MAX_CPUS               4U
#define QCOM_SCM_BOOT_MC_FLAG_COLDBOOT       BIT(1)
#define QCOM_SCM_BOOT_MC_FLAG_WARMBOOT       BIT(2)

#define QCOM_SCM_DLOAD_MASK                  0x30U
#define QCOM_SCM_DLOAD_NODUMP                0U
#define QCOM_SCM_DLOAD_FULLDUMP              1U
#define QCOM_SCM_DLOAD_MINIDUMP              2U
#define QCOM_SCM_DLOAD_BOTHDUMP              3U

#define QCOM_SCM_SVC_PWR                     0x09U
#define QCOM_SCM_PWR_DISABLE_PMIC_ARBITER    0x01U
#define QCOM_SCM_PWR_DEASSERT_PS_HOLD        0x02U

#define QCOM_SCM_SVC_PIL                     0x02U
#define QCOM_SCM_PIL_PAS_INIT_IMAGE          0x01U
#define QCOM_SCM_PIL_PAS_MEM_SETUP           0x02U
#define QCOM_SCM_PIL_PAS_AUTH_AND_RESET      0x05U
#define QCOM_SCM_PIL_PAS_SHUTDOWN            0x06U
#define QCOM_SCM_PIL_PAS_IS_SUPPORTED        0x07U
#define QCOM_SCM_PIL_PAS_MSS_RESET           0x0aU

#define QCOM_SCM_SVC_IO                      0x05U
#define QCOM_SCM_IO_READ                     0x01U
#define QCOM_SCM_IO_WRITE                    0x02U

#define QCOM_SCM_SVC_INFO                    0x06U
#define QCOM_SCM_INFO_IS_CALL_AVAIL          0x01U

#define QCOM_SCM_SVC_MP                      0x0cU
#define QCOM_SCM_MP_RESTORE_SEC_CFG          0x02U
#define QCOM_SCM_MP_IOMMU_SECURE_PTBL_SIZE   0x03U
#define QCOM_SCM_MP_IOMMU_SECURE_PTBL_INIT   0x04U
#define QCOM_SCM_MP_IOMMU_SET_CP_POOL_SIZE   0x05U
#define QCOM_SCM_MP_CP_SMMU_APERTURE_ID      0x1bU
#define QCOM_SCM_MP_SHM_BRIDGE_ENABLE        0x1cU
#define QCOM_SCM_MP_SHM_BRIDGE_DELETE        0x1dU
#define QCOM_SCM_MP_SHM_BRIDGE_CREATE        0x1eU
#define QCOM_SCM_MP_ASSIGN                    0x16U

#define QCOM_SCM_SVC_ES                      0x10U
#define QCOM_SCM_ES_INVALIDATE_ICE_KEY       0x03U
#define QCOM_SCM_ES_CONFIG_SET_ICE_KEY       0x04U
#define QCOM_SCM_ES_CONFIG_SET_ICE_KEY_V2    0x05U
#define QCOM_SCM_ES_CLEAR_ICE_KEY            0x06U
#define QCOM_SCM_ES_DERIVE_SW_SECRET         0x07U
#define QCOM_SCM_ES_GENERATE_ICE_KEY         0x08U
#define QCOM_SCM_ES_PREPARE_ICE_KEY          0x09U
#define QCOM_SCM_ES_IMPORT_ICE_KEY           0x0aU

#define QCOM_SCM_SVC_LMH                     0x13U
#define QCOM_SCM_LMH_LIMIT_PROFILE_CHANGE    0x01U
#define QCOM_SCM_LMH_LIMIT_DCVSH             0x10U

#define QCOM_SCM_SVC_SMMU_PROGRAM            0x15U
#define QCOM_SCM_SMMU_PT_FORMAT              0x01U
#define QCOM_SCM_SMMU_CONFIG_ERRATA1         0x03U
#define QCOM_SCM_SMMU_CONFIG_ERRATA1_ALL     0x02U

#define QCOM_SCM_SVC_WAITQ                   0x24U
#define QCOM_SCM_WAITQ_RESUME                0x02U
#define QCOM_SCM_WAITQ_GET_WQ_CTX            0x03U
#define QCOM_SCM_WAITQ_GET_INFO              0x04U

#define QCOM_SCM_SVC_GPU                     0x28U
#define QCOM_SCM_GPU_INIT_REGS               0x01U
#define QCOM_SCM_GPU_ALWAYS_EN_REQ           BIT(0)
#define QCOM_SCM_GPU_BCL_EN_REQ              BIT(1)
#define QCOM_SCM_GPU_CLX_EN_REQ              BIT(2)
#define QCOM_SCM_GPU_TSENSE_EN_REQ           BIT(3)

#define QCOM_SCM_V2_EBUSY                    (-12)
#define QCOM_SCM_ENOMEM                      (-5)
#define QCOM_SCM_EOPNOTSUPP                  (-4)
#define QCOM_SCM_EINVAL_ADDR                 (-3)
#define QCOM_SCM_EINVAL_ARG                  (-2)
#define QCOM_SCM_ERROR                       (-1)
#define QCOM_SCM_INTERRUPTED                 1
#define QCOM_SCM_WAITQ_SLEEP                 2

/*
 * Public calls return this kernel's positive errno convention. Buffer
 * arguments contain DMA-visible addresses; their cache ownership remains with
 * the caller. Modern calls, including atomic calls, support all ten arguments;
 * extended arguments come from a probe-time TrustZone-shared pool.
 */
extern bool qcom_scm_is_available(void);
extern qcom_scm_convention qcom_scm_get_convention(void);
extern int qcom_scm_call(const qcom_scm_desc*desc,qcom_scm_res*res);
extern int qcom_scm_call_atomic(const qcom_scm_desc*desc,qcom_scm_res*res);
extern bool qcom_scm_is_call_available(uint32_t service,uint32_t command);

extern int qcom_scm_set_remote_state(uint32_t state,uint32_t id);
extern int qcom_scm_set_download_mode(uint32_t mode);
extern int qcom_scm_set_cold_boot_addr(uint64_t entry);
extern int qcom_scm_set_warm_boot_addr(uint64_t entry);
extern int qcom_scm_disable_pmic_arbiter(void);
extern int qcom_scm_deassert_ps_hold(void);
extern int qcom_scm_io_readl(uint64_t address,uint32_t*value);
extern int qcom_scm_io_writel(uint64_t address,uint32_t value);
extern int qcom_scm_pas_context_init(
	qcom_scm_pas_context*context,device*dev,
	uint32_t pas_id,uint64_t mem_phys,size_t mem_size
);
extern void qcom_scm_pas_context_cleanup(qcom_scm_pas_context*context);
extern int qcom_scm_pas_init_image(
	uint32_t pas_id,const void*metadata,size_t size,
	qcom_scm_pas_context*context
);
extern void qcom_scm_pas_metadata_release(qcom_scm_pas_context*context);
extern int qcom_scm_pas_mem_setup(uint32_t pas_id,uint64_t address,uint64_t size);
extern int qcom_scm_pas_auth_and_reset(uint32_t pas_id);
extern int qcom_scm_pas_prepare_and_auth_reset(qcom_scm_pas_context*context);
extern int qcom_scm_pas_shutdown(uint32_t pas_id);
extern bool qcom_scm_pas_supported(uint32_t pas_id);
extern int qcom_scm_assign_mem(
	uint64_t address,size_t size,uint64_t*source,
	const qcom_scm_vmperm*destination,unsigned destination_count
);
extern int qcom_scm_restore_sec_cfg(uint32_t device_id,uint32_t spare);
extern bool qcom_scm_restore_sec_cfg_available(void);
extern int qcom_scm_set_gpu_smmu_aperture(unsigned context_bank);
extern int qcom_scm_gpu_init_regs(uint32_t gpu_req);
extern int qcom_scm_iommu_secure_ptbl_size(uint32_t spare,size_t*size);
extern int qcom_scm_iommu_secure_ptbl_init(
	uint64_t address,uint32_t size,uint32_t spare
);
extern int qcom_scm_iommu_set_cp_pool_size(uint32_t spare,uint32_t size);
extern int qcom_scm_iommu_set_pt_format(
	uint32_t secure_id,uint32_t context,uint32_t format
);
extern int qcom_scm_qsmmu500_wait_safe_toggle(bool enable);
extern bool qcom_scm_ice_available(void);
extern bool qcom_scm_ice_wrapped_available(void);
extern int qcom_scm_ice_set_wrapped_key(uint32_t index,const uint8_t*key,size_t size,bool*retained);
extern int qcom_scm_ice_clear_wrapped_key(uint32_t index);
extern int qcom_scm_ice_invalidate_key(uint32_t index);
extern int qcom_scm_ice_set_key(
	uint32_t index,const uint8_t*key,size_t key_size,
	qcom_scm_ice_cipher cipher,uint32_t data_unit_size
);
extern bool qcom_scm_has_wrapped_key_support(void);
extern int qcom_scm_derive_sw_secret(
	const uint8_t*ephemeral_key,size_t ephemeral_key_size,
	uint8_t*secret,size_t secret_size
);
extern int qcom_scm_generate_ice_key(
	uint8_t*long_term_key,size_t long_term_key_size
);
extern int qcom_scm_prepare_ice_key(
	const uint8_t*long_term_key,size_t long_term_key_size,
	uint8_t*ephemeral_key,size_t ephemeral_key_size
);
extern int qcom_scm_import_ice_key(
	const uint8_t*raw_key,size_t raw_key_size,
	uint8_t*long_term_key,size_t long_term_key_size
);
extern int qcom_scm_lmh_dcvsh(
	uint32_t payload_fn,uint32_t payload_reg,uint32_t payload_val,
	uint64_t limit_node,uint32_t node_id,uint64_t version
);
extern int qcom_scm_lmh_profile_change(uint32_t profile_id);
extern bool qcom_scm_lmh_dcvsh_available(void);
extern int qcom_scm_shm_bridge_enable(void);
extern int qcom_scm_shm_bridge_create(
	uint64_t pfn_and_ns_perm,uint64_t ipfn_and_s_perm,
	uint64_t size_and_flags,uint64_t ns_vmids,uint64_t*handle
);
extern int qcom_scm_shm_bridge_create_region(
	uint64_t address,size_t size,uint64_t*handle
);
extern int qcom_scm_shm_bridge_delete(uint64_t handle);
extern int qcom_scm_qseecom_get_feature_version(
	uint32_t feature,uint64_t*version
);
extern int qcom_scm_qseecom_register_log_buf(uint64_t address,size_t size);

#endif
