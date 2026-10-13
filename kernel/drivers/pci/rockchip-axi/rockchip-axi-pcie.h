/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_PCI_ROCKCHIP_AXI_PCIE_H
#define KERNEL_DRIVERS_PCI_ROCKCHIP_AXI_PCIE_H

#define TAG "rockchip-axi-pcie"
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

#define RK_AXI_PCIE_MAX_CLOCKS 4U
#define RK_AXI_PCIE_MAX_PHYS 4U
#define RK_AXI_PCIE_MAX_SUPPLIES 4U

#define PCIE_CLIENT_CONFIG 0x000000U
#define PCIE_CLIENT_SIDE_BAND_STATUS 0x000020U
#define PCIE_CLIENT_BASIC_STATUS1 0x000048U
#define PCIE_CLIENT_INT_MASK 0x00004cU
#define PCIE_CLIENT_INT_STATUS 0x000050U

#define PCIE_CLIENT_CONF_ENABLE BIT(0)
#define PCIE_CLIENT_LINK_TRAIN_ENABLE BIT(1)
#define PCIE_CLIENT_PHY_ST BIT(12)
#define PCIE_CLIENT_LINK_STATUS_MASK 0x00300000U
#define PCIE_CLIENT_LINK_STATUS_UP 0x00300000U
#define PCIE_CLIENT_INTR_SHIFT 5U
#define PCIE_CLIENT_INTR_MASK (0x0fU<<PCIE_CLIENT_INTR_SHIFT)
#define PCIE_CLIENT_INT_PHY BIT(2)
#define PCIE_CLIENT_INT_LOCAL BIT(4)
#define PCIE_CLIENT_INT_LEGACY (0x0fU<<5)
#define PCIE_CLIENT_INT_CORR_ERR BIT(9)
#define PCIE_CLIENT_INT_NFATAL_ERR BIT(10)
#define PCIE_CLIENT_INT_FATAL_ERR BIT(11)
#define PCIE_CLIENT_INT_DPA BIT(12)
#define PCIE_CLIENT_INT_HOT_RST BIT(13)
#define PCIE_CLIENT_INT_MSG BIT(14)
#define PCIE_CLIENT_INT_LEGACY_DONE BIT(15)
#define PCIE_CLIENT_INT_CLI (PCIE_CLIENT_INT_PHY|PCIE_CLIENT_INT_LEGACY|PCIE_CLIENT_INT_CORR_ERR|PCIE_CLIENT_INT_NFATAL_ERR|\
	PCIE_CLIENT_INT_FATAL_ERR|PCIE_CLIENT_INT_DPA|PCIE_CLIENT_INT_HOT_RST|PCIE_CLIENT_INT_MSG|PCIE_CLIENT_INT_LEGACY_DONE)

#define PCIE_CORE_CTRL_MGMT_BASE 0x900000U
#define PCIE_CORE_CTRL (PCIE_CORE_CTRL_MGMT_BASE+0x000U)
#define PCIE_CORE_CTRL_PLC1 (PCIE_CORE_CTRL_MGMT_BASE+0x004U)
#define PCIE_CORE_TXCREDIT_CFG1 (PCIE_CORE_CTRL_MGMT_BASE+0x020U)
#define PCIE_CORE_CONFIG_VENDOR (PCIE_CORE_CTRL_MGMT_BASE+0x044U)
#define PCIE_CORE_LANE_MAP (PCIE_CORE_CTRL_MGMT_BASE+0x200U)
#define PCIE_CORE_INT_STATUS (PCIE_CORE_CTRL_MGMT_BASE+0x20cU)
#define PCIE_CORE_INT_MASK (PCIE_CORE_CTRL_MGMT_BASE+0x210U)
#define PCIE_RC_BAR_CONF (PCIE_CORE_CTRL_MGMT_BASE+0x300U)

#define PCIE_CORE_PL_CONF_SPEED_MASK 0x00000018U
#define PCIE_CORE_PL_CONF_SPEED_5G 0x00000008U
#define PCIE_CORE_PL_CONF_LANE_MASK 0x00000006U
#define PCIE_CORE_PL_CONF_LANE_SHIFT 1U
#define PCIE_CORE_CTRL_PLC1_FTS_MASK 0x00ffff00U
#define PCIE_CORE_TXCREDIT_MUI_MASK 0xffff0000U
#define PCIE_CORE_LANE_MAP_MASK 0x0000000fU
#define PCIE_CORE_LANE_MAP_REVERSE BIT(16)

#define PCIE_CORE_INT_PRFPE BIT(0)
#define PCIE_CORE_INT_CRFPE BIT(1)
#define PCIE_CORE_INT_RRPE BIT(2)
#define PCIE_CORE_INT_PRFO BIT(3)
#define PCIE_CORE_INT_CRFO BIT(4)
#define PCIE_CORE_INT_RT BIT(5)
#define PCIE_CORE_INT_RTR BIT(6)
#define PCIE_CORE_INT_PE BIT(7)
#define PCIE_CORE_INT_MTR BIT(8)
#define PCIE_CORE_INT_UCR BIT(9)
#define PCIE_CORE_INT_FCE BIT(10)
#define PCIE_CORE_INT_CT BIT(11)
#define PCIE_CORE_INT_UTC BIT(18)
#define PCIE_CORE_INT_MMVC BIT(19)
#define PCIE_CORE_INT_ALL (PCIE_CORE_INT_PRFPE|PCIE_CORE_INT_CRFPE|PCIE_CORE_INT_RRPE|PCIE_CORE_INT_PRFO|PCIE_CORE_INT_CRFO|\
	PCIE_CORE_INT_RT|PCIE_CORE_INT_RTR|PCIE_CORE_INT_PE|PCIE_CORE_INT_MTR|PCIE_CORE_INT_UCR|PCIE_CORE_INT_FCE|PCIE_CORE_INT_CT|\
	PCIE_CORE_INT_UTC|PCIE_CORE_INT_MMVC)

#define PCIE_RC_CONFIG_NORMAL_BASE 0x800000U
#define PCIE_RC_CONFIG_BASE 0xa00000U
#define PCIE_RC_CONFIG_RID_CCR (PCIE_RC_CONFIG_BASE+0x008U)
#define PCIE_RC_CONFIG_CR (PCIE_RC_CONFIG_BASE+0x0c0U)
#define PCIE_RC_CONFIG_THP_CAP (PCIE_RC_CONFIG_BASE+0x274U)
#define PCIE_RC_CONFIG_THP_NEXT_MASK 0xfff00000U

#define PCIE_CORE_AXI_CONF_BASE 0xc00000U
#define PCIE_CORE_OB_REGION_ADDR0 (PCIE_CORE_AXI_CONF_BASE+0x000U)
#define PCIE_CORE_OB_REGION_ADDR1 (PCIE_CORE_AXI_CONF_BASE+0x004U)
#define PCIE_CORE_OB_REGION_DESC0 (PCIE_CORE_AXI_CONF_BASE+0x008U)
#define PCIE_CORE_OB_REGION_DESC1 (PCIE_CORE_AXI_CONF_BASE+0x00cU)
#define PCIE_CORE_AXI_INBOUND_BASE 0xc00800U
#define PCIE_RP_IB_ADDR0 (PCIE_CORE_AXI_INBOUND_BASE+0x000U)
#define PCIE_RP_IB_ADDR1 (PCIE_CORE_AXI_INBOUND_BASE+0x004U)

#define AXI_REGION_SIZE 0x00100000ULL
#define AXI_REGION_0_SIZE 0x02000000ULL
#define MAX_AXI_WRAPPER_REGION_NUM 33U
#define MAX_AXI_IB_ROOTPORT_REGION_NUM 3U
#define OB_REG_SIZE_SHIFT 5U
#define IB_ROOT_PORT_REG_SIZE_SHIFT 3U
#define AXI_WRAPPER_IO_WRITE 0x6U
#define AXI_WRAPPER_MEM_WRITE 0x2U
#define AXI_WRAPPER_TYPE0_CFG 0xaU
#define AXI_WRAPPER_TYPE1_CFG 0xbU
#define RC_REGION_0_PASS_BITS 24U

#define PCI_VENDOR_ID_ROCKCHIP 0x1d87U
#define PCI_EXP_DEVCAP 0x04U
#define PCI_EXP_DEVCAP_PWR_VAL 0x03fc0000U
#define PCI_EXP_DEVCAP_PWR_SCL 0x0c000000U
#define PCI_EXP_DEVCTL 0x08U
#define PCI_EXP_DEVCTL_PAYLOAD 0x00e0U
#define PCI_EXP_DEVCTL_PAYLOAD_256B 0x0020U
#define PCI_EXP_LNKCAP 0x0cU
#define PCI_EXP_LNKCAP_ASPM_L0S BIT(10)
#define PCI_EXP_LNKCTL 0x10U
#define PCI_EXP_LNKCTL_RCB BIT(3)
#define PCI_EXP_LNKCTL_RL BIT(5)
#define PCI_EXP_LNKSTA_SLC BIT(12)
#define PCI_EXP_LNKSTA_LBMS BIT(14)
#define PCI_EXP_LNKSTA_LABS BIT(15)
#define PCI_EXP_LNKCTL_LBMIE BIT(10)
#define PCI_EXP_LNKCTL_LABIE BIT(11)
#define PCI_EXP_LNKCTL2 0x30U
#define PCI_EXP_LNKCTL2_TLS 0x000fU
#define PCI_EXP_LNKCTL2_TLS_5_0GT 0x0002U

typedef struct rockchip_axi_pcie{
	device*dev;
	pci_host_bridge host;
	device_mem*axi_res;
	device_mem*apb_res;
	uint8_t*axi;
	uint8_t*apb;
	size_t axi_size;
	size_t apb_size;
	clk*clocks[RK_AXI_PCIE_MAX_CLOCKS];
	reset_control*pm_resets[3];
	reset_control*core_resets[4];
	phy*phys[RK_AXI_PCIE_MAX_PHYS];
	regulator*supplies[RK_AXI_PCIE_MAX_SUPPLIES];
	gpio_desc*perst;
	spinlock config_lock;
	irq_chip intx_chip;
	irq_domain*intx_domain;
	unsigned sys_irq;
	unsigned legacy_irq;
	unsigned client_irq;
	unsigned phy_count;
	unsigned lanes;
	unsigned link_gen;
	unsigned clock_enable_count;
	uint32_t phy_init_mask;
	uint32_t phy_power_mask;
	uint32_t supply_enable_mask;
	uint64_t outbound_regions;
	uint8_t lanes_map;
	bool legacy_phy;
	bool aspm_no_l0s;
	bool resets_touched;
	bool sys_registered;
	bool legacy_registered;
	bool client_registered;
	bool host_registered;
	bool interrupts_enabled;
}rockchip_axi_pcie;

extern uint32_t rk_axi_read(rockchip_axi_pcie*pcie,unsigned reg);
extern void rk_axi_write(rockchip_axi_pcie*pcie,unsigned reg,uint32_t value);
extern uint32_t rk_axi_wm16(uint32_t mask,uint32_t value);
extern bool rk_axi_link_up(rockchip_axi_pcie*pcie);
extern int rk_axi_parse_host(rockchip_axi_pcie*pcie,fdt tree,int node);
extern int rk_axi_parse_ranges(rockchip_axi_pcie*pcie,fdt tree,int node);
extern int rk_axi_config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value);
extern int rk_axi_config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value);
extern int rk_axi_program_windows(rockchip_axi_pcie*pcie);
extern int rk_axi_setup_irqs(rockchip_axi_pcie*pcie);
extern void rk_axi_enable_interrupts(rockchip_axi_pcie*pcie);
extern int rk_axi_teardown_irqs(rockchip_axi_pcie*pcie);
extern int rk_axi_get_resources(rockchip_axi_pcie*pcie);
extern int rk_axi_enable_resources(rockchip_axi_pcie*pcie);
extern int rk_axi_reset_group(reset_control*const*resets,unsigned count,bool assert_reset);
extern int rk_axi_start_port(rockchip_axi_pcie*pcie);

#endif
