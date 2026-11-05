/* SPDX-License-Identifier: GPL-2.0 */
#ifndef STMMAC_TC956X_H
#define STMMAC_TC956X_H

#include "../stmmac.h"
#include<kernel/pci/tc956x.h>
#include<kernel/net/pcs-xpcs.h>
#include<kernel/net/ethernet.h>
#include<linux/if_ether.h>
#include<kernel/connections/gpio.h>
#include<kernel/time/timer.h>

#define TC956X_MAC_SIZE 0x3a00U
#define TC956X_XPCS 0x3a00U
#define TC956X_PMA 0x4000U
#define TC956X_PORT_SIZE 0x6000U

struct tc956x_mac{
	stmmac_priv priv;
	stmmac_platform_data plat;
	struct tc956x_child_lease lease;
	const struct tc956x_resources*res;
	of_node firmware;
	regmap*pcs_map;
	mii_bus*pcs;
	gpio_desc*phy_reset;
	uint8_t*port;
	phy_interface_t interface;
	bool dirty,configured,sgmii_plus;
	uint8_t fallback_mac[ETH_ALEN];
	bool mac_cell_logged;
};

extern int tc956x_mac_encode(void*context,dma_addr_t address,size_t length,dma_addr_t*out);
extern int tc956x_mac_select(phy_interface_t interface,int speed,uint32_t*select,uint32_t*rate);
extern int tc956x_port_enable(struct tc956x_mac*mac);
extern int tc956x_port_disable(struct tc956x_mac*mac);
extern int tc956x_port_link(stmmac_priv*priv,int speed);
extern int tc956x_pcs_config(struct tc956x_mac*mac,phy_interface_t interface);
extern int tc956x_setup(stmmac_priv*priv);
extern int tc956x_teardown(stmmac_priv*priv);
int tc956x_mac_address(struct tc956x_mac *mac, device *dev, pci_dev *pci,
		       uint8_t *address, bool *supplied);

#endif
