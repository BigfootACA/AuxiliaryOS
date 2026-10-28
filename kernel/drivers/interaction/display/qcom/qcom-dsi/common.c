/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM MIPI-DSI common register and property helpers. */

#include"qcom-dsi-host.h"
#include<string.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>

int dsi_supply_load(qcom_dsi*d,const char*name){
	uint32_t version=d->hw_version;
	if(!d->is_6g){
		if(!strcmp(name,"vdda")||!strcmp(name,"vddio"))return 100000;
		return !strcmp(name,"avdd")?10000:0;
	}
	if(version<DSI_6G_VERSION_1_3){
		if(!strcmp(name,"vdd"))return 150000;
		return (!strcmp(name,"vdda")||!strcmp(name,"vddio"))?100000:0;
	}
	if(version==DSI_6G_VERSION_1_3){
		if(!strcmp(name,"vdda")||!strcmp(name,"vddio")||!strcmp(name,"vdd"))return 100000;
		return !strcmp(name,"vcca")?10000:0;
	}
	if(version==DSI_6G_VERSION_1_3_1||version==DSI_6G_VERSION_1_4_2)
		return (!strcmp(name,"vdda")||!strcmp(name,"vddio"))?100000:0;
	if(version==DSI_6G_VERSION_1_4_1){
		if(!strcmp(name,"vdda"))return 18160;
		if(!strcmp(name,"vcca"))return 17000;
		return !strcmp(name,"vddio")?100000:0;
	}
	if(version==DSI_6G_VERSION_2_0){
		if(!strcmp(name,"vdd"))return 367000;
		return !strcmp(name,"vdda")?62800:0;
	}
	if(version==DSI_6G_VERSION_2_1)return !strcmp(name,"vdda")?12560:0;
	if((version>=DSI_6G_VERSION_2_2_1&&version<DSI_6G_VERSION_2_5)||version==DSI_6G_VERSION_2_6)
		return !strcmp(name,"vdda")?21800:0;
	if(version==DSI_6G_VERSION_2_5)return !strcmp(name,"vdda")?8350:0;
	if(version==DSI_6G_VERSION_2_5_1)return !strcmp(name,"vdda")?8300:0;
	if(version==DSI_6G_VERSION_2_7)return !strcmp(name,"vdda")?16800:0;
	if(version>=DSI_6G_VERSION_2_8)return !strcmp(name,"vdda")?16600:0;
	return 0;
}

uint32_t dsi_raw_read(qcom_dsi*d,unsigned reg){
	return mmio_read32(d->raw_base+reg);
}

uint32_t dsi_read(const qcom_dsi*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

void dsi_write(qcom_dsi*d,unsigned reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

bool dsi_property_present(of_node*node,const char*name){
	fdt tree=node?of_node_get_fdt(node):NULL;
	return tree&&fdt_getprop(tree,node->node,name,NULL)!=NULL;
}
