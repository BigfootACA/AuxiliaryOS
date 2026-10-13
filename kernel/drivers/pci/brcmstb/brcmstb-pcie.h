/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_PCI_BRCMSTB_PCIE_H
#define KERNEL_DRIVERS_PCI_BRCMSTB_PCIE_H

#ifndef TAG
#define TAG "pcie-brcmstb"
#endif
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/pci/pci.h>

#define PCIE_RC_CFG_VENDOR_SPECIFIC_REG1 0x0188
#define PCIE_RC_CFG_PRIV1_ID_VAL3 0x043c
#define PCIE_RC_DL_MDIO_ADDR 0x1100
#define PCIE_RC_DL_MDIO_WR_DATA 0x1104
#define PCIE_RC_DL_MDIO_RD_DATA 0x1108

#define PCIE_MISC_MISC_CTRL 0x4008
#define PCIE_MISC_CPU_2_PCIE_MEM_WIN0_LO 0x400c
#define PCIE_MISC_RC_BAR1_CONFIG_LO 0x402c
#define PCIE_MISC_PCIE_STATUS 0x4068
#define PCIE_MISC_REVISION 0x406c
#define PCIE_MISC_CPU_2_PCIE_WIN0_BASE_LIMIT 0x4070
#define PCIE_MISC_CPU_2_PCIE_WIN0_BASE_HI 0x4080
#define PCIE_MISC_CPU_2_PCIE_WIN0_LIMIT_HI 0x4084
#define PCIE_MISC_HARD_DEBUG 0x4204
#define PCIE_EXT_CFG_DATA 0x8000
#define PCIE_EXT_CFG_INDEX 0x9000
#define PCIE_RGR1_SW_INIT_1 0x9210

#define PCIE_MISC_CTRL_RCB_64B_MODE BIT(7)
#define PCIE_MISC_CTRL_RCB_MPS_MODE BIT(10)
#define PCIE_MISC_CTRL_SCB_ACCESS_EN BIT(12)
#define PCIE_MISC_CTRL_CFG_READ_UR_MODE BIT(13)
#define PCIE_MISC_CTRL_MAX_BURST_SIZE (BIT(20)|BIT(21))
#define PCIE_MISC_CTRL_SCB0_SIZE (0x1fU<<27)

#define PCIE_STATUS_PHYLINKUP BIT(4)
#define PCIE_STATUS_DL_ACTIVE BIT(5)
#define PCIE_STATUS_PCIE_PORT BIT(7)
#define PCIE_HARD_DEBUG_SERDES_IDDQ BIT(27)
#define PCIE_SW_INIT_PERST BIT(0)
#define PCIE_SW_INIT_GENERIC BIT(1)

#define PCIE_OUT_WIN_COUNT 4
#define PCIE_OUT_WIN_GRANULARITY (1ULL<<20)
#define PCIE_RC_BAR_SIZE_MASK 0x1fU
#define PCIE_CLASS_BRIDGE 0x060400U

#define MDIO_PORT_MASK 0x000f0000U
#define MDIO_PORT_EXT_MASK 0x00200000U
#define MDIO_REGAD_MASK 0x0000ffffU
#define MDIO_CMD_READ 0x00100000U
#define MDIO_DATA_DONE 0x80000000U
#define MDIO_DATA_MASK 0x7fffffffU
#define SSC_REGS_ADDR 0x1100U
#define SSC_SET_ADDR 0x1fU
#define SSC_CONTROL 0x02U
#define SSC_STATUS 0x01U
#define SSC_CONTROL_OVERRIDE_EN BIT(15)
#define SSC_CONTROL_OVERRIDE_VAL BIT(14)
#define SSC_STATUS_ENABLE BIT(10)
#define SSC_STATUS_PLL_LOCK BIT(11)

typedef struct brcmstb_pcie{
	pci_host_bridge host;
	uint8_t*base;
	uint64_t mmio_size;
	uint64_t dma_bus_start;
	uint64_t dma_cpu_start;
	uint64_t dma_size;
	spinlock config_lock;
	bool enable_ssc;
	bool host_registered;
	bool controller_enabled;
}brcmstb_pcie;

extern unsigned brcmstb_encode_inbound_size(uint64_t size);
extern int brcmstb_parse_bus_and_domain(brcmstb_pcie*pcie,fdt tree,int node);
extern int brcmstb_parse_ranges(brcmstb_pcie*pcie,fdt tree,int node);
extern int brcmstb_parse_dma_ranges(brcmstb_pcie*pcie,fdt tree,int node);
extern bool brcmstb_link_up(brcmstb_pcie*pcie);
extern int brcmstb_config_address(brcmstb_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,void**address);
extern int brcmstb_config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value);
extern int brcmstb_config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value);
extern int brcmstb_program_inbound_window(brcmstb_pcie*pcie);
extern int brcmstb_program_outbound_windows(brcmstb_pcie*pcie);
extern int brcmstb_setup_controller(brcmstb_pcie*pcie);
extern int brcmstb_start_link(brcmstb_pcie*pcie);
extern void brcmstb_stop_controller(brcmstb_pcie*pcie);

#endif
