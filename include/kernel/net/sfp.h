/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NET_SFP_H
#define _KERNEL_NET_SFP_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef union of_node of_node;
typedef struct sfp_bus sfp_bus;

typedef struct sfp_module_info{
	uint8_t identifier;
	uint8_t connector;
	uint8_t compliance[8];
	uint8_t encoding;
	uint32_t nominal_bitrate_kbps;
	char vendor[17];
	char part[17];
	char revision[5];
	char serial[17];
	char date[9];
	bool diagnostics;
}sfp_module_info;

typedef struct sfp_upstream_ops{
	void(*module_insert)(void*private,const sfp_module_info*info);
	void(*module_remove)(void*private);
	void(*link_change)(void*private,bool link);
}sfp_upstream_ops;

extern sfp_bus*sfp_bus_find(const of_node*node);
extern sfp_bus*sfp_bus_get_by_phandle(of_node*consumer,const char*property);
/* Lookup results are referenced and must be released with sfp_bus_put(). */
extern sfp_bus*sfp_bus_get(sfp_bus*bus);
extern void sfp_bus_put(sfp_bus*bus);
extern int sfp_bus_attach(
	sfp_bus*bus,void*private,const sfp_upstream_ops*ops
);
extern void sfp_bus_detach(sfp_bus*bus);
extern int sfp_bus_start(sfp_bus*bus);
extern void sfp_bus_stop(sfp_bus*bus);
extern bool sfp_bus_link(sfp_bus*bus);
/* Provider-owned teardown: unpublish, join the monitor and drain users. */
extern int sfp_bus_unregister(sfp_bus*bus);
extern int sfp_bus_read_eeprom(
	sfp_bus*bus,uint8_t address,uint8_t offset,void*buffer,size_t length
);

#endif
