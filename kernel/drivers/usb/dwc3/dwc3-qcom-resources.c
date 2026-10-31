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
#include<kernel/core/initdata.h>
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
		qcom_dwc3_compatible(tree,node,"qcom,sdm660-dwc3")||
		qcom_dwc3_compatible(tree,node,"qcom,dwc-usb3-msm");
	/*
	 * Linux gives the QCOM glue priority over the generic DWC3 core
	 * compatible.  A flat node may legitimately list both qcom,snps-dwc3
	 * and snps,dwc3; only an unprefixed node is a wrapper child.
	 */
	if(flat){
		if(qcom_dwc3_child_count(tree,node))RET(EEXIST);
		*kind=QCOM_DWC3_NODE_FLAT;
		return 0;
	}
	if(!wrapper){
		if(child)*kind=QCOM_DWC3_NODE_CHILD;
		return child?0:ENODEV;
	}
	children=qcom_dwc3_child_count(tree,node);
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

static int qcom_dwc3_indexed_name(const char*name,const char*prefix,unsigned*index){
	const char*at;
	unsigned value=0;
	if(!name||!prefix||!index)return EINVAL;
	if(strncmp(name,prefix,strlen(prefix)))return ENOENT;
	at=name+strlen(prefix);
	if(!*at)return ENOENT;
	while(*at){
		if(*at<'0'||*at>'9')return EINVAL;
		if(value>=(UINT_MAX-(unsigned)(*at-'0'))/10U)return EOVERFLOW;
		value=value*10U+(unsigned)(*at++-'0');
	}
	*index=value;
	return 0;
}

static int qcom_dwc3_irq_index(fdt tree,int node,unsigned index,int*irq){
	irq_type type=IRQ_TYPE_NONE;
	of_node of={.fdt=&tree,.node=node};
	unsigned value;
	int r;
	if(unlikely(!tree||node<0||!irq))RET(EINVAL);
	*irq=-1;
	if((r=of_irq_get(&of,(int)index,&value,&type))!=0)return r;
	if(value==IRQ_SPURIOUS)return ENOENT;
	*irq=(int)value;
	return 0;
}

/* Linux reads the wakeup IRQs with platform_get_irq_byname_optional()
 * and only requests the ones that resolved; a missing provider must
 * not keep the controller from binding. */
static void qcom_dwc3_optional_irq_index(fdt tree,int node,unsigned index,int*irq){
	if(qcom_dwc3_irq_index(tree,node,index,irq)!=0)*irq=-1;
}

static void qcom_dwc3_ports_clear(qcom_dwc3_binding*binding){
	if(!binding)return;
	for(unsigned i=0;i<QCOM_DWC3_MAX_PORTS;i++)
		binding->ports[i]=(qcom_dwc3_port){
			.usb2_phy=-1,.usb3_phy=-1,.qusb2_irq=-1,
			.dp_hs_irq=-1,.dm_hs_irq=-1,.ss_irq=-1,
			.speed=USB_SPEED_UNKNOWN,.state=QCOM_DWC3_PORT_UNKNOWN,
		};
	binding->port_count=0;
	binding->usb2_count=0;
	binding->usb3_count=0;
	binding->multiport=false;
}

const qcom_dwc3_power_events*qcom_dwc3_power_events_get(qcom_dwc3_layout layout){
	FOREACH_INITDATA(INITDATA_QCOM_DWC3_POWER_EVENTS,item)
		if(((const qcom_dwc3_power_events*)item.data->value)->layout==layout)
			return item.data->value;
	return NULL;
}

static int qcom_dwc3_parse_phys(fdt tree,int node,qcom_dwc3_binding*binding){
	int count=fdt_stringlist_count(tree,node,"phy-names");
	unsigned ports=0,usb3=0;
	bool single2=false,single3=false,indexed=false;
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<=0)return EINVAL;
	for(int i=0;i<count;i++){
		int length;
		const char*name=fdt_stringlist_get(tree,node,"phy-names",i,&length);
		unsigned port;
		int r;
		if(!name||length<=0)return EINVAL;
		if(!strcmp(name,"usb2-phy")){
			if(single2)return EINVAL;
			single2=true;
			binding->ports[0].have_usb2=true;
			binding->ports[0].usb2_phy=i;
			continue;
		}
		if(!strcmp(name,"usb3-phy")){
			if(single3)return EINVAL;
			single3=true;
			binding->ports[0].have_usb3=true;
			binding->ports[0].usb3_phy=i;
			usb3++;
			continue;
		}
		if(!(r=qcom_dwc3_indexed_name(name,"usb2-",&port))){
			if(port>=QCOM_DWC3_MAX_PORTS||binding->ports[port].have_usb2)return EINVAL;
			indexed=true;
			binding->ports[port].have_usb2=true;
			binding->ports[port].usb2_phy=i;
			if(ports<port+1U)ports=port+1U;
		}else if(r!=ENOENT)return r;
		if(!(r=qcom_dwc3_indexed_name(name,"usb3-",&port))){
			if(port>=QCOM_DWC3_MAX_PORTS||binding->ports[port].have_usb3)return EINVAL;
			indexed=true;
			binding->ports[port].have_usb3=true;
			binding->ports[port].usb3_phy=i;
			if(ports<port+1U)ports=port+1U;
			usb3++;
		}else if(r!=ENOENT)return r;
	}
	if((single2||single3)&&indexed)return EINVAL;
	for(unsigned i=0;i<ports;i++)
		if(!binding->ports[i].have_usb2)return EINVAL;
	if(single2)binding->usb2_count=1;
	if(single3)binding->usb3_count=1;
	if(ports){
		if(binding->multiport&&binding->port_count!=ports)return EINVAL;
		if(!binding->multiport&&ports>1)binding->multiport=true;
		if(!binding->port_count)binding->port_count=ports;
		binding->usb2_count=ports;
		binding->usb3_count=usb3;
	}
	return 0;
}

int qcom_dwc3_ports_parse(
	fdt tree,int node,int phy_node,qcom_dwc3_binding*binding
){
	int dp_index[QCOM_DWC3_MAX_PORTS];
	int dm_index[QCOM_DWC3_MAX_PORTS];
	int ss_index[QCOM_DWC3_MAX_PORTS];
	int qusb2_index[QCOM_DWC3_MAX_PORTS];
	int single_dp=-1,single_dm=-1,single_ss=-1,single_qusb2=-1;
	unsigned dp_count=0,ss_count=0;
	bool single=false,multiport=false;
	int count,r;
	if(unlikely(!tree||node<0||!binding))RET(EINVAL);
	qcom_dwc3_ports_clear(binding);
	binding->metadata_node=node;
	count=fdt_stringlist_count(tree,node,"interrupt-names");
	if(count==-FDT_ERR_NOTFOUND)count=0;
	if(count<0)return EINVAL;
	for(unsigned i=0;i<QCOM_DWC3_MAX_PORTS;i++)
		dp_index[i]=dm_index[i]=ss_index[i]=qusb2_index[i]=-1;
	for(int i=0;i<count;i++){
		int length;
		const char*name=fdt_stringlist_get(tree,node,"interrupt-names",i,&length);
		unsigned port;
		if(!name||length<=0)return EINVAL;
		if(!strcmp(name,"dp_hs_phy_irq")){
			if(single_dp>=0)return EINVAL;
			single_dp=i;
			single=true;
			continue;
		}
		if(!strcmp(name,"dm_hs_phy_irq")){
			if(single_dm>=0)return EINVAL;
			single_dm=i;
			single=true;
			continue;
		}
		if(!strcmp(name,"ss_phy_irq")){
			if(single_ss>=0)return EINVAL;
			single_ss=i;
			single=true;
			continue;
		}
		if(!strcmp(name,"qusb2_phy")){
			if(single_qusb2>=0)return EINVAL;
			single_qusb2=i;
			single=true;
			continue;
		}
		if(!(r=qcom_dwc3_indexed_name(name,"dp_hs_phy_",&port))){
			if(!port||port>QCOM_DWC3_MAX_PORTS||dp_index[port-1U]>=0)return EINVAL;
			dp_index[port-1U]=i;
			multiport=true;
			if(dp_count<port)dp_count=port;
		}else if(r!=ENOENT)return r;
		if(!(r=qcom_dwc3_indexed_name(name,"dm_hs_phy_",&port))){
			if(!port||port>QCOM_DWC3_MAX_PORTS||dm_index[port-1U]>=0)return EINVAL;
			dm_index[port-1U]=i;
			multiport=true;
		}else if(r!=ENOENT)return r;
		if(!(r=qcom_dwc3_indexed_name(name,"ss_phy_",&port))){
			if(!port||port>QCOM_DWC3_MAX_PORTS||ss_index[port-1U]>=0)return EINVAL;
			ss_index[port-1U]=i;
			multiport=true;
		}else if(r!=ENOENT)return r;
		if(!(r=qcom_dwc3_indexed_name(name,"qusb2_phy_",&port))){
			if(!port||port>QCOM_DWC3_MAX_PORTS||qusb2_index[port-1U]>=0)
				return EINVAL;
			qusb2_index[port-1U]=i;
			multiport=true;
		}else if(r!=ENOENT)return r;
	}
	if(single&&multiport)return EINVAL;
	if(multiport){
		if(!dp_count)return EINVAL;
		for(unsigned i=0;i<dp_count;i++)if(dp_index[i]<0||dm_index[i]<0)return EINVAL;
		while(ss_count<dp_count&&ss_index[ss_count]>=0)ss_count++;
		for(unsigned i=ss_count;i<dp_count;i++)if(ss_index[i]>=0)return EINVAL;
		for(unsigned i=dp_count;i<QCOM_DWC3_MAX_PORTS;i++)
			if(qusb2_index[i]>=0)return EINVAL;
		binding->port_count=dp_count;
		binding->multiport=true;
		for(unsigned i=0;i<dp_count;i++){
			qcom_dwc3_port*port=&binding->ports[i];
			qcom_dwc3_optional_irq_index(tree,node,(unsigned)dp_index[i],
				&port->dp_hs_irq);
			qcom_dwc3_optional_irq_index(tree,node,(unsigned)dm_index[i],
				&port->dm_hs_irq);
			if(i<ss_count)qcom_dwc3_optional_irq_index(tree,node,
				(unsigned)ss_index[i],&port->ss_irq);
			if(qusb2_index[i]>=0)qcom_dwc3_optional_irq_index(tree,node,
				(unsigned)qusb2_index[i],&port->qusb2_irq);
			port->have_wake_irqs=port->dp_hs_irq>=0||port->dm_hs_irq>=0||
				port->ss_irq>=0||port->qusb2_irq>=0;
		}
		if(ss_count>dp_count)return EINVAL;
	}else if(single){
		qcom_dwc3_port*port=&binding->ports[0];
		if(single_dp>=0)qcom_dwc3_optional_irq_index(tree,node,
			(unsigned)single_dp,&port->dp_hs_irq);
		if(single_dm>=0)qcom_dwc3_optional_irq_index(tree,node,
			(unsigned)single_dm,&port->dm_hs_irq);
		if(single_ss>=0)qcom_dwc3_optional_irq_index(tree,node,
			(unsigned)single_ss,&port->ss_irq);
		if(single_qusb2>=0)qcom_dwc3_optional_irq_index(tree,node,
			(unsigned)single_qusb2,&port->qusb2_irq);
		port->have_wake_irqs=port->dp_hs_irq>=0||port->dm_hs_irq>=0||
			port->ss_irq>=0||port->qusb2_irq>=0;
		binding->port_count=1;
	}
	if((r=qcom_dwc3_parse_phys(tree,phy_node<0?node:phy_node,binding))!=0)return r;
	if(single&&binding->usb2_count>1)return EINVAL;
	if(!binding->port_count)binding->port_count=1;
	if(!binding->usb2_count)binding->usb2_count=binding->port_count;
	if(!binding->usb3_count&&ss_count)binding->usb3_count=ss_count;
	if(binding->usb3_count>binding->usb2_count)return EINVAL;
	if(ss_count&&binding->usb3_count&&ss_count!=binding->usb3_count)return EINVAL;
	return 0;
}

int qcom_dwc3_port_wake_irqs(
	const qcom_dwc3_port*port,unsigned*irqs,irq_type*types,unsigned*count
){
	unsigned used=0;
	if(unlikely(!port||!irqs||!types||!count))RET(EINVAL);
	/* Linux enables qusb2_phy as a wake source on its own, without
	 * changing its trigger, as soon as the port has that IRQ. */
	if(port->qusb2_irq>=0){
		irqs[used]=port->qusb2_irq;
		types[used++]=IRQ_TYPE_NONE;
	}
	if(port->speed==USB_SPEED_LOW){
		if(port->dm_hs_irq>=0){
			irqs[used]=port->dm_hs_irq;
			types[used++]=IRQ_TYPE_EDGE_FALLING;
		}
	}else if(port->speed==USB_SPEED_HIGH||port->speed==USB_SPEED_FULL){
		if(port->dp_hs_irq>=0){
			irqs[used]=port->dp_hs_irq;
			types[used++]=IRQ_TYPE_EDGE_FALLING;
		}
	}else{
		if(port->dp_hs_irq>=0){
			irqs[used]=port->dp_hs_irq;
			types[used++]=IRQ_TYPE_EDGE_RISING;
		}
		if(port->dm_hs_irq>=0){
			irqs[used]=port->dm_hs_irq;
			types[used++]=IRQ_TYPE_EDGE_RISING;
		}
	}
	*count=used;
	return used?0:ENOENT;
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
	if(layout==QCOM_DWC3_LAYOUT_VENDOR){
		primary=qcom_dwc3_named_resource(parent,"core_base");
		if(!primary)return ENODEV;
	}else{
		/* Linux maps resource zero as the QSCRATCH window without
		 * requiring an exact size; only its first page is used. */
		if(!parent->res)return EPROBE_DEFER;
		if(parent->res->length<QCOM_DWC3_QSCRATCH_SIZE)return ERANGE;
		primary=parent->res;
	}
	if((r=qcom_dwc3_window_init(primary,&binding->core))!=0)return r;
	if(layout==QCOM_DWC3_LAYOUT_LEGACY){
		if((r=qcom_dwc3_subwindow(binding->core,0,QCOM_DWC3_QSCRATCH_SIZE,
			&binding->qscratch))!=0)return r;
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
	/* Linux maps resource zero and locates QSCRATCH inside that window. */
	primary=dev->res;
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
	if(kind==QCOM_DWC3_NODE_FLAT){
		if((r=qcom_dwc3_flat_setup(dev,binding))!=0)return r;
		return qcom_dwc3_ports_parse(tree,dev->of.node,dev->of.node,binding);
	}
	if(kind==QCOM_DWC3_NODE_WRAPPER){
		layout=qcom_dwc3_compatible(tree,dev->of.node,"qcom,dwc-usb3-msm")?
			QCOM_DWC3_LAYOUT_VENDOR:QCOM_DWC3_LAYOUT_LEGACY;
		if((r=qcom_dwc3_wrapper_setup(dev,layout,binding))!=0)return r;
		return qcom_dwc3_ports_parse(tree,dev->of.node,binding->child,binding);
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
	if((r=qcom_dwc3_controller_irq(tree,dev->of.node,"dwc_usb3",
		&binding->controller_irq))!=0)return r;
	return qcom_dwc3_ports_parse(tree,parent_node,dev->of.node,binding);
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
		binding->vbus_override_valid=false;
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
	/* The registers no longer match the cache after a failed write or a
	 * rejected readback, so the next role transition must read them again. */
	binding->vbus_override_valid=false;
	rollback_hs=qcom_dwc3_update_bits(binding,QSCRATCH_HS_PHY_CTRL,
		hs_old&hs_mask,(~hs_old)&hs_mask);
	rollback_ss=qcom_dwc3_update_bits(binding,QSCRATCH_SS_PHY_CTRL,
		ss_old&ss_mask,(~ss_old)&ss_mask);
	return rollback_hs?:rollback_ss?:original;
}

#endif
