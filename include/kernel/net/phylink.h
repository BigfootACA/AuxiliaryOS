/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NET_PHYLINK_H
#define _KERNEL_NET_PHYLINK_H
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/net/phy.h>

typedef struct phylink phylink;
typedef struct phylink_pcs phylink_pcs;
typedef struct phylink_config phylink_config;
typedef struct phylink_link_state phylink_link_state;
typedef struct phylink_mac_ops phylink_mac_ops;
typedef struct phylink_pcs_ops phylink_pcs_ops;

struct phylink_link_state{
	phy_interface_t interface;
	int speed;
	int duplex;
	bool link;
	bool an_enabled;
	bool an_complete;
	bool pause;
	bool asym_pause;
};

struct phylink_config{
	struct device*dev;
	struct net_device*netdev;
	void(*get_fixed_state)(phylink_config*config,phylink_link_state*state);
};

struct phylink_pcs_ops{
	int(*pcs_validate)(phylink_pcs*pcs,phylink_link_state*state);
	int(*pcs_config)(phylink_pcs*pcs,const phylink_link_state*state);
	void(*pcs_get_state)(phylink_pcs*pcs,phylink_link_state*state);
	int(*pcs_an_restart)(phylink_pcs*pcs);
	void(*pcs_link_up)(phylink_pcs*pcs,const phylink_link_state*state);
};

struct phylink_pcs{
	const phylink_pcs_ops*ops;
	void*private;
	bool poll;
};

struct phylink_mac_ops{
	int(*validate)(void*private,phylink_link_state*state);
	int(*mac_prepare)(void*private,phy_interface_t interface);
	void(*mac_config)(void*private,const phylink_link_state*state);
	int(*mac_finish)(void*private,phy_interface_t interface);
	void(*mac_link_down)(void*private,const phylink_link_state*state);
	void(*mac_link_up)(void*private,const phylink_link_state*state);
};

extern phylink*phylink_create(
	const phylink_config*config,phy_interface_t interface,
	const phylink_mac_ops*ops,void*private
);
extern void phylink_destroy(phylink*link);
extern int phylink_set_pcs(phylink*link,phylink_pcs*pcs);
extern int phylink_connect_phy(phylink*link,phy_device*phydev);
extern int phylink_of_phy_connect(phylink*link,mii_bus*bus);
extern void phylink_disconnect_phy(phylink*link);
extern int phylink_start(phylink*link);
extern void phylink_stop(phylink*link);
extern int phylink_suspend(phylink*link);
extern int phylink_resume(phylink*link);
extern int phylink_an_restart(phylink*link);
extern void phylink_mac_change(phylink*link,bool up);

#endif
