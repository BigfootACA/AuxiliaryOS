/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMD remoteproc subdevice integration. */

#define TAG "qcom-rproc-smd"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/soc/qcom/smd.h>

static qcom_rproc_smd*smd_from_subdev(remoteproc_subdev*subdevice){
	return container_of(subdevice,qcom_rproc_smd,subdev);
}

static int qcom_smd_subdev_start(remoteproc_subdev*subdevice){
	qcom_rproc_smd*smd=smd_from_subdev(subdevice);
	if(unlikely(!smd->parent||!smd->node))return EINVAL;
	if(smd->edge)return EALREADY;
	if(!(smd->edge=qcom_smd_register_edge(smd->parent,smd->node)))
		return errno?:EIO;
	return 0;
}

static int qcom_smd_subdev_stop(remoteproc_subdev*subdevice,bool crashed){
	qcom_rproc_smd*smd=smd_from_subdev(subdevice);
	int r;
	(void)crashed;
	if(!smd->edge)return 0;
	if((r=qcom_smd_unregister_edge(smd->edge))!=0)return r;
	smd->edge=NULL;
	return 0;
}

int qcom_smd_remoteproc_init(remoteproc*rproc,qcom_rproc_smd*subdevice){
	fdt tree;
	of_node*node;
	int child,r;
	if(unlikely(!rproc||!rproc->dev||!subdevice))return EINVAL;
	if(subdevice->added||subdevice->subdev.added)return EEXIST;
	if(!(tree=of_node_get_fdt(&rproc->dev->of)))return ENODEV;
	child=fdt_subnode_offset(tree,rproc->dev->of.node,"smd-edge");
	if(child==-FDT_ERR_NOTFOUND)return 0;
	if(child<0)return EINVAL;
	if(!fdt_is_enabled(tree,child))return 0;
	if(!(node=zalloc(sizeof(*node))))return ENOMEM;
	*node=(of_node){.fdt=rproc->dev->of.fdt,.node=child};
	memzero(subdevice,sizeof(*subdevice));
	subdevice->parent=rproc->dev,subdevice->node=node;
	subdevice->subdev.start=qcom_smd_subdev_start;
	subdevice->subdev.stop=qcom_smd_subdev_stop;
	if((r=remoteproc_add_subdev(rproc,&subdevice->subdev))!=0){
		free(node);
		memzero(subdevice,sizeof(*subdevice));
		return r;
	}
	subdevice->added=true;
	return 0;
}

int qcom_smd_remoteproc_deinit(remoteproc*rproc,qcom_rproc_smd*subdevice){
	int r;
	if(unlikely(!rproc||!subdevice))return EINVAL;
	if(subdevice->edge){
		if((r=qcom_smd_unregister_edge(subdevice->edge))!=0)return r;
		subdevice->edge=NULL;
	}
	if(subdevice->subdev.added&&
	   (r=remoteproc_remove_subdev(rproc,&subdevice->subdev))!=0)return r;
	free(subdevice->node);
	memzero(subdevice,sizeof(*subdevice));
	return 0;
}
