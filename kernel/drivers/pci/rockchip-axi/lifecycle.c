/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip RK3399 AXI PCIe probe, removal, and resource unwinding. */

#include "rockchip-axi-pcie.h"

static int rk_axi_release(rockchip_axi_pcie*pcie){
	int ret;
	if(!pcie)return 0;
	ret=rk_axi_teardown_irqs(pcie);
	if(pcie->perst)(void)gpiod_set_value(pcie->perst,false);
	if(pcie->resets_touched){
		(void)rk_axi_reset_group(pcie->core_resets,ARRAY_SIZE(pcie->core_resets),true);
		(void)rk_axi_reset_group(pcie->pm_resets,ARRAY_SIZE(pcie->pm_resets),true);
	}
	for(unsigned i=pcie->phy_count;i;i--)if(pcie->phy_power_mask&BIT(i-1))phy_power_off(pcie->phys[i-1]);
	pcie->phy_power_mask=0;
	for(unsigned i=pcie->phy_count;i;i--)if(pcie->phy_init_mask&BIT(i-1))phy_exit(pcie->phys[i-1]);
	pcie->phy_init_mask=0;
	for(unsigned i=RK_AXI_PCIE_MAX_SUPPLIES;i;i--)
		if(pcie->supply_enable_mask&BIT(i-1))(void)regulator_disable(pcie->supplies[i-1]);
	pcie->supply_enable_mask=0;
	while(pcie->clock_enable_count)clk_disable_unprepare(pcie->clocks[--pcie->clock_enable_count]);
	for(unsigned i=0;i<pcie->phy_count;i++)if(pcie->phys[i]){
		phy_put(pcie->phys[i]);
		pcie->phys[i]=NULL;
	}
	pcie->phy_count=0;
	if(pcie->perst){
		gpiod_put(pcie->perst);
		pcie->perst=NULL;
	}
	for(unsigned i=0;i<RK_AXI_PCIE_MAX_SUPPLIES;i++)if(pcie->supplies[i]){
		regulator_put(pcie->supplies[i]);
		pcie->supplies[i]=NULL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(pcie->core_resets);i++)if(pcie->core_resets[i]){
		reset_control_put(pcie->core_resets[i]);
		pcie->core_resets[i]=NULL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(pcie->pm_resets);i++)if(pcie->pm_resets[i]){
		reset_control_put(pcie->pm_resets[i]);
		pcie->pm_resets[i]=NULL;
	}
	for(unsigned i=0;i<RK_AXI_PCIE_MAX_CLOCKS;i++)if(pcie->clocks[i]){
		clk_put(pcie->clocks[i]);
		pcie->clocks[i]=NULL;
	}
	return ret;
}

static int rockchip_axi_pcie_probe(device*dev){
	rockchip_axi_pcie*pcie;
	fdt tree;
	int cleanup;
	int r;
	if(!dev||!(pcie=dev->data)||(tree=of_node_get_fdt(&dev->of))==NULL)return EINVAL;
	memzero(pcie,sizeof(*pcie));
	pcie->dev=dev;
	spinlock_init(&pcie->config_lock);
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	if((r=rk_axi_parse_host(pcie,tree,dev->of.node))!=0)return r;
	if((r=rk_axi_parse_ranges(pcie,tree,dev->of.node))!=0)return r;
	if((r=rk_axi_get_resources(pcie))!=0)goto fail;
	if((r=rk_axi_enable_resources(pcie))!=0)goto fail;
	if((r=rk_axi_start_port(pcie))!=0){
		dev_warn(dev,"PCIe link did not come up");
		goto fail;
	}
	if((r=rk_axi_program_windows(pcie))!=0)goto fail;
	if((r=rk_axi_setup_irqs(pcie))!=0)goto fail;
	rk_axi_enable_interrupts(pcie);
	pcie->host.dev=dev;
	pcie->host.sysdata=pcie;
	pcie->host.ops.read=rk_axi_config_read;
	pcie->host.ops.write=rk_axi_config_write;
	pcie->host.cfg_size=PCI_CFG_SPACE_EXP_SIZE;
	pcie->host.of_fdt=tree;
	pcie->host.of_node=dev->of.node;
	if((r=pci_register_host_bridge(&pcie->host))!=0)goto fail;
	pcie->host_registered=true;
	return 0;
fail:
	cleanup=rk_axi_release(pcie);
	return cleanup?:r?:EIO;
}

static int rockchip_axi_pcie_remove(device*dev){
	rockchip_axi_pcie*pcie;
	int r;
	if(unlikely(!dev||!(pcie=dev->data)))return EINVAL;
	if(pcie->host_registered){
		if((r=pci_unregister_host_bridge(&pcie->host))!=0)return r;
		pcie->host_registered=false;
	}
	return rk_axi_release(pcie);
}

static const of_match rockchip_axi_pcie_of_match[]={
	{"rockchip,rk3399-pcie",NULL},
	{NULL,NULL},
};

static driver rockchip_axi_pcie_driver={
	.id="rockchip-axi-pcie",
	.name="Rockchip RK3399 AXI PCIe root complex",
	.type=DRIVER_BUS,
	.data_size=sizeof(rockchip_axi_pcie),
	.probe=rockchip_axi_pcie_probe,
	.remove=rockchip_axi_pcie_remove,
	.of=(of_match*)rockchip_axi_pcie_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rockchip_axi_pcie_driver);
