/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm GLINK remoteproc subdevice integration, derived from Linux
 * drivers/remoteproc/qcom_common.c.
 */

#define TAG "qcom-rproc-glink"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/soc/qcom/glink.h>
#include"qcom-ssr.h"

static qcom_rproc_glink*glink_from_subdev(remoteproc_subdev*subdevice){
	return container_of(subdevice,qcom_rproc_glink,subdev);
}

static int qcom_glink_subdev_start(remoteproc_subdev*subdevice){
	qcom_rproc_glink*glink=glink_from_subdev(subdevice);
	if(unlikely(!glink->parent||!glink->node))return EINVAL;
	if(glink->edge)return EALREADY;
	dev_debug(glink->parent,
		 "starting GLINK %s edge with remote PID %u",
		 glink->ssr_name ?: "edge", glink->remote_pid);
	if(glink->remote_pid)
		glink->edge=qcom_glink_smem_register_for_remote(
			glink->parent,glink->node,glink->remote_pid
		);
	else glink->edge=qcom_glink_smem_register(glink->parent,glink->node);
	if (!glink->edge)
		return errno ?: EIO;
	dev_info(glink->parent,
		 "GLINK %s edge registered with remote PID %u",
		 glink->ssr_name ?: "edge", glink->remote_pid);
	return 0;
}

static int qcom_glink_subdev_stop(remoteproc_subdev*subdevice,bool crashed){
	qcom_rproc_glink*glink=glink_from_subdev(subdevice);
	int r;
	(void)crashed;
	if(!glink->edge)return 0;
	if((r=qcom_glink_smem_unregister(glink->edge))!=0)return r;
	glink->edge=NULL;
	return 0;
}

static void qcom_glink_subdev_unprepare(remoteproc_subdev*subdevice){
	qcom_rproc_glink*glink=glink_from_subdev(subdevice);
	uint32_t remote_pid=glink->remote_pid;
	int r;
	qcom_glink_ssr_notify(glink->ssr_name);
	if(glink->edge){
		r=qcom_glink_smem_unregister(glink->edge);
		if(r){
			dev_warn(glink->parent,"failed to unprepare GLINK edge: %s",strerror(r));
			return;
		}
		glink->edge=NULL;
	}
	/* Unprepare follows the stop, as UEFI resets the edge after PAS shutdown. */
	if(!remote_pid&&of_read_u32(glink->node,"qcom,remote-pid",&remote_pid)!=0)return;
	if((r=qcom_glink_smem_reset(remote_pid))!=0)
		dev_warn(glink->parent,"failed to reset GLINK edge of remote PID %u: %s",remote_pid,strerror(r));
}

static bool glink_property_equals(
	fdt tree,int node,const char*property,const char*value
){
	const char*found;
	int length=0;
	if(!tree||node<0||!property||!value)return false;
	found=fdt_getprop(tree,node,property,&length);
	return found&&length>0&&memchr(found,0,(size_t)length)&&
		strcmp(found,value)==0;
}

static int glink_remote_pid(const char*edge){
	if(!edge)return 0;
	if(strcmp(edge,"mpss")==0)return 1;
	if(strcmp(edge,"lpass")==0)return 2;
	if(strcmp(edge,"dsps")==0)return 3;
	if(strcmp(edge,"cdsp")==0)return 5;
	if(strcmp(edge,"spss")==0)return 9;
	return 0;
}

static int glink_find_downstream_edge(
	fdt tree,int owner,const char*ssr_name,int*out,uint32_t*remote_pid
){
	char edge_name[32]={0};
	const char*edge;
	int sibling,ssr=-1,length;
	if(out)*out=-FDT_ERR_NOTFOUND;
	if(remote_pid)*remote_pid=0;
	if(!tree||owner<0||!ssr_name||!out||!remote_pid)return EINVAL;
	sibling=fdt_parent_offset(tree,owner);
	if(sibling<0)return ENOENT;
	for(sibling=fdt_first_subnode(tree,sibling);sibling>=0;
		sibling=fdt_next_subnode(tree,sibling)){
		if(fdt_node_check_compatible(tree,sibling,"qcom,glink_ssr")!=0)
			continue;
		if(
			!glink_property_equals(tree,sibling,"label",ssr_name)&&
			!glink_property_equals(tree,sibling,"qcom,edge",ssr_name)
		)continue;
		ssr=sibling;
		break;
	}
	if(ssr<0)return ENOENT;
	edge=fdt_getprop(tree,ssr,"qcom,edge",&length);
	if(edge&&length>0&&memchr(edge,0,(size_t)length))
		strlcpy(edge_name,edge,sizeof(edge_name));
	if(!edge_name[0])strlcpy(edge_name,ssr_name,sizeof(edge_name));
	sibling=fdt_parent_offset(tree,owner);
	for(sibling=fdt_first_subnode(tree,sibling);sibling>=0;
		sibling=fdt_next_subnode(tree,sibling)){
		uint32_t pid=0;
		if(fdt_node_check_compatible(
			tree,sibling,"qcom,glink-smem-native-xprt"
		)!=0||!glink_property_equals(tree,sibling,"label",edge_name))
			continue;
		if(!fdt_is_enabled(tree,sibling))return ENODEV;
		if(fdt_getprop_u32(tree,sibling,"qcom,remote-pid",0,&pid)!=0)
			pid=(uint32_t)glink_remote_pid(edge_name);
		if(!pid)return ENODEV;
		*out=sibling,*remote_pid=pid;
		return 0;
	}
	return ENOENT;
}

int qcom_glink_remoteproc_init(
	remoteproc*rproc,qcom_rproc_glink*subdevice,const char*ssr_name
){
	fdt tree;
	of_node*node;
	int child,r;
	uint32_t remote_pid=0;
	if(unlikely(!rproc||!rproc->dev||!subdevice))return EINVAL;
	if(subdevice->added||subdevice->subdev.added)return EEXIST;
	tree=of_node_get_fdt(&rproc->dev->of);
	if(!tree)return ENODEV;
	child=fdt_subnode_offset(tree,rproc->dev->of.node,"glink-edge");
	if(child==-FDT_ERR_NOTFOUND&&ssr_name)
		r=glink_find_downstream_edge(
			tree,rproc->dev->of.node,ssr_name,&child,&remote_pid
		);
	else r=child<0?child:0;
	if (child == -FDT_ERR_NOTFOUND || r == ENOENT || r == ENODEV) {
		dev_info(rproc->dev,
			 "no GLINK %s downstream edge found in device tree",
			 ssr_name ?: "edge");
		return 0;
	}
	if(child<0)return EINVAL;
	if (!fdt_is_enabled(tree, child)) {
		dev_info(rproc->dev, "GLINK %s edge is disabled",
			 ssr_name ?: "edge");
		return 0;
	}
	if(!remote_pid&&fdt_getprop_u32(
		tree,child,"qcom,remote-pid",0,&remote_pid
	)!=0)remote_pid=0;
	if(!(node=zalloc(sizeof(*node))))return ENOMEM;
	*node=(of_node){.fdt=rproc->dev->of.fdt,.node=child};
	memzero(subdevice,sizeof(*subdevice));
	subdevice->parent=rproc->dev,subdevice->node=node;
	subdevice->ssr_name=ssr_name,subdevice->remote_pid=remote_pid;
	subdevice->subdev.start=qcom_glink_subdev_start;
	subdevice->subdev.stop=qcom_glink_subdev_stop;
	subdevice->subdev.unprepare=qcom_glink_subdev_unprepare;
	if((r=remoteproc_add_subdev(rproc,&subdevice->subdev))!=0){
		free(node);
		memzero(subdevice,sizeof(*subdevice));
		return r;
	}
	subdevice->added=true;
	dev_debug(rproc->dev,
		 "GLINK %s edge attached as remoteproc subdevice (remote PID %u)",
		 ssr_name ?: "edge", remote_pid);
	return 0;
}

int qcom_glink_remoteproc_deinit(remoteproc*rproc,qcom_rproc_glink*subdevice){
	int r;
	if(unlikely(!rproc||!subdevice))return EINVAL;
	if(subdevice->subdev.added&&(r=remoteproc_remove_subdev(rproc,&subdevice->subdev))!=0)return r;
	if(subdevice->edge){
		if((r=qcom_glink_smem_unregister(subdevice->edge))!=0)return r;
		subdevice->edge=NULL;
	}
	free(subdevice->node);
	memzero(subdevice,sizeof(*subdevice));
	return 0;
}
