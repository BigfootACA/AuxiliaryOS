// SPDX-License-Identifier: GPL-2.0
/* Derived from Linux dwmac-tc956x.c, Copyright 2026 RISCstar Solutions. */
#define TAG "tc956x-mac"
#include "tc956x.h"
#include<kernel/storage/eeprom.h>

int tc956x_mac_encode(void*context,dma_addr_t address,size_t length,dma_addr_t*out){
	(void)context;
	if(!out||!length)return EINVAL;
	if(address>TC956X_DMA_MASK||length-1>TC956X_DMA_MASK-address)return ERANGE;
	*out=address+TC956X_SLV00_SRC_ADDR;
	return 0;
}

static int tc956x_phy_reset(struct tc956x_mac*mac){
	of_node phy;
	uint32_t phandle,assert_us=0,deassert_us=0;
	int r;
	const char*property=of_read_bool(&mac->firmware,"phy-handle")?"phy-handle":"phy";
	if(!of_read_bool(&mac->firmware,property))return 0;
	if(of_read_u32(&mac->firmware,property,&phandle)||
	   of_find_node_by_phandle(&mac->firmware,phandle,&phy))return EINVAL;
	if(!of_is_enabled(&phy))return ENODEV;
	if(of_read_bool(&phy,"reset-assert-us")&&
	   of_read_u32(&phy,"reset-assert-us",&assert_us))return EINVAL;
	if(of_read_bool(&phy,"reset-deassert-us")&&
	   of_read_u32(&phy,"reset-deassert-us",&deassert_us))return EINVAL;
	if(assert_us>1000000||deassert_us>1000000)return ERANGE;
	mac->phy_reset=gpiod_get_optional_from_node(mac->priv.dev,&phy,"reset",0);
	if(!mac->phy_reset)return errno==ENODEV?0:errno;
	if((r=gpiod_request(mac->phy_reset,"phy-reset"))!=0)return r;
	if((r=gpiod_direction_output(mac->phy_reset,true))!=0)return r;
	if(assert_us)task_msleep((assert_us+999)/1000);
	if((r=gpiod_set_value(mac->phy_reset,false))!=0)return r;
	if(deassert_us)task_msleep((deassert_us+999)/1000);
	return 0;
}

int tc956x_setup(stmmac_priv*priv){
	struct tc956x_mac*mac=priv->plat->private;
	const regmap_config config={
		.reg_bits=32,.val_bits=32,.reg_stride=4,.max_register=0x3fc,
	};
	int r;
	if((r=tc956x_port_enable(mac))!=0)return r;
	mac->pcs_map=regmap_init_mmio(priv->dev,mac->port+TC956X_XPCS,0x400,&config);
	if(!mac->pcs_map)return errno?errno:ENOMEM;
	mac->pcs=xpcs_regmap_mdiobus_create(priv->dev,mac->pcs_map,true);
	if(!mac->pcs)return errno?errno:ENOMEM;
	return tc956x_phy_reset(mac);
}

static int tc956x_post_reset(stmmac_priv*priv){
	struct tc956x_mac*mac=priv->plat->private;
	int speed=mac->interface==PHY_INTERFACE_MODE_USXGMII?SPEED_10000:
		mac->interface==PHY_INTERFACE_MODE_2500BASEX?SPEED_2500:SPEED_1000;
	mac->configured=false;
	return tc956x_port_link(priv,speed);
}

int tc956x_teardown(stmmac_priv*priv){
	struct tc956x_mac*mac=priv->plat->private;
	int r,error=0;
	if((r=xpcs_regmap_mdiobus_destroy(&mac->pcs))!=0)return r;
	if(mac->pcs_map){
		error=regmap_exit(mac->pcs_map);
		if(!error)mac->pcs_map=NULL;
	}
	if((r=tc956x_port_disable(mac))!=0&&!error)error=r;
	gpiod_put(mac->phy_reset);
	mac->phy_reset=NULL;
	return error;
}

int tc956x_mac_address(struct tc956x_mac *mac, device *dev, pci_dev *pci,
		       uint8_t *address, bool *supplied)
{
	nvmem_cell*cell;
	fdt tree=of_node_get_fdt(&mac->firmware);
	const uint8_t*value;
	const char*names[]={"mac-address","local-mac-address"};
	int length,r;
	*supplied=false;
	for(unsigned i=0;i<ARRAYLEN(names);i++){
		value=fdt_getprop(tree,mac->firmware.node,names[i],&length);
		if(value&&length==ETH_ALEN&&ethernet_address_valid(value)){
			memcpy(address,value,ETH_ALEN);
			*supplied=true;
			return 0;
		}
	}
	r=ethernet_boot_address(pci,address);
	if(r!=ENOENT){
		*supplied=!r;
		return r;
	}
	if(!of_read_bool(&mac->firmware,"nvmem-cells"))return 0;
	cell=of_nvmem_cell_get(&mac->firmware,"mac-address");
	if(!cell)return errno?errno:ENODEV;
	r=nvmem_cell_size(cell)==ETH_ALEN?
		nvmem_cell_read_buf(cell,address,ETH_ALEN):EINVAL;
	nvmem_cell_put(cell);
	if(r)return r;
	if(!mac->mac_cell_logged){
		dev_debug(dev,"nvmem MAC raw %02x:%02x:%02x:%02x:%02x:%02x (6 bytes)",
			address[0],address[1],address[2],address[3],address[4],address[5]);
		mac->mac_cell_logged=true;
	}
	if (!ethernet_address_valid(address)) {
		if(!ethernet_address_valid(mac->fallback_mac)){
			ethernet_random_address(mac->fallback_mac);
			dev_warn(dev,"invalid nvmem MAC; using random locally administered MAC "
				"%02x:%02x:%02x:%02x:%02x:%02x",
				mac->fallback_mac[0],mac->fallback_mac[1],mac->fallback_mac[2],
				mac->fallback_mac[3],mac->fallback_mac[4],mac->fallback_mac[5]);
		}
		memcpy(address,mac->fallback_mac,ETH_ALEN);
	}
	*supplied=true;
	return 0;
}

static const struct stmmac_dma_config tc956x_dma={
	.tx_fifo_size=8192,.rx_fifo_size=32768,.pbl=32,.pblx8=true,
	.rx_watchdog=0xff,.rx_coal_frames=32,
	.tx_coal_frames=16,
	.axi_read_requests=32,.axi_write_requests=32,.axi_burst_mask=0xfe,
};

static int tc956x_mac_probe(device*dev){
	struct tc956x_mac*mac=dev->data;
	struct stmmac_resources resources={0};
	pci_function_child*child=NULL;
	pci_dev*pci;
	uint8_t address[ETH_ALEN];
	char*mode;
	bool supplied;
	int r;
	if(!mac||mac->lease.function)return EBUSY;
	if((r=tc956x_child_acquire(dev,&tc956x_mac_driver,&mac->lease))!=0)return r;
	mac->res=tc956x_function_resources(mac->lease.function);
	mac->firmware=dev->parent->of;
	if(!of_node_get_fdt(&mac->firmware)||!of_is_enabled(&mac->firmware)){
		r=ENODEV;
		goto fail;
	}
	mode=of_read_string(&mac->firmware,"phy-mode",NULL);
	if(!mode)mode=of_read_string(&mac->firmware,"phy-connection-type",NULL);
	mac->interface=phy_interface_by_name(mode);
	mac->sgmii_plus=mac->interface==PHY_INTERFACE_MODE_SGMII;
	free(mode);
	uint32_t select,rate;
	int speed=mac->interface==PHY_INTERFACE_MODE_USXGMII?SPEED_10000:
		mac->interface==PHY_INTERFACE_MODE_2500BASEX?SPEED_2500:SPEED_1000;
	if((r=tc956x_mac_select(mac->interface,speed,&select,&rate))!=0)goto fail;
	r = pci_function_child_for_callback(dev, &tc956x_mac_driver,
					  PCI_FUNCTION_MAC, &child);
	if (r)
		goto fail;
	pci = pci_function_pci_device(pci_function_child_parent(child));
	r = tc956x_mac_address(mac, dev, pci, address, &supplied);
	if (r)
		goto fail;
	void*port=NULL;
	r=tc956x_sfr_window(mac->lease.function,mac->res->emac_offset,TC956X_PORT_SIZE,&port);
	if(r)goto fail;
	mac->port=port;
	resources.base=port;
	resources.length=TC956X_MAC_SIZE;
	resources.dma_dev=mac->res->dma_dev;
	resources.dma_mask=TC956X_DMA_MASK;
	resources.firmware=mac->firmware;
	resources.mac_address=supplied?address:NULL;
	resources.encode_dma=tc956x_mac_encode;
	resources.irq_count=3;
	const unsigned sources[]={TC956X_IRQ_EVENT,TC956X_IRQ_TX0,TC956X_IRQ_RX0};
	const uint32_t causes[]={STMMAC_IRQ_EVENT|STMMAC_IRQ_FATAL,STMMAC_IRQ_TX,STMMAC_IRQ_RX};
	for(unsigned i=0;i<ARRAYLEN(sources);i++){
		resources.irqs[i].type=IRQ_TYPE_LEVEL_HIGH;
		resources.irqs[i].causes=causes[i];
		r=irq_domain_create_mapping(mac->res->msigen_domain,sources[i],
			IRQ_TYPE_LEVEL_HIGH,&resources.irqs[i].irq);
		if(r)goto fail;
	}
	resources.physical=pci->resource[4].cpu_addr+mac->res->emac_offset;
	mac->plat=(stmmac_platform_data){
		.ops=&stmmac_dwxgmac2_ops,.setup=tc956x_setup,.teardown=tc956x_teardown,
		.post_reset=tc956x_post_reset,
		.fix_mac_speed=tc956x_port_link,.private=mac,.dma_config=&tc956x_dma,
		.csr_clock_rate=125000000,
	};
	r=stmmac_probe_resources(dev,&mac->plat,&resources);
	if(!r||mac->priv.initialized)return r;
fail:
	tc956x_child_release(&mac->lease);
	return r;
}

static int tc956x_mac_remove(device*dev){
	struct tc956x_mac*mac=dev->data;
	int r=stmmac_remove(dev);
	if(!r)tc956x_child_release(&mac->lease);
	return r;
}

static const driver tc956x_mac_child_driver={
	.id="tc956x-mac",.name="Toshiba TC956x Ethernet",.type=DRIVER_GENERIC,
	.data_size=sizeof(struct tc956x_mac),.probe=tc956x_mac_probe,.remove=tc956x_mac_remove,
};

const pci_function_child_driver tc956x_mac_driver={
	.child_driver=&tc956x_mac_child_driver,.role=PCI_FUNCTION_MAC,
};
