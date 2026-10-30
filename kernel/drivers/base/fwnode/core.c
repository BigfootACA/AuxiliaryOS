/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/core/fwnode.h>

int device_fwnode(device*dev,struct fwnode*node){
	if(!dev||!node)return EINVAL;
	if(dev->acpi){
		*node=(struct fwnode){.type=FWNODE_ACPI,.acpi=dev->acpi};
		return 0;
	}
	if(of_node_get_fdt(&dev->of)){
		*node=(struct fwnode){.type=FWNODE_OF,.of=&dev->of};
		return 0;
	}
	*node=(struct fwnode){0};
	return ENOENT;
}

bool fwnode_is_available(const struct fwnode*node){
	if(!node)return false;
	switch(node->type){
		case FWNODE_OF:return node->of&&of_is_enabled(node->of);
		case FWNODE_ACPI:return node->acpi&&node->acpi->present;
		default:return false;
	}
}

int fwnode_property_type(
	const struct fwnode*node,const char*name,enum acpi_property_type*type
){
	if(!node||!name||!type)return EINVAL;
	if(node->type==FWNODE_ACPI)return acpi_device_property_type(node->acpi,name,type);
	return ENOTSUP;
}
