/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_REMOTEPROC_QCOM_Q6V5_MSS_H
#define KERNEL_DRIVERS_REMOTEPROC_QCOM_Q6V5_MSS_H

#include<defines.h>
#include"../qcom-ssr.h"
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<elf.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/firmware.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/dma.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>
#include<kernel/power/power_domain.h>
#include<kernel/soc/clock.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include<kernel/soc/qcom/scm.h>
#include<kernel/soc/qcom/pil-info.h>
#include<kernel/soc/qcom/glink.h>
#include<kernel/soc/qcom/smd.h>
#include<platform.h>
#include "../qcom-q6v5.h"

#define MSS_CRASH_REASON_SMEM              421U
#define MSS_PAS_ID                         5U
#define MSS_MAX_PROXY_CLOCKS               4U
#define MSS_MAX_RESET_CLOCKS               4U
#define MSS_MAX_ACTIVE_CLOCKS              8U
#define MSS_MAX_POWER_DOMAINS              3U
#define MSS_MAX_PROXY_SUPPLIES             2U
#define MSS_MAX_FALLBACK_SUPPLIES          2U
#define MSS_MAX_ACTIVE_SUPPLIES            1U
#define MSS_MBA_MAX_SIZE                   SIZE_1MB
#define MSS_MBA_LOG_SIZE                   PAGE_SIZE
#define MSS_LEGACY_B00_OFFSET              0x1000U
#define MSS_START_TIMEOUT_MS               5000U
#define MSS_STOP_TIMEOUT_MS                5000U
#define MSS_PBL_TIMEOUT_MS                 1000U
#define MSS_MBA_TIMEOUT_MS                 5000U
#define MSS_METADATA_TIMEOUT_MS            1000U
#define MSS_AUTH_TIMEOUT_MS                10000U

#define RMB_MBA_IMAGE_REG                  0x00U
#define RMB_PBL_STATUS_REG                 0x04U
#define RMB_MBA_COMMAND_REG                0x08U
#define RMB_MBA_STATUS_REG                 0x0cU
#define RMB_PMI_META_DATA_REG              0x10U
#define RMB_PMI_CODE_START_REG             0x14U
#define RMB_PMI_CODE_LENGTH_REG            0x18U
#define RMB_MBA_MSS_STATUS                 0x40U
#define RMB_MBA_ALT_RESET                  0x44U

#define MSS_RMB_LEGACY_SIZE (RMB_PMI_CODE_LENGTH_REG+sizeof(uint32_t))
#define MSS_RMB_FSM_SIZE (RMB_MBA_MSS_STATUS+sizeof(uint32_t))
#define MSS_RMB_ALT_RESET_SIZE (RMB_MBA_ALT_RESET+sizeof(uint32_t))

#define RMB_PBL_SUCCESS                    0x01
#define RMB_MBA_XPU_UNLOCKED               0x01
#define RMB_MBA_XPU_UNLOCKED_SCRIBBLED     0x02
#define RMB_MBA_META_DATA_AUTH_SUCCESS     0x03
#define RMB_MBA_AUTH_COMPLETE              0x04
#define RMB_CMD_META_DATA_READY            0x01U
#define RMB_CMD_LOAD_READY                 0x02U

#define QDSP6SS_RESET_REG                  0x014U
#define QDSP6SS_GFMUX_CTL_REG              0x020U
#define QDSP6SS_PWR_CTL_REG                0x030U
#define QDSP6V6SS_MEM_PWR_CTL              0x034U
#define QDSP6SS_XO_CBCR                    0x038U
#define QDSP6SS_SLEEP                      0x03cU
#define QDSP6SS_MEM_PWR_CTL                0x0b0U
#define QDSP6V62SS_BHS_STATUS              0x0c4U
#define QDSP6SS_STRAP_ACC                  0x110U
#define QDSP6SS_CORE_CBCR                  0x020U
#define QDSP6SS_BOOT_CORE_START            0x400U
#define QDSP6SS_BOOT_CMD                   0x404U

#define AXI_HALTREQ_REG                    0x00U
#define AXI_HALTACK_REG                    0x04U
#define AXI_IDLE_REG                       0x08U
#define AXI_GATING_VALID_OVERRIDE          BIT(0)
#define AXI_HALT_TIMEOUT_US                100000U

#define QACCEPT_ACCEPT_REG                 0x00U
#define QACCEPT_ACTIVE_REG                 0x04U
#define QACCEPT_DENY_REG                   0x08U
#define QACCEPT_REQ_REG                    0x0cU
#define QACCEPT_TIMEOUT_US                 50U

#define Q6SS_STOP_CORE                     BIT(0)
#define Q6SS_CORE_ARES                     BIT(1)
#define Q6SS_BUS_ARES_ENABLE               BIT(2)
#define Q6SS_CBCR_CLKEN                    BIT(0)
#define Q6SS_CBCR_CLKOFF                   BIT(31)
#define Q6SS_CBCR_TIMEOUT_US               200U
#define Q6SS_CLK_ENABLE                    BIT(1)
#define Q6SS_L2DATA_SLP_NRET_N_0           BIT(0)
#define Q6SS_L2DATA_SLP_NRET_N_1           BIT(1)
#define Q6SS_L2DATA_SLP_NRET_N_2           BIT(2)
#define Q6SS_L2TAG_SLP_NRET_N              BIT(16)
#define Q6SS_ETB_SLP_NRET_N                BIT(17)
#define Q6SS_L2DATA_STBY_N                 BIT(18)
#define Q6SS_SLP_RET_N                     BIT(19)
#define Q6SS_CLAMP_IO                      BIT(20)
#define QDSS_BHS_ON                        BIT(21)
#define QDSS_LDO_BYP                       BIT(22)
#define QDSP6V55_MEM_BITS                  (UINT32_C(0x1ff)<<8)
#define QDSP6V56_CLAMP_WL                  BIT(21)
#define QDSP6V56_CLAMP_QMC_MEM             BIT(22)
#define QDSP6V56_BHS_ON                    BIT(24)
#define QDSP6V56_LDO_BYP                   BIT(25)
#define QDSP6SS_ACC_OVERRIDE_VAL           0x20U
#define QDSP6SS_ACC_OVERRIDE_VAL_9607      0x80800000U
#define QDSP6V55_BHS_EN_REST_ACK           BIT(0)
#define QDSP6_BOOT_FSM_TIMEOUT_US          10000U
#define QDSP6_BHS_CHECK_LOOPS              200U
#define EXTERNAL_BHS_ON                    BIT(0)
#define EXTERNAL_BHS_STATUS                BIT(4)
#define EXTERNAL_BHS_TIMEOUT_US            50U

typedef enum qcom_mss_version{
	MSS_MDM9607,
	MSS_MSM8226,
	MSS_MSM8909,
	MSS_MSM8916,
	MSS_MSM8917,
	MSS_MSM8926,
	MSS_MSM8937,
	MSS_MSM8940,
	MSS_MSM8953,
	MSS_MSM8974,
	MSS_MSM8996,
	MSS_MSM8998,
	MSS_SC7180,
	MSS_SC7280,
	MSS_SDM660,
	MSS_SDM845,
}qcom_mss_version;

typedef struct qcom_mss_supply_desc{
	const char*name;
	int voltage_uv;
	int load_ua;
}qcom_mss_supply_desc;

typedef struct qcom_mss_desc{
	const char*mba_firmware;
	const qcom_mss_supply_desc*proxy_supplies;
	const qcom_mss_supply_desc*fallback_supplies;
	const qcom_mss_supply_desc*active_supplies;
	const char*const*proxy_clocks;
	const char*const*reset_clocks;
	const char*const*active_clocks;
	const char*const*proxy_pds;
	qcom_mss_version version;
	size_t rmb_size;
	bool need_mem_protection;
	bool need_pas_mem_setup;
	bool has_alt_reset;
	bool has_mba_logs;
	bool has_spare_reg;
	bool has_qaccept_regs;
	bool has_ext_bhs_reg;
	bool has_ext_cntl_regs;
	bool has_vq6;
	bool downstream;
}qcom_mss_desc;

typedef struct qcom_mss_supply{
	regulator*reg;
	int voltage_uv;
	int load_ua;
	bool enabled;
}qcom_mss_supply;

typedef struct qcom_mss{
	device*dev;
	const qcom_mss_desc*desc;
	remoteproc rproc;
	qcom_rproc_glink glink;
	qcom_rproc_smd smd;
	qcom_rproc_ssr ssr;
	qcom_q6v5 q6v5;
	uint8_t*qdsp6;
	size_t qdsp6_size;
	uint8_t*rmb;
	size_t rmb_size;
	uint8_t*downstream_halt[3];
	size_t downstream_halt_size[3];
	uint8_t*downstream_restart;
	uint8_t*downstream_pdc_sync;
	uint8_t*downstream_alt_reset;
	regmap*halt_map;
	regmap*conn_map;
	uint32_t halt_q6;
	uint32_t halt_modem;
	uint32_t halt_nc;
	uint32_t halt_vq6;
	uint32_t qaccept_mdm;
	uint32_t qaccept_cx;
	uint32_t qaccept_axi;
	uint32_t conn_box;
	uint32_t ext_bhs;
	uint32_t axim1_clk_off;
	uint32_t crypto_clk_off;
	uint32_t force_clk_on;
	uint32_t rscc_disable;
	uint32_t downstream_pdc_offset;
	reset_control*mss_restart;
	reset_control*pdc_reset;
	clk*proxy_clks[MSS_MAX_PROXY_CLOCKS];
	clk*reset_clks[MSS_MAX_RESET_CLOCKS];
	clk*active_clks[MSS_MAX_ACTIVE_CLOCKS];
	unsigned proxy_clk_count;
	unsigned reset_clk_count;
	unsigned active_clk_count;
	unsigned proxy_clks_enabled;
	unsigned reset_clks_enabled;
	unsigned active_clks_enabled;
	power_domain_handle*proxy_pds[MSS_MAX_POWER_DOMAINS];
	unsigned proxy_pd_count;
	unsigned proxy_pds_enabled;
	qcom_mss_supply proxy_supplies[MSS_MAX_PROXY_SUPPLIES];
	qcom_mss_supply fallback_supplies[MSS_MAX_FALLBACK_SUPPLIES];
	qcom_mss_supply active_supplies[MSS_MAX_ACTIVE_SUPPLIES];
	unsigned proxy_supply_count;
	unsigned fallback_supply_count;
	unsigned active_supply_count;
	char*mba_firmware_override;
	char*modem_firmware_override;
	const char*mba_firmware;
	const char*modem_firmware;
	void*mba_region;
	void*mpss_region;
	void*mdata_region;
	uint64_t mba_phys;
	uint64_t mpss_phys;
	uint64_t mpss_reloc;
	uint64_t mdata_phys;
	size_t mba_size;
	size_t mpss_size;
	size_t mdata_size;
	void*metadata_dma_buffer;
	dma_addr_t metadata_dma;
	size_t metadata_dma_size;
	uint64_t metadata_assigned_phys;
	size_t metadata_assigned_size;
	uint64_t metadata_perm;
	uint64_t mba_perm;
	uint64_t mpss_perm;
	size_t dp_size;
	bool use_fallback_supplies;
	bool ext_bhs_on;
	bool reset_released;
	bool mba_loaded;
	bool mba_booted;
	bool dump_ready;
	bool modem_authenticated;
	bool q6_initialized;
	bool rproc_registered;
}qcom_mss;

typedef struct qcom_mss_load_progress{
	qcom_mss*mss;
	qcom_mdt_info info;
	uint64_t loaded;
	bool command_sent;
}qcom_mss_load_progress;

extern int mss_validate_mmio(qcom_mss*mss);
extern device_mem*mss_named_resource(device*dev,const char*name,unsigned fallback);
extern uint32_t mss_qdsp_read(qcom_mss*mss,uint32_t offset);
extern void mss_qdsp_write(qcom_mss*mss,uint32_t offset,uint32_t value);
extern uint32_t mss_rmb_read(qcom_mss*mss,uint32_t offset);
extern void mss_rmb_write(qcom_mss*mss,uint32_t offset,uint32_t value);
extern int mss_poll_mmio_clear(qcom_mss*mss,uint32_t offset,uint32_t mask,uint64_t timeout_us);
extern int mss_poll_rmb_set(qcom_mss*mss,uint32_t offset,uint32_t mask,uint64_t timeout_us);
extern int mss_poll_regmap(regmap*map,uint32_t offset,uint32_t mask,bool set,uint64_t interval_us,uint64_t timeout_us);
extern int mss_rmb_wait(qcom_mss*mss,int expected,uint64_t timeout_ms);
extern int mss_pbl_wait(qcom_mss*mss,uint64_t timeout_ms);
extern int mss_init_clocks(qcom_mss*mss,clk**clocks,unsigned capacity,const char*const*names,unsigned*count);
extern int mss_enable_clocks(clk**clocks,unsigned count,unsigned*enabled);
extern void mss_disable_clocks(clk**clocks,unsigned*enabled);
extern void mss_put_clocks(clk**clocks,unsigned*count,unsigned*enabled);
extern int mss_init_supplies(qcom_mss*mss,qcom_mss_supply*supplies,unsigned capacity,const qcom_mss_supply_desc*descs,unsigned*count);
extern int mss_disable_supplies(qcom_mss_supply*supplies,unsigned count);
extern int mss_enable_supplies(qcom_mss_supply*supplies,unsigned count);
extern void mss_put_supplies(qcom_mss_supply*supplies,unsigned*count);
extern int mss_init_power_domains(qcom_mss*mss);
extern int mss_enable_power_domains(qcom_mss*mss);
extern int mss_disable_power_domains(qcom_mss*mss);
extern void mss_put_power_domains(qcom_mss*mss);
extern int mss_init_memory_regions(qcom_mss*mss);
extern int mss_map_memory_regions(qcom_mss*mss);
extern void mss_unmap_memory_regions(qcom_mss*mss);
extern int mss_init_registers(qcom_mss*mss);
extern int mss_init_resets(qcom_mss*mss);
extern int mss_xfer_ownership(qcom_mss*mss,uint64_t*current,bool local,bool remote,uint64_t physical,size_t size);
extern int mss_enable_external_bhs(qcom_mss*mss);
extern int mss_disable_external_bhs(qcom_mss*mss);
extern int mss_enable_qchannel(qcom_mss*mss,uint32_t offset);
extern int mss_disable_qchannel(qcom_mss*mss,uint32_t offset);
extern int mss_halt_axi(qcom_mss*mss,uint32_t offset);
extern int mss_disable_proxy_resources(qcom_mss*mss);
extern void mss_handover(qcom_q6v5*q6);
extern int mss_reset_assert(qcom_mss*mss);
extern int mss_reset_deassert(qcom_mss*mss);
extern int mss_boot_fsm(qcom_mss*mss);
extern int mss_cleanup_metadata(qcom_mss*mss);
extern int mss_shutdown(qcom_mss*mss);
extern int mss_dump_read(remoteproc*rproc,uint64_t address,void*out,size_t size);
extern int mss_coredump(remoteproc*rproc);
extern const remoteproc_ops mss_ops;

#endif
