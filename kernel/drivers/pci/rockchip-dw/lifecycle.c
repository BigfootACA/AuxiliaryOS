/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip DesignWare PCIe probe, removal, and ordered resource unwinding. */

#include "rockchip-dw-pcie.h"

static int rk_pcie_release(rockchip_dw_pcie*pcie){
	int ret=0;
	if(!pcie)return 0;
	if(pcie->dbi&&pcie->apb)ret=rk_pcie_cleanup_irqs(pcie);
	if(pcie->ltssm_enabled){
		rk_pcie_apb_write(pcie,PCIE_CLIENT_GENERAL_CON,rk_pcie_wm16(PCIE_CLIENT_LTSSM_ENABLE,0));
		pcie->ltssm_enabled=false;
	}
	if(pcie->reset_gpio)(void)gpiod_set_value(pcie->reset_gpio,false);
	if(pcie->atu_region_count)rk_pcie_disable_iatu(pcie);
	if(pcie->clocks_enabled){
		for(unsigned i=pcie->clock_count;i;i--)clk_disable_unprepare(pcie->clocks[i-1]);
		pcie->clocks_enabled=false;
	}
	if(pcie->reset_count){
		for(unsigned i=pcie->reset_count;i;i--)(void)reset_control_assert(pcie->resets[i-1]);
		pcie->resets_asserted=true;
	}
	if(pcie->phy_powered){
		phy_power_off(pcie->pcie_phy);
		pcie->phy_powered=false;
	}
	if(pcie->phy_initialized){
		phy_exit(pcie->pcie_phy);
		pcie->phy_initialized=false;
	}
	if(pcie->regulator_enabled){
		(void)regulator_disable(pcie->vpcie3v3);
		pcie->regulator_enabled=false;
	}
	if(pcie->pcie_phy){
		phy_put(pcie->pcie_phy);
		pcie->pcie_phy=NULL;
	}
	if(pcie->reset_gpio){
		gpiod_put(pcie->reset_gpio);
		pcie->reset_gpio=NULL;
	}
	if(pcie->vpcie3v3){
		regulator_put(pcie->vpcie3v3);
		pcie->vpcie3v3=NULL;
	}
	while(pcie->reset_count){
		reset_control_put(pcie->resets[--pcie->reset_count]);
		pcie->resets[pcie->reset_count]=NULL;
	}
	while(pcie->clock_count){
		clk_put(pcie->clocks[--pcie->clock_count]);
		pcie->clocks[pcie->clock_count]=NULL;
	}
	return ret;
}

static int rockchip_dw_pcie_probe(device*dev){
	rockchip_dw_pcie*pcie;
	fdt tree;
	bool internal_msi;
	int cleanup;
	int r;
	if(!dev||!(pcie=dev->data)||(tree=of_node_get_fdt(&dev->of))==NULL)return EINVAL;
	memzero(pcie,sizeof(*pcie));
	pcie->dev=dev;
	spinlock_init(&pcie->config_lock);
	spinlock_init(&pcie->irq_lock);
	spinlock_init(&pcie->msi_lock);
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	if((r=rk_pcie_parse_host(pcie,tree,dev->of.node))!=0)return r;
	if((r=rk_pcie_parse_ranges(pcie,tree,dev->of.node))!=0)return r;
	if((r=rk_pcie_get_resources(pcie))!=0)goto fail;
	if((r=rk_pcie_enable_resources(pcie))!=0)goto fail;
	pcie->host.dev=dev;
	pcie->host.sysdata=pcie;
	pcie->host.ops.read=rk_pcie_config_read;
	pcie->host.ops.write=rk_pcie_config_write;
	pcie->host.cfg_size=PCI_CFG_SPACE_EXP_SIZE;
	pcie->host.of_fdt=tree;
	pcie->host.of_node=dev->of.node;
	internal_msi=!rk_pcie_property_present(pcie,"msi-map")&&!rk_pcie_property_present(pcie,"msi-parent");
	rk_pcie_configure_apb(pcie);
	if((r=rk_pcie_detect_iatu(pcie))!=0)goto fail;
	if((r=rk_pcie_setup_root(pcie,internal_msi))!=0)goto fail;
	if((r=rk_pcie_program_windows(pcie))!=0)goto fail;
	if((r=rk_pcie_setup_intx(pcie))!=0)goto fail;
	if(internal_msi&&(r=rk_pcie_setup_msi(pcie))!=0)goto fail;
	if((r=rk_pcie_start_link(pcie))!=0){
		dev_warn(dev,"PCIe link did not come up");
		goto fail;
	}
	if((r=pci_register_host_bridge(&pcie->host))!=0)goto fail;
	pcie->host_registered=true;
	dev_info(
		dev,"Rockchip DWC PCIe Gen%u x%u domain %u, buses %u-%u",
		pcie->max_link_speed?:1U,pcie->num_lanes,pcie->host.domain.number,pcie->host.bus_start,pcie->host.bus_end
	);
	return 0;
fail:
	cleanup=rk_pcie_release(pcie);
	return cleanup?:r?:EIO;
}

static int rockchip_dw_pcie_remove(device*dev){
	rockchip_dw_pcie*pcie;
	int r;
	if(unlikely(!dev||!(pcie=dev->data)))return EINVAL;
	if(pcie->host_registered){
		if((r=pci_unregister_host_bridge(&pcie->host))!=0)return r;
		pcie->host_registered=false;
	}
	return rk_pcie_release(pcie);
}

static const of_match rockchip_dw_pcie_of_match[]={
	{"rockchip,rk3528-pcie",NULL},
	{"rockchip,rk3562-pcie",NULL},
	{"rockchip,rk3568-pcie",NULL},
	{"rockchip,rk3576-pcie",NULL},
	{"rockchip,rk3588-pcie",NULL},
	{NULL,NULL},
};

static driver rockchip_dw_pcie_driver={
	.id="rockchip-dw-pcie",
	.name="Rockchip DesignWare PCIe root complex",
	.type=DRIVER_BUS,
	.data_size=sizeof(rockchip_dw_pcie),
	.probe=rockchip_dw_pcie_probe,
	.remove=rockchip_dw_pcie_remove,
	.of=(of_match*)rockchip_dw_pcie_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rockchip_dw_pcie_driver);
