/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_PCI_QCOM_DW_PCIE_H
#define KERNEL_DRIVERS_PCI_QCOM_DW_PCIE_H

#define TAG "qcom-dw-pcie"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<kernel/soc/dma-handoff.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/connections/gpio.h>
#include<kernel/soc/interconnect.h>
#include<kernel/pci/pci.h>
#include<kernel/pci/pwrctrl.h>
#include<kernel/soc/phy.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define QCOM_PCIE_MAX_CLOCKS 13U
#define QCOM_PCIE_MAX_RESETS 12U
#define QCOM_PCIE_MAX_SUPPLIES 5U
#define QCOM_PCIE_MAX_PORTS 16U
#define QCOM_PCIE_MAX_PERST 32U
#define QCOM_PCIE_MAX_CONSUMERS 32U
#define QCOM_PCIE_MAX_MSI_BANKS 8U
#define QCOM_PCIE_MSI_PER_BANK 32U
#define QCOM_PCIE_MAX_GICM_MSI 32U
#define QCOM_PCIE_MAX_ATU_REGIONS 256U
#define QCOM_PCIE_DOWNSTREAM_SID_ENTRIES 16U
#define QCOM_PCIE_NO_PROBE_ENUMERATION BIT(0)
#define QCOM_PCIE_NO_WAKE_ENUMERATION BIT(1)
#define QCOM_PCIE_BOOT_OPTION_MASK (QCOM_PCIE_NO_PROBE_ENUMERATION|QCOM_PCIE_NO_WAKE_ENUMERATION)

#define PARF_SYS_CTRL 0x000U
#define PARF_PM_CTRL 0x020U
#define PARF_VERSION 0x170U
#define PARF_CFG_BITS_3 0x2c4U
#define PARF_PCS_DEEMPH 0x034U
#define PARF_PCS_SWING 0x038U
#define PARF_PHY_CTRL 0x040U
#define PARF_PHY_REFCLK 0x04cU
#define PARF_CONFIG_BITS 0x050U
#define PARF_DBI_BASE_ADDR 0x168U
#define PARF_SLV_ADDR_SPACE_SIZE 0x16cU
#define PARF_MHI_CLOCK_RESET_CTRL 0x174U
#define PARF_AXI_MSTR_WR_ADDR_HALT 0x178U
#define PARF_AXI_MSTR_WR_ADDR_HALT_V2 0x1a8U
#define PARF_Q2A_FLUSH 0x1acU
#define PARF_LTSSM 0x1b0U
#define PARF_SID_OFFSET 0x234U
#define PARF_BDF_TRANSLATE_CFG 0x24cU
#define PARF_BDF_TRANSLATE_N 0x250U
#define PARF_BDF_TO_SID_TABLE_N 0x2000U
#define PARF_BDF_TO_SID_CFG 0x2c00U
#define PARF_DBI_BASE_ADDR_V2 0x350U
#define PARF_DBI_BASE_ADDR_V2_HI 0x354U
#define PARF_SLV_ADDR_SPACE_SIZE_V2 0x358U
#define PARF_SLV_ADDR_SPACE_SIZE_V2_HI 0x35cU
#define PARF_BLOCK_SLV_AXI_WR_BASE 0x360U
#define PARF_BLOCK_SLV_AXI_WR_BASE_HI 0x364U
#define PARF_BLOCK_SLV_AXI_WR_LIMIT 0x368U
#define PARF_BLOCK_SLV_AXI_WR_LIMIT_HI 0x36cU
#define PARF_BLOCK_SLV_AXI_RD_BASE 0x370U
#define PARF_BLOCK_SLV_AXI_RD_BASE_HI 0x374U
#define PARF_BLOCK_SLV_AXI_RD_LIMIT 0x378U
#define PARF_BLOCK_SLV_AXI_RD_LIMIT_HI 0x37cU
#define PARF_ECAM_BASE 0x380U
#define PARF_ECAM_BASE_HI 0x384U
#define PARF_BLOCK_SLV_AXI_WR_BASE_2 0x398U
#define PARF_BLOCK_SLV_AXI_WR_BASE_2_HI 0x39cU
#define PARF_BLOCK_SLV_AXI_WR_LIMIT_2 0x3a0U
#define PARF_BLOCK_SLV_AXI_WR_LIMIT_2_HI 0x3a4U
#define PARF_BLOCK_SLV_AXI_RD_BASE_2 0x3a8U
#define PARF_BLOCK_SLV_AXI_RD_BASE_2_HI 0x3acU
#define PARF_BLOCK_SLV_AXI_RD_LIMIT_2 0x3b0U
#define PARF_BLOCK_SLV_AXI_RD_LIMIT_2_HI 0x3b4U
#define PARF_SLAVE_AXI_ERROR_REPORT 0x3c4U
#define PARF_NO_SNOOP_OVERRIDE 0x3d4U
#define PARF_ATU_BASE_ADDR 0x634U
#define PARF_ATU_BASE_ADDR_HI 0x638U
#define PARF_DMA_BASE_ADDR 0x64cU
#define PARF_DMA_BASE_ADDR_HI 0x650U
#define PARF_DEVICE_TYPE 0x1000U

#define ELBI_SYS_CTRL 0x004U
#define ELBI_SYS_STTS 0x008U
#define AXI_MSTR_RESP_COMP_CTRL0 0x818U
#define AXI_MSTR_RESP_COMP_CTRL1 0x81cU

#define ECAM_BLOCKER_EN_RANGE2 BIT(30)
#define MAC_PHY_POWERDOWN_IN_P2_D_MUX_EN BIT(29)
#define ECAM_BLOCKER_EN BIT(26)
#define AXI_SLAVE_ERROR_CRS_BRESP_EN BIT(14)
#define MST_WAKEUP_EN BIT(13)
#define SLV_WAKEUP_EN BIT(12)
#define MSTR_ACLK_CGC_DIS BIT(10)
#define SLV_ACLK_CGC_DIS BIT(9)
#define CORE_CLK_CGC_DIS BIT(6)
#define AUX_PWR_DET BIT(4)
#define L23_CLK_RMV_DIS BIT(2)
#define L1_CLK_RMV_DIS BIT(1)
#define REQ_NOT_ENTR_L1 BIT(5)
#define PHY_TEST_PWR_DOWN BIT(0)
#define PHY_REFCLK_SSP_EN BIT(16)
#define PHY_REFCLK_USE_PAD BIT(12)
#define PHY_CTRL_TX0_TERM_MASK (0x1fU<<16)
#define AHB_CLK_EN BIT(0)
#define MSTR_AXI_CLK_EN BIT(1)
#define MHI_BYPASS BIT(4)
#define AXI_MSTR_HALT_EN BIT(31)
#define PARF_LTSSM_EN BIT(8)
#define WR_NO_SNOOP_OVERRIDE_EN BIT(1)
#define RD_NO_SNOOP_OVERRIDE_EN BIT(3)
#define DEVICE_TYPE_RC 0x4U
#define BDF_TO_SID_BYPASS BIT(0)
#define ELBI_SYS_CTRL_LT_ENABLE BIT(0)
#define SLV_ADDR_SPACE_SZ 0x80000000U
/* The ECAM layout Qualcomm's boot firmware uses: a 2 TiB slave space, the eDMA
 * block moved out of it, and ECAM then iATU at the start of the 64-bit window. */
#define ECAM_SLV_ADDR_SPACE_SZ_HI 0x200U
#define ECAM_DMA_BASE_NONE UINT32_MAX
#define ECAM_WINDOW_ALIGN 0x10000000ULL
#define ECAM_WINDOW_RESERVED 0x20000000ULL
#define ECAM_BUS_SIZE 0x100000ULL
#define ECAM_DEVICE_SIZE 0x8000ULL
#define ECAM_FUNCTION_SIZE 0x1000ULL
#define DOWNSTREAM_SLV_ADDR_SPACE_SZ 0x01000000U
#define DOWNSTREAM_SYS_CTRL 0x365eU
#define DOWNSTREAM_PHY_READY BIT(6)

#define PCIE_PORT_AFR 0x70cU
#define PCIE_PORT_LINK_CONTROL 0x710U
#define PCIE_LANE_SKEW 0x714U
#define PCIE_PORT_DEBUG0 0x728U
#define PCIE_LTSSM_STATE_MASK 0x3fU
#define PCIE_PORT_DLL_LINK_EN BIT(5)
#define PCIE_PORT_FAST_LINK_MODE BIT(7)
#define PCIE_PORT_LINK_MODE_MASK (0x3fU<<16)
#define PCIE_LINK_WIDTH_SPEED_CONTROL 0x80cU
#define PCIE_LINK_WIDTH_MASK (0x1fU<<8)
#define PCIE_SPEED_CHANGE BIT(17)
#define PCIE_MSI_ADDR_LO 0x820U
#define PCIE_MSI_ADDR_HI 0x824U
#define PCIE_MSI_INTR_ENABLE(bank) (0x828U+(bank)*12U)
#define PCIE_MSI_INTR_MASK(bank) (0x82cU+(bank)*12U)
#define PCIE_MSI_INTR_STATUS(bank) (0x830U+(bank)*12U)
#define PCIE_AMBA_ERROR_RESPONSE_DEFAULT 0x8d0U
#define PCIE_AMBA_ERROR_RESPONSE_CRS_MASK (3U<<3)
/* The CRS response the boot firmware selects. */
#define PCIE_AMBA_ERROR_RESPONSE_CRS_FIRMWARE (2U<<3)
#define PCIE_MISC_CONTROL_1 0x8bcU
#define PCIE_DBI_RO_WR_EN BIT(0)
#define PCIE_VERSION_NUMBER 0x8f8U
#define GEN3_RELATED_OFF 0x890U
#define GEN3_RXEQ_RGRDLESS_RXTS BIT(13)
#define GEN3_ZRXDC_NONCOMPL BIT(0)
#define PCIE_GEN3_EQ_CONTROL 0x8a8U
#define PCIE_GEN3_EQ_FB_MODE_DIR_CHANGE 0x8acU
#define PCIE_GEN3_MISC_CONTROL 0x8bcU
#define PCIE_GEN3_SPCIE_CAP 0x154U
#define PCIE_AUX_CLK_FREQ_REG 0xb40U
#define PCIE_DEVICE_CONTROL_STATUS 0x078U

#define PCIE_ATU_VIEWPORT 0x900U
#define PCIE_ATU_VIEWPORT_BASE 0x904U
#define PCIE_ATU_UNROLL_OFFSET 0x300000U
#define PCIE_ATU_UNROLL_STRIDE 0x200U
#define PCIE_ATU_REGION_CTRL1 0x000U
#define PCIE_ATU_REGION_CTRL2 0x004U
#define PCIE_ATU_LOWER_BASE 0x008U
#define PCIE_ATU_UPPER_BASE 0x00cU
#define PCIE_ATU_LIMIT 0x010U
#define PCIE_ATU_LOWER_TARGET 0x014U
#define PCIE_ATU_UPPER_TARGET 0x018U
#define PCIE_ATU_UPPER_LIMIT 0x020U
#define PCIE_ATU_INCREASE_REGION_SIZE BIT(13)
#define PCIE_ATU_CFG_SHIFT_MODE BIT(28)
#define PCIE_ATU_ENABLE BIT(31)
#define PCIE_ATU_TYPE_MEM 0U
#define PCIE_ATU_TYPE_IO 2U
#define PCIE_ATU_TYPE_CFG0 4U
#define PCIE_ATU_TYPE_CFG1 5U
#define DW_PCIE_VER_460A 0x3436302aU

#define PCI_COMMAND_SERR BIT(8)
#define PCI_EXP_LNKCAP_SLS 0x0000000fU
#define PCI_EXP_LNKCAP_MLW 0x000003f0U
#define PCI_EXP_LNKCAP_ASPMS 0x00000c00U
#define PCI_EXP_LNKCAP_ASPM_L0S BIT(10)
#define PCI_EXP_LNKSTA_CLS 0x000fU
#define PCI_EXP_LNKSTA_NLW 0x03f0U
#define PCI_EXP_LNKSTA_NLW_SHIFT 4U
#define PCI_EXP_SLTCAP 0x14U
#define PCI_EXP_SLTCAP_NCCS 0x00040000U
#define PCI_EXP_DEVCTL2 0x28U
#define PCI_EXP_DEVCTL2_COMP_TMOUT_DIS 0x0010U
#define PCI_EXP_LNKCTL2 0x30U

#define QCOM_SYS_CTRL_COMMON (MST_WAKEUP_EN|SLV_WAKEUP_EN|MSTR_ACLK_CGC_DIS|SLV_ACLK_CGC_DIS|CORE_CLK_CGC_DIS|AUX_PWR_DET|L23_CLK_RMV_DIS|L1_CLK_RMV_DIS)

typedef enum qcom_pcie_ip{
	QCOM_PCIE_1_0_0,
	QCOM_PCIE_1_9_0,
	QCOM_PCIE_1_21_0,
	QCOM_PCIE_1_34_0,
	QCOM_PCIE_2_1_0,
	QCOM_PCIE_2_3_2,
	QCOM_PCIE_2_3_3,
	QCOM_PCIE_2_4_0,
	QCOM_PCIE_2_7_0,
	QCOM_PCIE_2_9_0,
	QCOM_PCIE_FIRMWARE,
}qcom_pcie_ip;

typedef struct qcom_pcie_cfg{
	qcom_pcie_ip ip;
	bool no_l0s;
	bool override_no_snoop;
	bool config_sid;
	bool firmware_managed;
	bool downstream_binding;
	/* Builds the boot firmware's ECAM layout so the next OS can enumerate. */
	bool ecam_window;
}qcom_pcie_cfg;

typedef struct qcom_pcie qcom_pcie;

struct qcom_pcie_link_ops{
	int(*prepare)(qcom_pcie*pcie);
	bool(*ready)(qcom_pcie*pcie);
	int(*publish)(qcom_pcie*pcie);
	int(*release)(qcom_pcie*pcie);
	void(*diagnose)(qcom_pcie*pcie);
	int(*reacquire)(qcom_pcie*pcie);
};

struct qcom_pcie_recovery{
	delayed_work work;
	workqueue*queue;
	reset_control*link_down;
	spinlock lock;
	unsigned irq;
	unsigned events;
	bool enabled,stopping,pending,registered;
};

struct qcom_pcie_deferred{
	delayed_work work;
	workqueue*queue;
	const struct qcom_pcie_link_ops*ops;
	void(*retry_test)(qcom_pcie*pcie);
	spinlock lock;
	task*running;
	uint64_t started;
	unsigned timeout_ms;
	int error;
	bool enabled,prepared,stopping,timed_out,completed,refresh,defer_reported,wait_boot;
};

typedef struct qcom_pcie_port{
	phy*lane;
	unsigned lanes;
	bool initialized;
	bool powered;
}qcom_pcie_port;

typedef struct qcom_pcie_msi_parent{
	qcom_pcie*pcie;
	unsigned bank;
	unsigned irq;
	irq_type type;
	bool registered;
}qcom_pcie_msi_parent;

struct qcom_pcie{
	device*dev;
	const qcom_pcie_cfg*cfg;
	pci_host_bridge host;
	pci_pwrctrl_group *power_group;
	device_mem*parf_res;
	device_mem*phy_res;
	device_mem*dbi_res;
	device_mem*elbi_res;
	device_mem*atu_res;
	device_mem*config_res;
	device_mem*mhi_res;
	uint8_t*parf;
	uint8_t*phy;
	uint8_t*dbi;
	uint8_t*elbi;
	uint8_t*atu;
	uint8_t*config;
	uint8_t*mhi;
	size_t parf_size;
	size_t phy_size;
	size_t dbi_size;
	size_t elbi_size;
	size_t atu_size;
	size_t config_size;
	size_t mhi_size;
	/* Physical DBI and iATU bases written to PARF. */
	uint64_t dbi_phys;
	uint64_t atu_phys;
	/* The ECAM layout's own mappings; zero when the device tree's are used. */
	uintn_t ecam_mapping;
	uintn_t atu_mapping;
	clk*clocks[QCOM_PCIE_MAX_CLOCKS];
	uint64_t clock_rates[QCOM_PCIE_MAX_CLOCKS];
	reset_control*resets[QCOM_PCIE_MAX_RESETS];
	regulator*supplies[QCOM_PCIE_MAX_SUPPLIES];
	icc_path*icc_mem;
	icc_path*icc_cpu;
	const char*supply_names[QCOM_PCIE_MAX_SUPPLIES];
	bool clock_enabled[QCOM_PCIE_MAX_CLOCKS];
	bool reset_asserted[QCOM_PCIE_MAX_RESETS];
	bool reset_touched[QCOM_PCIE_MAX_RESETS];
	bool supply_enabled[QCOM_PCIE_MAX_SUPPLIES];
	unsigned clock_count;
	unsigned pipe_clock_index;
	unsigned reset_count;
	unsigned supply_count;
	qcom_pcie_port ports[QCOM_PCIE_MAX_PORTS];
	unsigned port_count;
	gpio_desc*perst[QCOM_PCIE_MAX_PERST];
	bool perst_legacy_active_low[QCOM_PCIE_MAX_PERST];
	unsigned perst_count;
	device consumers[QCOM_PCIE_MAX_CONSUMERS];
	unsigned consumer_count;
	spinlock config_lock;
	spinlock irq_lock;
	spinlock msi_lock;
	irq_chip msi_chip;
	irq_domain*msi_domain;
	qcom_pcie_msi_parent msi_parent[QCOM_PCIE_MAX_MSI_BANKS];
	unsigned gicm_irqs[QCOM_PCIE_MAX_GICM_MSI];
	irq_type gicm_types[QCOM_PCIE_MAX_GICM_MSI];
	uint32_t msi_used[QCOM_PCIE_MAX_MSI_BANKS];
	uint32_t msi_mask[QCOM_PCIE_MAX_MSI_BANKS];
	unsigned msi_bank_count;
	unsigned msi_vector_count;
	uint64_t msi_gicm_address;
	uint32_t msi_gicm_base;
	void*msi_doorbell;
	/* Endpoints write the doorbell; the PCI participant stops them. */
	device_dma_handoff handoff;
	dma_addr_t msi_doorbell_dma;
	bool msi_controller_registered;
	bool msi_gicm;
	const struct pci_window*shared_io;
	uint64_t atu_region_limit;
	uint64_t atu_region_align;
	unsigned atu_region_count;
	uint32_t version;
	const fdt32_t*phy_sequence;
	unsigned phy_sequence_count;
	unsigned phy_status_offset;
	unsigned phy_status_bit;
	unsigned perst_delay_us;
	unsigned downstream_slv_size;
	unsigned endpoint_latency_ms;
	unsigned num_lanes;
	unsigned max_link_speed;
	unsigned boot_option;
	bool atu_unrolled;
	bool atu_upper_limit;
	bool atu_cleanup_needed;
	bool native_ecam;
	/* This driver built the ECAM layout: iATU regions 0 and 1 shift config. */
	bool ecam_layout;
	bool resources_enabled;
	bool ltssm_enabled;
	bool host_registered;
	struct qcom_pcie_deferred deferred;
	/* A link-down reset detached devices; configuration reads return all ones. */
	struct qcom_pcie_recovery recovery;
	bool link_down;
};

extern bool qcom_pcie_property_present(qcom_pcie*pcie,const char*name);
typedef enum qcom_pcie_resource_id{
	QCOM_PCIE_RES_PARF, QCOM_PCIE_RES_PHY, QCOM_PCIE_RES_DBI,
	QCOM_PCIE_RES_ELBI, QCOM_PCIE_RES_ATU, QCOM_PCIE_RES_CONFIG,
	QCOM_PCIE_RES_MHI,
}qcom_pcie_resource_id;
extern const char*qcom_pcie_resource_name(const qcom_pcie_cfg*cfg,qcom_pcie_resource_id id);
extern device_mem*qcom_pcie_nth_resource(device*dev,unsigned index);
extern device_mem*qcom_pcie_named_resource(device*dev,const char*name);
extern int qcom_pcie_parse_host(qcom_pcie*pcie,fdt tree,int node);
extern int qcom_pcie_parse_ranges(qcom_pcie*pcie,fdt tree,int node);
extern int qcom_pcie_parse_downstream_clock(
	qcom_pcie*pcie,const char*name,unsigned clock_index,
	const fdt32_t*rate_property,unsigned rate_count
);
extern int qcom_pcie_parse_downstream_resources(qcom_pcie*pcie);
extern uint32_t qcom_pcie_dbi_read32(qcom_pcie*pcie,unsigned reg);
extern void qcom_pcie_dbi_write32(qcom_pcie*pcie,unsigned reg,uint32_t value);
extern void qcom_pcie_dbi_ro_write(qcom_pcie*pcie,bool enable);
extern int qcom_pcie_parf_write(qcom_pcie*pcie,unsigned reg,uint32_t value);
extern int qcom_pcie_parf_update(qcom_pcie*pcie,unsigned reg,uint32_t clear,uint32_t set);
extern int qcom_pcie_detect_iatu(qcom_pcie*pcie);
extern int qcom_pcie_program_atu(qcom_pcie*pcie,unsigned region,uint32_t type,uint64_t cpu,uint64_t target,uint64_t size);
extern int qcom_pcie_program_window(qcom_pcie*pcie,unsigned region,const struct pci_window*window);
extern int qcom_pcie_program_windows(qcom_pcie*pcie);
extern int qcom_pcie_block_ecam(qcom_pcie*pcie,bool link_up);
extern void qcom_pcie_disable_iatu(qcom_pcie*pcie);
extern unsigned qcom_pcie_find_capability(qcom_pcie*pcie,uint8_t id);
extern int qcom_pcie_setup_root(qcom_pcie*pcie);
extern bool qcom_pcie_link_up(qcom_pcie*pcie);
extern void qcom_pcie_interconnect_release(qcom_pcie*pcie);
extern int qcom_pcie_interconnect_init(qcom_pcie*pcie);
extern int qcom_pcie_interconnect_update(qcom_pcie*pcie);
extern int qcom_pcie_resource_error(qcom_pcie*pcie,const char*kind,const char*name,int error);
extern int qcom_pcie_reset_error(qcom_pcie*pcie,const char*kind,unsigned index,int error);
extern int qcom_pcie_probe_failed(qcom_pcie*pcie,const char*stage,int error,bool retain);
extern int qcom_pcie_release(qcom_pcie*pcie);
extern int qcom_pcie_config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value);
extern int qcom_pcie_config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value);
extern int qcom_pcie_perst_binding(
	fdt tree,int node,bool bridge,const char**name,bool*legacy_active_low
);
extern int qcom_pcie_parse_ports(qcom_pcie*pcie);
extern int qcom_pcie_map_resources(qcom_pcie*pcie);
extern int qcom_pcie_get_resources(qcom_pcie*pcie);
extern int qcom_pcie_enable_resources(qcom_pcie*pcie);
extern int qcom_pcie_enable_downstream_resources(qcom_pcie*pcie);
extern int qcom_pcie_set_ltssm(qcom_pcie*pcie,bool enable);
extern int qcom_pcie_prepare_link(qcom_pcie*pcie);
extern int qcom_pcie_start_link(qcom_pcie*pcie);
/* Freeze configuration access and detach devices before a link reset. */
extern int qcom_pcie_link_down_begin(qcom_pcie*pcie);
extern int qcom_pcie_link_down_reset(qcom_pcie*pcie);
extern int qcom_pcie_link_down_finish(qcom_pcie*pcie,int error);
extern int qcom_pcie_irq_by_name(qcom_pcie*pcie,const char*name,unsigned*irq,irq_type*type);
extern int qcom_pcie_recovery_init(qcom_pcie*pcie);
extern void qcom_pcie_recovery_stop(qcom_pcie*pcie);
extern bool qcom_pcie_recovery_event(qcom_pcie*pcie);
extern bool qcom_pcie_recovery_active(const qcom_pcie*pcie);
extern int qcom_pcie_power_phys(qcom_pcie*pcie);
extern int qcom_pcie_post_init(qcom_pcie*pcie);
extern int qcom_pcie_post_init_downstream(qcom_pcie*pcie);
extern int qcom_pcie_config_downstream_sid(qcom_pcie*pcie);
extern int qcom_pcie_config_sid(qcom_pcie*pcie);
extern int qcom_pcie_cleanup_msi(qcom_pcie*pcie);
extern int qcom_pcie_setup_msi(qcom_pcie*pcie);
extern int qcom_pcie_defer_link(qcom_pcie*pcie,const struct qcom_pcie_link_ops*ops);
extern int qcom_pcie_cancel_link(qcom_pcie*pcie);
extern void qcom_pcie_link_diagnostics(qcom_pcie*pcie);
extern void qcom_pcie_delay(qcom_pcie*pcie,unsigned ms);

#endif
