/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm DesignWare PCIe downstream bridge, PERST, and PHY topology. */

#include "qcom-dw-pcie.h"

static bool qcom_pcie_node_is_bridge(fdt tree,int node){
	const char*type=fdt_getprop(tree,node,"device_type",NULL);
	return (type&&strcmp(type,"pci")==0)||fdt_node_check_compatible(tree,node,"pciclass,0604")==0;
}

static device*qcom_pcie_node_consumer(qcom_pcie*pcie,int node){
	device*consumer;
	for(unsigned i=0;i<pcie->consumer_count;i++)
		if(pcie->consumers[i].of.node==node)return &pcie->consumers[i];
	if(pcie->consumer_count>=QCOM_PCIE_MAX_CONSUMERS){
		errno=E2BIG;
		return NULL;
	}
	consumer=&pcie->consumers[pcie->consumer_count++];
	memzero(consumer,sizeof(*consumer));
	consumer->parent=pcie->dev;
	consumer->status=DEVICE_STARTED;
	consumer->of.fdt=pcie->dev->of.fdt;
	consumer->of.node=node;
	snprintf(consumer->id,sizeof(consumer->id),"qcom-pcie-node-%u",pcie->consumer_count-1U);
	return consumer;
}

static int qcom_pcie_add_perst(qcom_pcie*pcie,device*consumer,const char*name,bool legacy_active_low){
	gpio_desc*desc;
	int r;
	if(pcie->perst_count>=QCOM_PCIE_MAX_PERST)return E2BIG;
	errno=0;
	desc=gpiod_get_optional(consumer,name,0);
	if(!desc){
		r=errno;
		if(!r)return 0;
		return qcom_pcie_resource_error(pcie,"GPIO lookup",name,r);
	}
	if((r=gpiod_request(desc,"qcom-pcie-perst"))!=0){
		gpiod_put(desc);
		return qcom_pcie_resource_error(pcie,"GPIO request",name,r);
	}
	if((r=gpiod_direction_output(desc,!legacy_active_low))!=0){
		gpiod_put(desc);
		return qcom_pcie_resource_error(pcie,"GPIO direction",name,r);
	}
	pcie->perst[pcie->perst_count]=desc;
	pcie->perst_legacy_active_low[pcie->perst_count++]=legacy_active_low;
	return 0;
}

static int qcom_pcie_parse_bridge_perst(qcom_pcie*pcie,fdt tree,int node,unsigned depth){
	device*consumer;
	int child;
	int r;
	if(depth>16U)return ELOOP;
	if(fdt_getprop(tree,node,"reset-gpios",NULL)){
		consumer=qcom_pcie_node_consumer(pcie,node);
		if(!consumer)return errno?:ENOMEM;
		if((r=qcom_pcie_add_perst(pcie,consumer,"reset",false))!=0)return r;
	}
	fdt_for_each_subnode(child,tree,node){
		if(!fdt_is_enabled(tree,child)||!qcom_pcie_node_is_bridge(tree,child))continue;
		if((r=qcom_pcie_parse_bridge_perst(pcie,tree,child,depth+1U))!=0)return r;
	}
	return 0;
}

static int qcom_pcie_add_port(qcom_pcie*pcie,device*consumer,const char*name){
	qcom_pcie_port*port;
	phy_configure_opts_pcie opts;
	phy*lane;
	int r;
	if(pcie->port_count>=QCOM_PCIE_MAX_PORTS)return E2BIG;
	if(name)lane=phy_get(consumer,name);
	else lane=phy_get(consumer,NULL);
	if(!lane)return qcom_pcie_resource_error(pcie,"PHY lookup",name?:"phys",errno?:EPROBE_DEFER);
	port = &pcie->ports[pcie->port_count++];
	port->lane=lane;
	port->lanes=pcie->num_lanes;
	opts=(phy_configure_opts_pcie){.lanes=port->lanes};
	r=phy_configure(lane,&opts);
	if(r)
		return qcom_pcie_resource_error(pcie,"PHY configure",name?:"phys",r);
	r = phy_init(lane);
	if (r)
		return qcom_pcie_resource_error(pcie,"PHY init",name?:"phys",r);
	port->initialized=true;
	return 0;
}

int qcom_pcie_parse_ports(qcom_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	int node;
	int r;
	fdt_for_each_subnode(node,tree,pcie->dev->of.node){
		device*consumer;
		if(!fdt_is_enabled(tree,node)||!qcom_pcie_node_is_bridge(tree,node))continue;
		if(fdt_getprop(tree,node,"phys",NULL)){
			consumer=qcom_pcie_node_consumer(pcie,node);
			if(!consumer)return errno?:ENOMEM;
			if((r=qcom_pcie_add_port(pcie,consumer,NULL))!=0)return r;
		}
		if((r=qcom_pcie_parse_bridge_perst(pcie,tree,node,0))!=0)return r;
	}
	if(!pcie->port_count&&qcom_pcie_property_present(pcie,"phys"))
		if((r=qcom_pcie_add_port(pcie,pcie->dev,"pciephy"))!=0)return r;
	if(qcom_pcie_property_present(pcie,"perst-gpios")){
		if((r=qcom_pcie_add_perst(pcie,pcie->dev,"perst",false))!=0)return r;
	}else if(qcom_pcie_property_present(pcie,"perst-gpio")){
		if((r=qcom_pcie_add_perst(pcie,pcie->dev,"perst",true))!=0)return r;
	}else if(pcie->cfg->downstream_binding)return ENODEV;
	return 0;
}
