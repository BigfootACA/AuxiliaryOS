/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm DWC3 binding layouts and shared QSCRATCH operations. */

#define TAG "dwc3-qcom"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"dwc3-qcom.h"

#define QSCRATCH_GENERAL_CFG 0x08U
#define QSCRATCH_HS_PHY_CTRL 0x10U
#define QSCRATCH_SS_PHY_CTRL 0x30U
#define PIPE_UTMI_CLK_SEL    BIT(0)
#define PIPE3_PHYSTATUS_SW   BIT(3)
#define PIPE_UTMI_CLK_DIS    BIT(8)
#define UTMI_OTG_VBUS_VALID  BIT(20)
#define LANE0_PWR_PRESENT    BIT(24)
#define SW_SESSVLD_SEL       BIT(28)

static bool qcom_dwc3_compatible(fdt tree,int node,const char*name){
	return fdt_node_check_compatible(tree,node,name)==0;
}

static unsigned qcom_dwc3_child_count(fdt tree,int node){
	int child;
	unsigned count=0;
	fdt_for_each_subnode(child,tree,node)
		if(qcom_dwc3_compatible(tree,child,"snps,dwc3")||
		   qcom_dwc3_compatible(tree,child,"synopsys,dwc3"))count++;
	return count;
}

int qcom_dwc3_node_classify(fdt tree,int node,qcom_dwc3_node_kind*kind){
	bool flat,wrapper,child;
	unsigned children;
	if(unlikely(!tree||!kind||node<0))RET(EINVAL);
	*kind=QCOM_DWC3_NODE_NONE;
	child=qcom_dwc3_compatible(tree,node,"snps,dwc3")||
		qcom_dwc3_compatible(tree,node,"synopsys,dwc3");
	flat=qcom_dwc3_compatible(tree,node,"qcom,snps-dwc3");
	wrapper=qcom_dwc3_compatible(tree,node,"qcom,dwc3")||
		qcom_dwc3_compatible(tree,node,"qcom,sdm845-dwc3")||
		qcom_dwc3_compatible(tree,node,"qcom,dwc-usb3-msm");
	if(child){
		if(flat||wrapper)RET(EEXIST);
		*kind=QCOM_DWC3_NODE_CHILD;
		return 0;
	}
	if(flat&&wrapper)RET(EEXIST);
	if(!flat&&!wrapper)return ENODEV;
	children=qcom_dwc3_child_count(tree,node);
	if(flat){
		if(children)RET(EEXIST);
		*kind=QCOM_DWC3_NODE_FLAT;
		return 0;
	}
	if(children!=1)RET(EINVAL);
	*kind=QCOM_DWC3_NODE_WRAPPER;
	return 0;
}

static device_mem*qcom_dwc3_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static device_mem*qcom_dwc3_named_resource(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	return index<0?NULL:qcom_dwc3_nth_resource(dev,(unsigned)index);
}

static int qcom_dwc3_window_init(device_mem*resource,qcom_dwc3_window*window){
	if(unlikely(!resource||!window))RET(EINVAL);
	if(!resource->length||!resource->base)RET(EINVAL);
	if(resource->length>SIZE_MAX||resource->base>UINTN_MAX)RET(EOVERFLOW);
	if(resource->base>(uint64_t)UINTN_MAX-resource->length)RET(EOVERFLOW);
	*window=(qcom_dwc3_window){
		.resource=resource,
		.base=(uint8_t*)(uintn_t)resource->base,
		.length=(size_t)resource->length,
	};
	return 0;
}

static int qcom_dwc3_subwindow(
	qcom_dwc3_window parent,size_t offset,size_t length,
	qcom_dwc3_window*window
){
	if(unlikely(!window))RET(EINVAL);
	if(offset>parent.length||length>parent.length-offset)RET(ERANGE);
	*window=(qcom_dwc3_window){
		.resource=parent.resource,
		.base=parent.base+offset,
		.length=length,
	};
	return 0;
}

static int qcom_dwc3_controller_irq(fdt tree,int node,const char*special,unsigned*irq){
	irq_type type=IRQ_TYPE_NONE;
	int count,index,r,length;
	if(unlikely(!tree||node<0||!irq))RET(EINVAL);
	*irq=IRQ_SPURIOUS;
	if(!fdt_getprop(tree,node,"interrupts",&length)&&
	   !fdt_getprop(tree,node,"interrupts-extended",&length))return ENOENT;
	count=fdt_stringlist_count(tree,node,"interrupt-names");
	if(count==-FDT_ERR_NOTFOUND)index=0;
	else if(count<=0)return EINVAL;
	else{
		index=special?fdt_stringlist_search(tree,node,"interrupt-names",special):0;
		if(index<0)return ENOENT;
	}
	of_node of={.fdt=&tree,.node=node};
	if((r=of_irq_get(&of,index,irq,&type))!=0)return r;
	return *irq==IRQ_SPURIOUS?ENOENT:0;
}

static int qcom_dwc3_wrapper_setup(
	device*parent,qcom_dwc3_layout layout,qcom_dwc3_binding*binding
){
	device_mem*primary=NULL,*resource;
	fdt tree;
	int child,found=-1;
	int r;
	if(unlikely(!parent||!binding))RET(EINVAL);
	if(!(tree=of_node_get_fdt(&parent->of)))RET(ENODEV);
	binding->layout=layout;
	binding->tree=tree;
	binding->node=parent->of.node;
	if(layout==QCOM_DWC3_LAYOUT_VENDOR)primary=qcom_dwc3_named_resource(parent,"core_base");
	else if(parent->res&&parent->res->length==QCOM_DWC3_QSCRATCH_SIZE)primary=parent->res;
	else return ERANGE;
	if(!primary)return ENODEV;
	if((r=qcom_dwc3_window_init(primary,&binding->core))!=0)return r;
	if(layout==QCOM_DWC3_LAYOUT_LEGACY){
		if(primary->length!=QCOM_DWC3_QSCRATCH_SIZE)return ERANGE;
		binding->qscratch=binding->core;
	}else if((r=qcom_dwc3_subwindow(
		binding->core,QCOM_DWC3_QSCRATCH_OFFSET,QCOM_DWC3_QSCRATCH_SIZE,
		&binding->qscratch
	))!=0)return r;
	for(resource=parent->res;resource;resource=resource->next)
		if(resource!=primary){
			if((r=qcom_dwc3_window_init(resource,&binding->auxiliary))!=0)return r;
			break;
		}
	fdt_for_each_subnode(child,tree,parent->of.node){
		if(!qcom_dwc3_compatible(tree,child,"snps,dwc3")&&
		   !qcom_dwc3_compatible(tree,child,"synopsys,dwc3"))continue;
		if(found>=0)return EINVAL;
		found=child;
	}
	if(found<0)return ENOENT;
	binding->child=found;
	return qcom_dwc3_controller_irq(tree,found,"dwc_usb3",&binding->controller_irq);
}

static int qcom_dwc3_flat_setup(device*dev,qcom_dwc3_binding*binding){
	device_mem*primary=NULL,*resource;
	fdt tree;
	int r;
	if(unlikely(!dev||!binding))RET(EINVAL);
	if(!(tree=of_node_get_fdt(&dev->of)))RET(ENODEV);
	binding->layout=QCOM_DWC3_LAYOUT_FLAT;
	binding->tree=tree;
	binding->node=dev->of.node;
	primary=qcom_dwc3_named_resource(dev,"core");
	if(!primary)primary=dev->res;
	if(!primary)return ENODEV;
	if((r=qcom_dwc3_window_init(primary,&binding->core))!=0)return r;
	if((r=qcom_dwc3_subwindow(
		binding->core,QCOM_DWC3_QSCRATCH_OFFSET,QCOM_DWC3_QSCRATCH_SIZE,
		&binding->qscratch
	))!=0)return r;
	for(resource=dev->res;resource;resource=resource->next)
		if(resource!=primary){
			if((r=qcom_dwc3_window_init(resource,&binding->auxiliary))!=0)return r;
			break;
		}
	return qcom_dwc3_controller_irq(tree,dev->of.node,"dwc_usb3",&binding->controller_irq);
}

int qcom_dwc3_binding_parse(device*dev,qcom_dwc3_binding*binding){
	qcom_dwc3_node_kind kind;
	qcom_dwc3_layout layout;
	device*parent;
	fdt tree;
	int parent_node;
	int r;
	if(unlikely(!dev||!binding))RET(EINVAL);
	memzero(binding,sizeof(*binding));
	if(!(tree=of_node_get_fdt(&dev->of)))RET(ENODEV);
	if((r=qcom_dwc3_node_classify(tree,dev->of.node,&kind))!=0)return r;
	if(kind==QCOM_DWC3_NODE_FLAT)return qcom_dwc3_flat_setup(dev,binding);
	if(kind==QCOM_DWC3_NODE_WRAPPER){
		layout=qcom_dwc3_compatible(tree,dev->of.node,"qcom,dwc-usb3-msm")?
			QCOM_DWC3_LAYOUT_VENDOR:QCOM_DWC3_LAYOUT_LEGACY;
		return qcom_dwc3_wrapper_setup(dev,layout,binding);
	}
	parent_node=fdt_parent_offset(tree,dev->of.node);
	if(parent_node<0)return ENODEV;
	if((r=qcom_dwc3_node_classify(tree,parent_node,&kind))!=0)return r;
	if(kind!=QCOM_DWC3_NODE_WRAPPER)return ENODEV;
	parent=dev->parent;
	if(!parent||parent->of.node!=parent_node)
		parent=device_find_by_node(tree,parent_node);
	if(!parent)return EPROBE_DEFER;
	layout=qcom_dwc3_compatible(tree,parent->of.node,"qcom,dwc-usb3-msm")?
		QCOM_DWC3_LAYOUT_VENDOR:QCOM_DWC3_LAYOUT_LEGACY;
	if((r=qcom_dwc3_wrapper_setup(parent,layout,binding))!=0)return r;
	binding->tree=tree;
	binding->node=dev->of.node;
	binding->child=dev->of.node;
	if((r=qcom_dwc3_window_init(dev->res,&binding->core))!=0)return r;
	return qcom_dwc3_controller_irq(tree,dev->of.node,"dwc_usb3",&binding->controller_irq);
}

static uint32_t qcom_dwc3_read(qcom_dwc3_binding*binding,uint32_t offset){
	if(binding->mmio&&binding->mmio->read)
		return binding->mmio->read(binding->mmio_context,offset);
	return mmio_read32(binding->qscratch.base+offset);
}

static void qcom_dwc3_write(qcom_dwc3_binding*binding,uint32_t offset,uint32_t value){
	if(binding->mmio&&binding->mmio->write)
		binding->mmio->write(binding->mmio_context,offset,value);
	else mmio_write32(binding->qscratch.base+offset,value);
}

static int qcom_dwc3_update_bits(
	qcom_dwc3_binding*binding,uint32_t offset,uint32_t set,uint32_t clear
){
	uint32_t mask=set|clear;
	uint32_t value=qcom_dwc3_read(binding,offset);
	value=(value&~clear)|set;
	qcom_dwc3_write(binding,offset,value);
	if((qcom_dwc3_read(binding,offset)&mask)!=(set&mask))return EIO;
	return 0;
}

int qcom_dwc3_select_utmi_clk(qcom_dwc3_binding*binding){
	int r;
	if(unlikely(!binding||!binding->qscratch.base||
		binding->qscratch.length<QCOM_DWC3_QSCRATCH_SIZE))
		RET(EINVAL);
	if((r=qcom_dwc3_update_bits(binding,QSCRATCH_GENERAL_CFG,PIPE_UTMI_CLK_DIS,0))!=0)return r;
	usleep(100);
	if((r=qcom_dwc3_update_bits(binding,QSCRATCH_GENERAL_CFG,
		PIPE_UTMI_CLK_SEL|PIPE3_PHYSTATUS_SW,0))!=0)return r;
	usleep(100);
	return qcom_dwc3_update_bits(binding,QSCRATCH_GENERAL_CFG,0,PIPE_UTMI_CLK_DIS);
}

int qcom_dwc3_set_vbus_override(qcom_dwc3_binding*binding,bool enabled){
	uint32_t hs_mask=UTMI_OTG_VBUS_VALID|SW_SESSVLD_SEL;
	uint32_t ss_mask=LANE0_PWR_PRESENT;
	uint32_t hs_set=enabled?UTMI_OTG_VBUS_VALID|SW_SESSVLD_SEL:0;
	uint32_t hs_clear=enabled?0:UTMI_OTG_VBUS_VALID|SW_SESSVLD_SEL;
	uint32_t ss_set=enabled?LANE0_PWR_PRESENT:0;
	uint32_t ss_clear=enabled?0:LANE0_PWR_PRESENT;
	uint32_t hs_old,ss_old;
	int original,rollback_hs,rollback_ss,r;
	if(unlikely(!binding||!binding->qscratch.base||
		binding->qscratch.length<QCOM_DWC3_QSCRATCH_SIZE))return EINVAL;
	if(binding->vbus_override_valid&&binding->vbus_override==enabled)return 0;
	hs_old=qcom_dwc3_read(binding,QSCRATCH_HS_PHY_CTRL);
	ss_old=qcom_dwc3_read(binding,QSCRATCH_SS_PHY_CTRL);
	if((r=qcom_dwc3_update_bits(binding,QSCRATCH_SS_PHY_CTRL,ss_set,ss_clear))!=0){
		rollback_ss=qcom_dwc3_update_bits(binding,QSCRATCH_SS_PHY_CTRL,
			ss_old&ss_mask,(~ss_old)&ss_mask);
		return rollback_ss?:r;
	}
	if((r=qcom_dwc3_update_bits(binding,QSCRATCH_HS_PHY_CTRL,hs_set,hs_clear))==0){
		binding->vbus_override=enabled;
		binding->vbus_override_valid=true;
		return 0;
	}
	original=r;
	rollback_hs=qcom_dwc3_update_bits(binding,QSCRATCH_HS_PHY_CTRL,
		hs_old&hs_mask,(~hs_old)&hs_mask);
	rollback_ss=qcom_dwc3_update_bits(binding,QSCRATCH_SS_PHY_CTRL,
		ss_old&ss_mask,(~ss_old)&ss_mask);
	return rollback_hs?:rollback_ss?:original;
}

#endif
