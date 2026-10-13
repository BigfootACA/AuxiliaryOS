/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_PCI_ROCKCHIP_DW_PCIE_H
#define KERNEL_DRIVERS_PCI_ROCKCHIP_DW_PCIE_H

#define TAG "rockchip-dw-pcie"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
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
#include<kernel/connections/gpio.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/phy.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>

#define RK_PCIE_MAX_CLOCKS 7U
#define RK_PCIE_MAX_RESETS 2U
#define RK_PCIE_MAX_ATU_REGIONS 256U
#define RK_PCIE_MSI_VECTORS 32U

#define PCIE_CLIENT_GENERAL_CON 0x000U
#define PCIE_CLIENT_MODE_MASK 0x00f0U
#define PCIE_CLIENT_MODE_RC 0x0040U
#define PCIE_CLIENT_LTSSM_ENABLE BIT(2)
#define PCIE_CLIENT_INTR_STATUS_LEGACY 0x008U
#define PCIE_CLIENT_INTR_MASK_LEGACY 0x01cU
#define PCIE_CLIENT_POWER_CON 0x02cU
#define PCIE_CLIENT_CLKREQ_READY BIT(0)
#define PCIE_CLIENT_CLKREQ_PULL_MASK (3U<<12)
#define PCIE_CLIENT_CLKREQ_PULL_DOWN BIT(12)
#define PCIE_CLIENT_HOT_RESET_CTRL 0x180U
#define PCIE_CLIENT_LTSSM_ENHANCE BIT(4)
#define PCIE_CLIENT_LTSSM_STATUS 0x300U
#define PCIE_CLIENT_LINKUP_MASK (3U<<16)
#define PCIE_CLIENT_LINKUP (3U<<16)

#define PCIE_PORT_AFR 0x70cU
#define PCIE_PORT_LINK_CONTROL 0x710U
#define PCIE_PORT_DLL_LINK_EN BIT(5)
#define PCIE_PORT_FAST_LINK_MODE BIT(7)
#define PCIE_PORT_LINK_MODE_MASK (0x3fU<<16)
#define PCIE_LINK_WIDTH_SPEED_CONTROL 0x80cU
#define PCIE_LINK_WIDTH_MASK (0x1fU<<8)
#define PCIE_SPEED_CHANGE BIT(17)
#define PCIE_MSI_ADDR_LO 0x820U
#define PCIE_MSI_ADDR_HI 0x824U
#define PCIE_MSI_INTR0_ENABLE 0x828U
#define PCIE_MSI_INTR0_MASK 0x82cU
#define PCIE_MSI_INTR0_STATUS 0x830U
#define PCIE_MISC_CONTROL_1 0x8bcU
#define PCIE_VERSION_NUMBER 0x8f8U
#define PCIE_DBI_RO_WR_EN BIT(0)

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
#define PCIE_ATU_ENABLE BIT(31)
#define PCIE_ATU_TYPE_MEM 0U
#define PCIE_ATU_TYPE_IO 2U
#define PCIE_ATU_TYPE_CFG0 4U
#define PCIE_ATU_TYPE_CFG1 5U

#define PCIE_DBI2_OFFSET 0x100000U
#define PCI_COMMAND_SERR BIT(8)
#define PCI_EXP_LNKCAP 0x0cU
#define PCI_EXP_LNKCAP_SLS 0x0000000fU
#define PCI_EXP_LNKCAP_MLW 0x000003f0U
#define PCI_EXP_LNKCAP_ASPM_L0S BIT(10)
#define PCI_EXP_LNKCTL2 0x30U
#define PCI_L1SS_CAP 0x04U
#define PCI_L1SS_CAP_SUPPORT_MASK 0x0000001fU
#define PCI_EXT_CAP_ID_L1SS 0x001eU
#define DW_PCIE_VER_460A 0x3436302aU

typedef struct rockchip_dw_pcie{
	device*dev;
	pci_host_bridge host;
	device_mem*dbi_res;
	device_mem*apb_res;
	device_mem*cfg_res;
	uint8_t*dbi;
	uint8_t*apb;
	uint8_t*cfg;
	size_t dbi_size;
	size_t apb_size;
	size_t cfg_size;
	clk*clocks[RK_PCIE_MAX_CLOCKS];
	reset_control*resets[RK_PCIE_MAX_RESETS];
	unsigned clock_count;
	unsigned reset_count;
	phy*pcie_phy;
	regulator*vpcie3v3;
	gpio_desc*reset_gpio;
	spinlock config_lock;
	spinlock irq_lock;
	spinlock msi_lock;
	irq_chip intx_chip;
	irq_chip msi_chip;
	irq_domain*intx_domain;
	irq_domain*msi_domain;
	unsigned intx_parent_irq;
	unsigned msi_parent_irq;
	uint32_t msi_used;
	uint32_t msi_mask;
	const struct pci_window*shared_io;
	uint64_t atu_region_limit;
	unsigned atu_region_count;
	uint64_t atu_region_align;
	uint32_t version;
	unsigned num_lanes;
	unsigned max_link_speed;
	bool supports_clkreq;
	bool atu_unrolled;
	bool atu_upper_limit;
	bool clocks_enabled;
	bool resets_asserted;
	bool regulator_enabled;
	bool phy_initialized;
	bool phy_powered;
	bool ltssm_enabled;
	bool intx_parent_registered;
	bool msi_parent_registered;
	bool msi_controller_registered;
	bool host_registered;
}rockchip_dw_pcie;

extern bool rk_pcie_property_present(rockchip_dw_pcie*pcie,const char*name);
extern int rk_pcie_parse_host(rockchip_dw_pcie*pcie,fdt tree,int node);
extern int rk_pcie_parse_ranges(rockchip_dw_pcie*pcie,fdt tree,int node);
extern uint32_t rk_pcie_dbi_read32(rockchip_dw_pcie*pcie,unsigned reg);
extern void rk_pcie_dbi_write32(rockchip_dw_pcie*pcie,unsigned reg,uint32_t value);
extern void rk_pcie_apb_write(rockchip_dw_pcie*pcie,unsigned reg,uint32_t value);
extern uint32_t rk_pcie_wm16(uint32_t mask,uint32_t value);
extern int rk_pcie_detect_iatu(rockchip_dw_pcie*pcie);
extern int rk_pcie_program_atu(rockchip_dw_pcie*pcie,unsigned region,uint32_t type,uint64_t cpu,uint64_t target,uint64_t size);
extern int rk_pcie_program_window(rockchip_dw_pcie*pcie,unsigned region,const struct pci_window*window);
extern int rk_pcie_program_windows(rockchip_dw_pcie*pcie);
extern void rk_pcie_disable_iatu(rockchip_dw_pcie*pcie);
extern int rk_pcie_setup_root(rockchip_dw_pcie*pcie,bool internal_msi);
extern void rk_pcie_configure_apb(rockchip_dw_pcie*pcie);
extern bool rk_pcie_link_up(rockchip_dw_pcie*pcie);
extern int rk_pcie_config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value);
extern int rk_pcie_config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value);
extern int rk_pcie_setup_intx(rockchip_dw_pcie*pcie);
extern int rk_pcie_setup_msi(rockchip_dw_pcie*pcie);
extern int rk_pcie_cleanup_irqs(rockchip_dw_pcie*pcie);
extern int rk_pcie_get_resources(rockchip_dw_pcie*pcie);
extern int rk_pcie_enable_resources(rockchip_dw_pcie*pcie);
extern int rk_pcie_start_link(rockchip_dw_pcie*pcie);

#endif
