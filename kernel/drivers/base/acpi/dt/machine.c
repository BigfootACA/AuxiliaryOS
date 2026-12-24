/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Facts the machine description states and the device tree does not. They are
 * read from the embedded set with the tree alone, so the host tool and the
 * kernel's provider publish the same tables.
 */

#include"acpi-dt.h"
#include<kernel/firmware/machine-description.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/cmdline.h>
#endif

extern const uint8_t machine_embedded_data[];
extern const uint64_t machine_embedded_size;

static bool machine_select(const void*fdt,struct machine_description_selection*selection){
	const char*name=NULL;
#ifndef ACPI_DT_HOST
	char board[CMDLINE_VALUE_MAX];
	name=firmware_board_name(board,sizeof(board));
#endif
	return !machine_description_select(machine_embedded_data,(size_t)machine_embedded_size,fdt,name,selection,NULL);
}

/* The enabled live node an entry stands for, or a negative error. */
static int machine_target(const void*fdt,const struct machine_description_selection*selection,int entry){
	const void*blob=selection->blob;
	const char*match=fdt_getprop(blob,entry,"match",NULL),*name;
	int node=-FDT_ERR_NOTFOUND;
	if(match){
		size_t i=0;
		while(i<selection->fitted_count&&strcmp(selection->fitted[i],match))i++;
		if(i==selection->fitted_count)return -FDT_ERR_NOTFOUND;
	}
	if((name=fdt_getprop(blob,entry,"target-path",NULL)))node=fdt_path_offset(fdt,name);
	else if((name=fdt_getprop(blob,entry,"target-compatible",NULL))){
		node=fdt_node_offset_by_compatible(fdt,-1,name);
		if(node>=0&&fdt_node_offset_by_compatible(fdt,node,name)>=0)return -FDT_ERR_NOTFOUND;
	}
	return node>=0&&acpi_dt_is_enabled(fdt,node)?node:-FDT_ERR_NOTFOUND;
}

bool acpi_dt_described_serdev(const void*fdt,const char*compatible,acpi_dt_described_child*result){
	struct machine_description_selection selection;
	int entry;
	if(!machine_select(fdt,&selection))return false;
	const void*blob=selection.blob;
	int devices=fdt_path_offset(blob,"/devices");
	if(devices<0)return false;
	fdt_for_each_subnode(entry,blob,devices){
		int container=fdt_subnode_offset(blob,entry,"serdev-children"),child;
		if(container<0)continue;
		fdt_for_each_subnode(child,blob,container){
			if(fdt_node_check_compatible(blob,child,compatible))continue;
			int parent=machine_target(fdt,&selection,entry);
			if(parent<0)continue;
			*result=(acpi_dt_described_child){.blob=blob,.node=child,.parent=parent};
			return true;
		}
	}
	return false;
}

int acpi_dt_described_reference(const void*fdt,const acpi_dt_described_child*child,const char*property){
	const char*path=fdt_getprop(child->blob,child->node,property,NULL);
	int node=path?fdt_path_offset(fdt,path):-FDT_ERR_NOTFOUND;
	return node>=0&&acpi_dt_is_enabled(fdt,node)?node:-FDT_ERR_NOTFOUND;
}

int acpi_dt_described_number(const void*blob,int node,const char*property,uint32_t*value){
	int length;
	const uint32_t*cell=fdt_getprop(blob,node,property,&length);
	if(!cell)return ENOENT;
	if(length!=(int)sizeof(*cell))return EINVAL;
	*value=fdt32_to_cpu(*cell);
	return 0;
}

static bool panel_dimension(const void*fdt,int panel,const char*name,const char*vendor,uint64_t*value){
	return (!acpi_dt_get_integer(fdt,panel,name,value)||!acpi_dt_get_integer(fdt,panel,vendor,value))&&*value;
}

bool acpi_dt_panel_size(const void*fdt,int panel,uint64_t*width,uint64_t*height){
	struct machine_description_selection selection;
	int entry;
	*width=*height=0;
	if(panel<0)return false;
	bool wide=panel_dimension(fdt,panel,"width-mm","qcom,mdss-pan-physical-width-dimension",width);
	bool high=panel_dimension(fdt,panel,"height-mm","qcom,mdss-pan-physical-height-dimension",height);
	if(wide&&high)return true;
	/* The two are one fact: a tree that states half of it is not completed. */
	if(wide||high||!machine_select(fdt,&selection))return false;
	const void*blob=selection.blob;
	int devices=fdt_path_offset(blob,"/devices");
	if(devices<0)return false;
	fdt_for_each_subnode(entry,blob,devices){
		if(machine_target(fdt,&selection,entry)!=panel)continue;
		uint32_t w=0,h=0;
		int no_width=acpi_dt_described_number(blob,entry,"width-mm",&w),no_height=acpi_dt_described_number(blob,entry,"height-mm",&h);
		if(no_width==EINVAL||no_height==EINVAL){
			acpi_dt_warn("the description %s has a malformed panel size",fdt_get_name(blob,entry,NULL));
			return false;
		}
		if(no_width||no_height)continue;
		*width=w;
		*height=h;
		return w&&h;
	}
	return false;
}
