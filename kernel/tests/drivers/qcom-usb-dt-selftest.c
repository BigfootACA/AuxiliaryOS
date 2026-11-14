// SPDX-License-Identifier: LGPL-3.0-or-later

/* Manifest entries come from complete upstream Qualcomm DT roots. */
#define TAG "qcom-usb-dt-test"
#include"../../drivers/usb/dwc3/dwc3-qcom.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-usbc/qcom-qmp-usbc.h"
#include<libfdt.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>

#define QCOM_USB_FIXTURE_DIR "/usb-fixtures"
#define QCOM_USB_MAX_ROWS 192U
#define QCOM_USB_PATH_MAX 192U
#define QCOM_USB_COMPAT_MAX 256U
#define QCOM_USB_OWNER_MAX 32U
#define QCOM_USB_IRQ_MAX 224U
#define QCOM_USB_CLOCKS_MAX 96U
#define QCOM_USB_RESETS_MAX 16U
#define QCOM_USB_SUPPLIES_MAX 64U
#define QCOM_USB_ROLE_MAX 40U
#define QCOM_USB_GRAPH_MAX 12U
#define QCOM_USB_FIXTURE_MAX 16U
#define QCOM_USB_DOMAIN_MAX  96U

typedef struct qcom_usb_dt_row{
	char soc[16];
	char path[QCOM_USB_PATH_MAX];
	char compatible[QCOM_USB_COMPAT_MAX];
	char owner[QCOM_USB_OWNER_MAX];
	char irq[QCOM_USB_IRQ_MAX];
	char clocks[QCOM_USB_CLOCKS_MAX];
	char resets[QCOM_USB_RESETS_MAX];
	char supplies[QCOM_USB_SUPPLIES_MAX];
	char role[QCOM_USB_ROLE_MAX];
	char graph[QCOM_USB_GRAPH_MAX];
	char fixture[QCOM_USB_FIXTURE_MAX];
	unsigned usb2;
	unsigned usb3;
	bool enabled;
	bool has_reg;
	bool seen;
}qcom_usb_dt_row;

static qcom_usb_dt_row rows[QCOM_USB_MAX_ROWS];
static unsigned passed,failed;
static bool qcom_usb_dt_required;

REGISTER_CMDLINE(qcom_usb_dt){
	.key="qcom_usb_dt_required",.type=cmd_cb_bool,
	.target.boolean=&qcom_usb_dt_required,.val_len=sizeof(qcom_usb_dt_required),
};

static void check(bool ok,const char*message){
	if(ok){
		passed++;
		return;
	}
	failed++;
	log_error("FAIL: %s",message);
}

static char*field(char**cursor){
	char*value=*cursor,*tab;
	if(!value)return NULL;
	if((tab=strchr(value,'\t'))) *tab=0,*cursor=tab+1;
	else *cursor=NULL;
	return value;
}

static int read_file(const char*name,void**data,size_t*length){
	file*handle=NULL;
	int r;
	if((r=file_open(NULL,&handle,name,FILE_READ))!=0)return r;
	r=file_read_all(handle,data,length);
	file_close(handle);
	return r;
}

static int parse_manifest(const char*data,size_t length,unsigned*count){
	const char*at=data,*end=data+length;
	unsigned used=0;
	while(at<end){
		const char*line_end=memchr(at,'\n',(size_t)(end-at));
		char line[1024],*cursor=line;
		char*token[15]={0};
		size_t line_length;
		if(!line_end)line_end=end;
		line_length=(size_t)(line_end-at);
		if(line_length>=sizeof(line))return E2BIG;
		memcpy(line,at,line_length);
		line[line_length]=0;
		at=line_end<end?line_end+1:end;
		if(!line_length||line[0]=='#')continue;
		for(unsigned i=0;i<ARRAY_SIZE(token);i++)token[i]=field(&cursor);
		if(!token[0]||!token[1]||!token[2]||!token[3]||!token[4]||!token[5]||
		   !token[6]||!token[7]||!token[8]||!token[9]||!token[10]||
		   !token[11]||!token[12]||!token[13]||!token[14])
			return EINVAL;
		if(used>=QCOM_USB_MAX_ROWS)return E2BIG;
		if(strlen(token[0])>=sizeof(rows[used].soc)||
		   strlen(token[1])>=sizeof(rows[used].path)||
		   strlen(token[2])>=sizeof(rows[used].compatible)||
		   strlen(token[6])>=sizeof(rows[used].owner)||
		   strlen(token[8])>=sizeof(rows[used].irq)||
		   strlen(token[9])>=sizeof(rows[used].clocks)||
		   strlen(token[10])>=sizeof(rows[used].resets)||
		   strlen(token[11])>=sizeof(rows[used].supplies)||
		   strlen(token[13])>=sizeof(rows[used].role)||
		   strlen(token[12])>=sizeof(rows[used].graph)||
		   strlen(token[14])>=sizeof(rows[used].fixture))return E2BIG;
		strcpy(rows[used].soc,token[0]);
		strcpy(rows[used].path,token[1]);
		strcpy(rows[used].compatible,token[2]);
		strcpy(rows[used].owner,token[6]);
		strcpy(rows[used].irq,token[8]);
		strcpy(rows[used].clocks,token[9]);
		strcpy(rows[used].resets,token[10]);
		strcpy(rows[used].supplies,token[11]);
		strcpy(rows[used].role,token[13]);
		strcpy(rows[used].graph,token[12]);
		strcpy(rows[used].fixture,token[14]);
		rows[used].usb2=(unsigned)strtoul(token[3],NULL,10);
		rows[used].usb3=(unsigned)strtoul(token[4],NULL,10);
		rows[used].enabled=!strcmp(token[5],"enabled");
		rows[used].has_reg=!strcmp(token[7],"reg");
		if(!rows[used].enabled&&strcmp(token[5],"disabled"))return EINVAL;
		if(!rows[used].has_reg&&strcmp(token[7],"-"))return EINVAL;
		if(strcmp(rows[used].fixture,"mainline")&&
		   strcmp(rows[used].fixture,"posted"))return EINVAL;
		used++;
	}
	*count=used;
	return used?0:ENODATA;
}

static bool node_enabled(fdt tree,int node){
	for(int at=node;at>=0;at=of_parent_offset(tree,at))
		if(!fdt_is_enabled(tree,at))return false;
	return true;
}

static int compatible_string(fdt tree,int node,char*out,size_t size){
	int count=fdt_stringlist_count(tree,node,"compatible");
	size_t used=0;
	if(count<=0)return EINVAL;
	out[0]=0;
	for(int i=0;i<count;i++){
		int length;
		const char*value=fdt_stringlist_get(tree,node,"compatible",i,&length);
		if(!value||length<=0)return EINVAL;
		if(used+(i?1U:0U)+(size_t)length+1U>size)return E2BIG;
		if(i)out[used++]='|';
		memcpy(out+used,value,(size_t)length);
		used+=(size_t)length;
	}
	out[used]=0;
	return 0;
}

static const driver*node_owner(fdt tree,int node,bool*ambiguous){
	const driver*owner=NULL;
	int count=fdt_stringlist_count(tree,node,"compatible");
	if(ambiguous)*ambiguous=false;
	for(int i=0;i<count;i++){
		int length;
		const char*value=fdt_stringlist_get(tree,node,"compatible",i,&length);
		of_match*match=NULL;
		const driver*driver;
		if(!value||length<=0)continue;
		driver=driver_find_by_compatible(value,length,&match);
		if(!driver)continue;
		if(owner&&owner!=driver&&ambiguous)*ambiguous=true;
		if(!owner)owner=driver;
	}
	return owner;
}

static int phy_names(fdt tree,int node,unsigned*usb2,unsigned*usb3){
	int count=fdt_stringlist_count(tree,node,"phy-names");
	*usb2=*usb3=0;
	if(count<0)return count==-FDT_ERR_NOTFOUND?0:count;
	for(int i=0;i<count;i++){
		int length;
		const char*name=fdt_stringlist_get(tree,node,"phy-names",i,&length);
		if(!name||length<=0)return EINVAL;
		if(!strncmp(name,"usb2",4))(*usb2)++;
		else if(!strncmp(name,"usb3",4))(*usb3)++;
	}
	return 0;
}

static int named_list(fdt tree,int node,const char*property,const char*names,char*out,size_t size){
	int count=fdt_stringlist_count(tree,node,names);
	size_t used=0;
	out[0]=0;
	if(!fdt_getprop(tree,node,property,NULL)){
		if(count>0)return EINVAL;
		if(count<0&&count!=-FDT_ERR_NOTFOUND)return count;
		strcpy(out,"-");
		return 0;
	}
	if(count<0){
		if(count!=-FDT_ERR_NOTFOUND)return count;
		strcpy(out,"unnamed");
		return 0;
	}
	for(int i=0;i<count;i++){
		int length;
		const char*value=fdt_stringlist_get(tree,node,names,i,&length);
		if(!value||length<=0)return EINVAL;
		if(used+(i?1U:0U)+(size_t)length+1U>size)return E2BIG;
		if(i)out[used++]='|';
		memcpy(out+used,value,(size_t)length);
		used+=(size_t)length;
	}
	out[used]=0;
	return 0;
}

static bool role_property(const char*name){
	static const char*const keys[]={"role","orientation","extcon","mode-switch","mux"};
	for(unsigned i=0;i<ARRAY_SIZE(keys);i++)
		if(strstr(name,keys[i]))return true;
	return false;
}

static bool supply_property(const char*name){
	size_t length=strlen(name);
	return length>7&&!strcmp(name+length-7,"-supply");
}

static int property_list(fdt tree,int node,bool role,char*out,size_t size){
	const char*items[32];
	unsigned count=0;
	size_t used=0;
	int offset=fdt_first_property_offset(tree,node);
	if(offset==-FDT_ERR_NOTFOUND){
		strcpy(out,"-");
		return 0;
	}
	if(offset<0)return offset;
	while(offset>=0){
		const char*name=NULL;
		if(!fdt_getprop_by_offset(tree,offset,&name,NULL)||!name)return EIO;
		if(role?role_property(name):supply_property(name)){
			if(count>=ARRAY_SIZE(items))return E2BIG;
			items[count++]=name;
		}
		offset=fdt_next_property_offset(tree,offset);
	}
	out[0]=0;
	if(!count){
		strcpy(out,"-");
		return 0;
	}
	for(unsigned i=1;i<count;i++){
		const char*value=items[i];
		unsigned at=i;
		while(at&&strcmp(items[at-1],value)>0){
			items[at]=items[at-1];
			at--;
		}
		items[at]=value;
	}
	for(unsigned i=0;i<count;i++){
		size_t length=strlen(items[i]);
		if(used+(i?1U:0U)+length+1U>size)return E2BIG;
		if(i)out[used++]='|';
		memcpy(out+used,items[i],length);
		used+=length;
	}
	out[used]=0;
	return 0;
}

static void graph_count(fdt tree,int node,unsigned*depth,unsigned*ports,
	unsigned*endpoints,unsigned*remotes){
	for(int sub=fdt_first_subnode(tree,node);sub>=0;sub=fdt_next_subnode(tree,sub)){
		const char*name=fdt_get_name(tree,sub,NULL);
		if(++*depth>16)return;
		if(name&&(!strcmp(name,"port")||!strncmp(name,"port@",5)))(*ports)++;
		if(name&&(!strcmp(name,"endpoint")||!strncmp(name,"endpoint@",9)))(*endpoints)++;
		if(fdt_getprop(tree,sub,"remote-endpoint",NULL))(*remotes)++;
		graph_count(tree,sub,depth,ports,endpoints,remotes);
	}
}

static int graph_string(fdt tree,int node,char*out,size_t size){
	unsigned depth=0,ports=0,endpoints=0,remotes=0;
	int length;
	graph_count(tree,node,&depth,&ports,&endpoints,&remotes);
	length=snprintf(out,size,"%u/%u/%u",ports,endpoints,remotes);
	return length<0||(size_t)length>=size?E2BIG:0;
}

static int check_phy_chain(fdt tree,int node,unsigned depth){
	const fdt32_t*cells;
	int length,names,pos=0;
	unsigned count=0;
	if(depth>4)return ELOOP;
	cells=fdt_getprop(tree,node,"phys",&length);
	names=fdt_stringlist_count(tree,node,"phy-names");
	if(names<0){
		if(names!=-FDT_ERR_NOTFOUND)return EBADF;
		names=0;
	}
	if(!cells){
		if(length==-FDT_ERR_NOTFOUND&&!names)return 0;
		return ENODATA;
	}
	length/=sizeof(*cells);
	while(pos<length){
		int provider,r;
		int provider_length;
		uint32_t phandle=fdt32_to_cpu(cells[pos++]),provider_cells;
		const fdt32_t*cells_prop;
		if(!phandle){
			count++;
			continue;
		}
		if((provider=of_node_offset_by_phandle(tree,phandle))<0)return ENOENT;
		cells_prop=fdt_getprop(tree,provider,"#phy-cells",&provider_length);
		if(!cells_prop||provider_length!=sizeof(*cells_prop))return ENXIO;
		provider_cells=fdt32_to_cpu(*cells_prop);
		if(provider_cells>(unsigned)(length-pos))return EBADF;
		if(fdt_getprop(tree,provider,"phys",NULL)){
			r=check_phy_chain(tree,provider,depth+1);
			if(r)return r;
		}
		pos+=(int)provider_cells;
		count++;
	}
	if(count!=(unsigned)(names>0?names:1))return E2BIG;
	return 0;
}

static int check_resources(fdt tree,int node,const qcom_usb_dt_row*row){
	const char*name=fdt_get_name(tree,node,NULL);
	bool has_reg=fdt_getprop(tree,node,"reg",NULL)!=NULL;
	int r;
	if(has_reg!=row->has_reg)return EBADF;
	if(name&&strchr(name,'@')&&!has_reg)return ENOENT;
	if((r=check_phy_chain(tree,node,0)))return r;
	if(fdt_node_check_compatible(tree,node,"snps,dwc3")==0&&
	   !fdt_getprop(tree,node,"interrupts",NULL)&&
	   !fdt_getprop(tree,node,"interrupts-extended",NULL))return ENXIO;
	if(fdt_node_check_compatible(tree,node,"qcom,ci-hdrc")==0&&
	   !fdt_getprop(tree,node,"interrupts",NULL)&&
	   !fdt_getprop(tree,node,"interrupts-extended",NULL))return ENXIO;
	return 0;
}

static int node_irq_list(fdt tree,int node,char*out,size_t size){
	if(fdt_getprop(tree,node,"interrupts",NULL))
		return named_list(tree,node,"interrupts","interrupt-names",out,size);
	return named_list(tree,node,"interrupts-extended","interrupt-names",out,size);
}

static void field_check(bool ok,const char*path,const char*field,
	const char*expected,const char*actual){
	if(ok){
		passed++;
		return;
	}
	failed++;
	log_error("%s: %s mismatch: want %s got %s",path,field,expected,actual);
}

static irq_chip qcom_usb_dt_irq_chip={
	.name="qcom-usb-dt-fixture",
};

static int qcom_usb_dt_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	uint64_t value;
	if(!domain||!spec||!hwirq||!type||!spec->param_count)return EINVAL;
	value=spec->param_count>=3?spec->param[1]:spec->param[0];
	if(value>=domain->hwirq_max)return ERANGE;
	*hwirq=value;
	*type=spec->param_count>=2?
		(irq_type)(spec->param[spec->param_count-1]&0xfU):IRQ_TYPE_NONE;
	return 0;
}

static const irq_domain_ops qcom_usb_dt_domain_ops={
	.translate=qcom_usb_dt_translate,
};

static int qcom_usb_dt_publish_domains(
	fdt tree,irq_domain**domains,unsigned*count
){
	int depth=0;
	if(!tree||!domains||!count)return EINVAL;
	*count=0;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;
	    node=fdt_next_node(tree,node,&depth)){
		int length;
		irq_domain*domain;
		if(!fdt_getprop(tree,node,"#interrupt-cells",&length))continue;
		if(length!=(int)sizeof(fdt32_t))
			return EINVAL;
		if(*count>=QCOM_USB_DOMAIN_MAX)
			return E2BIG;
		errno=0;
		domain=irq_domain_create("qcom-usb-dt-fixture",tree,node,4096,
			&qcom_usb_dt_irq_chip,&qcom_usb_dt_domain_ops,NULL,NULL,0);
		if(!domain)return errno?:ENOMEM;
		domains[(*count)++]=domain;
	}
	return 0;
}

static void qcom_usb_dt_release_domains(irq_domain**domains,unsigned count){
	for(unsigned i=0;i<count;i++){
		int r=irq_domain_dispose_mappings(domains[i]);
		if(!r)r=irq_domain_remove(domains[i]);
		if(r)check(false,"release the fixture interrupt domains");
		domains[i]=NULL;
	}
}

static bool qcom_usb_dt_phy_name(
	fdt tree,int node,unsigned index,const char*prefix,unsigned port
){
	char expected[16];
	int length;
	const char*name=fdt_stringlist_get(tree,node,"phy-names",(int)index,&length);
	if(!name||length<=0)return false;
	if(!port){
		if(!strcmp(prefix,"usb2-")&&!strcmp(name,"usb2-phy"))return true;
		if(!strcmp(prefix,"usb3-")&&!strcmp(name,"usb3-phy"))return true;
	}
	if(snprintf(expected,sizeof(expected),"%s%u",prefix,port)>=
	   (int)sizeof(expected))return false;
	return !strcmp(name,expected);
}

static bool qcom_usb_dt_wake_name(const char*name){
	static const char*const exact[]={
		"dp_hs_phy_irq","dm_hs_phy_irq","ss_phy_irq","qusb2_phy",
	};
	static const char*const prefix[]={
		"dp_hs_phy_","dm_hs_phy_","ss_phy_",
	};
	for(unsigned i=0;i<ARRAY_SIZE(exact);i++)
		if(!strcmp(name,exact[i]))return true;
	for(unsigned i=0;i<ARRAY_SIZE(prefix);i++)
		if(!strncmp(name,prefix[i],strlen(prefix[i])))return true;
	return false;
}

static bool qcom_usb_dt_expects_wake(fdt tree,int node){
	int count=fdt_stringlist_count(tree,node,"interrupt-names");
	for(int i=0;i<count;i++){
		int length;
		const char*name=fdt_stringlist_get(tree,node,"interrupt-names",i,&length);
		if(!name||length<=0)continue;
		if(qcom_usb_dt_wake_name(name))return true;
	}
	return false;
}

static int qcom_usb_dt_check_ports(fdt tree,const qcom_usb_dt_row*row,int node){
	char expected[32],actual[32];
	qcom_dwc3_node_kind kind;
	qcom_dwc3_binding binding;
	int metadata=node,phys=node;
	int r;
	if((r=qcom_dwc3_node_classify(tree,node,&kind))!=0){
		log_error("%s cannot be classified: %s",row->path,strerror(r));
		check(false,"classify a host controller for port parsing");
		return r;
	}
	if(kind==QCOM_DWC3_NODE_CHILD){
		metadata=of_parent_offset(tree,node);
		if(metadata<0){
			log_error("%s has no wrapper parent",row->path);
			check(false,"find the wrapper metadata node");
			return ENOENT;
		}
	}else if(kind!=QCOM_DWC3_NODE_FLAT){
		log_error("%s has an unexpected host topology",row->path);
		check(false,"host controller is flat or a wrapper child");
		return EINVAL;
	}
	if((r=qcom_dwc3_ports_parse(tree,metadata,phys,&binding))!=0){
		log_error("%s port metadata parse failed: %s",row->path,strerror(r));
		check(false,"parse the real device-tree port metadata");
		return r;
	}
	snprintf(expected,sizeof(expected),"%u",row->usb2);
	snprintf(actual,sizeof(actual),"%u",binding.port_count);
	field_check(binding.port_count==row->usb2,row->path,"port count",
		expected,actual);
	snprintf(expected,sizeof(expected),"%u",row->usb2);
	snprintf(actual,sizeof(actual),"%u",binding.usb2_count);
	field_check(binding.usb2_count==row->usb2,row->path,"USB2 PHY count",
		expected,actual);
	snprintf(expected,sizeof(expected),"%u",row->usb3);
	snprintf(actual,sizeof(actual),"%u",binding.usb3_count);
	field_check(binding.usb3_count==row->usb3,row->path,"USB3 PHY count",
		expected,actual);
	for(unsigned i=0;i<binding.port_count;i++){
		const qcom_dwc3_port*port=&binding.ports[i];
		bool usb3= i<binding.usb3_count;
		if(!port->have_usb2||port->usb2_phy<0||
		   !qcom_usb_dt_phy_name(tree,phys,(unsigned)port->usb2_phy,
			"usb2-",i))
			field_check(false,row->path,"USB2 PHY association","valid","invalid");
		else passed++;
		if(usb3!=port->have_usb3||
		   (usb3&&(port->usb3_phy<0||
			!qcom_usb_dt_phy_name(tree,phys,(unsigned)port->usb3_phy,
				"usb3-",i))))
			field_check(false,row->path,"USB3 PHY association","valid","invalid");
		else passed++;
		if(qcom_usb_dt_expects_wake(tree,metadata)){
			if(!port->have_wake_irqs||(port->dp_hs_irq<0&&
			   port->dm_hs_irq<0&&port->ss_irq<0&&port->qusb2_irq<0))
				field_check(false,row->path,"wake IRQ association",
					"valid","invalid");
			else passed++;
		}else if(port->have_wake_irqs||port->dp_hs_irq>=0||
			 port->dm_hs_irq>=0||port->ss_irq>=0||port->qusb2_irq>=0)
			field_check(false,row->path,"wake IRQ association",
				"absent","present");
		else passed++;
	}
	return 0;
}

static int qcom_usb_dt_bind_real(fdt tree,int node,const qcom_usb_dt_row*row){
	qcom_dwc3_binding first,again;
	qcom_dwc3_node_kind kind;
	device dev={0},parent={0};
	device_mem child_mem[QCOM_DWC3_MAX_PORTS+1];
	device_mem parent_mem[QCOM_DWC3_MAX_PORTS+1];
	of_node of={.fdt=&tree,.node=node};
	uint64_t base,size;
	unsigned child_count=0,parent_count=0;
	int parent_node,r;
	if((r=qcom_dwc3_node_classify(tree,node,&kind))!=0)return r;
	dev.of=of;
	for(unsigned i=0;i<ARRAY_SIZE(child_mem)&&of_get_reg(&of,(int)i,&base,&size);i++){
		child_mem[i]=(device_mem){.base=base,.real=base,.length=size};
		if(child_count)child_mem[child_count-1].next=&child_mem[child_count];
		child_count++;
	}
	if(!child_count)return ENODEV;
	dev.res=child_mem;
	if(kind==QCOM_DWC3_NODE_CHILD){
		parent_node=of_parent_offset(tree,node);
		if(parent_node<0)return ENOENT;
		parent.of=(of_node){.fdt=&tree,.node=parent_node};
		for(unsigned i=0;i<ARRAY_SIZE(parent_mem)&&
		   of_get_reg(&parent.of,(int)i,&base,&size);i++){
			parent_mem[i]=(device_mem){.base=base,.real=base,.length=size};
			if(parent_count)parent_mem[parent_count-1].next=&parent_mem[parent_count];
			parent_count++;
		}
		if(!parent_count)return ENODEV;
		parent.res=parent_mem;
		dev.parent=&parent;
	}
	if((r=qcom_dwc3_binding_parse(&dev,&first))!=0){
		log_error("%s resource binding failed: %s",row->path,strerror(r));
		check(false,"parse the real Qualcomm binding resources");
		return r;
	}
	if((r=qcom_dwc3_binding_parse(&dev,&again))!=0||
	   first.layout!=again.layout||first.core.base!=again.core.base||
	   first.qscratch.base!=again.qscratch.base||
	   first.controller_irq!=again.controller_irq){
		log_error("%s binding is not repeatable: %s",row->path,strerror(r));
		check(false,"rebind the same real node without state drift");
		return r?:EIO;
	}
	if(first.layout==QCOM_DWC3_LAYOUT_NONE||!first.core.base||
	   !first.qscratch.base||first.qscratch.length!=QCOM_DWC3_QSCRATCH_SIZE||
	   first.controller_irq==IRQ_SPURIOUS){
		log_error("%s has an incomplete binding",row->path);
		check(false,"derive core, QSCRATCH and controller IRQ");
		return EINVAL;
	}
	passed++;
	return 0;
}

static void qcom_usb_dt_board_scan(fdt tree,const char*soc){
	qcom_usb_dt_row row={0};
	unsigned hosts=0;
	int depth=0;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;
	    node=fdt_next_node(tree,node,&depth)){
		qcom_dwc3_node_kind kind;
		if(qcom_dwc3_node_classify(tree,node,&kind)!=0)continue;
		row.soc[0]=0;
		of_node path_node={.fdt=&tree,.node=node};
		if(of_node_full_name(&path_node,row.path,sizeof(row.path))){
			log_error("%s board node has no path",soc);
			check(false,"name a board DWC3 node");
			continue;
		}
		hosts++;
		(void)qcom_usb_dt_bind_real(tree,node,&row);
	}
	check(hosts>0,"board fixture contains a DWC3 controller");
}

static int qcom_usb_dt_board_test(const char*soc){
	char dtb_path[128];
	void*storage=NULL;
	size_t length=0;
	irq_domain*domains[QCOM_USB_DOMAIN_MAX];
	unsigned domain_count=0;
	fdt tree;
	int r;
	if(snprintf(dtb_path,sizeof(dtb_path),QCOM_USB_FIXTURE_DIR"/%s-board.dtb",soc)>=
	   (int)sizeof(dtb_path))return ENAMETOOLONG;
	if((r=read_file(dtb_path,&storage,&length))!=0)return r;
	if(length<sizeof(struct fdt_header)||fdt_check_header(storage)||
	   fdt_totalsize(storage)>length){
		free(storage);
		return EINVAL;
	}
	tree=storage;
	if((r=qcom_usb_dt_publish_domains(tree,domains,&domain_count))!=0){
		log_error("cannot publish board interrupts for %s: %s",soc,strerror(r));
		check(false,"publish board fixture interrupt providers");
	}else{
		qcom_usb_dt_board_scan(tree,soc);
		qcom_usb_dt_release_domains(domains,domain_count);
	}
	free(storage);
	return r;
}

static bool usb_node(fdt tree,int node){
	static const char*const keys[]={
		"dwc3","dwc-usb3","ci-hdrc","qusb","qmp-usb","usb-hs-phy",
		"eusb2","usb-snps","usb-m31","repeater",
	};
	int count=fdt_stringlist_count(tree,node,"compatible");
	for(int i=0;i<count;i++){
		int length;
		const char*compatible=fdt_stringlist_get(tree,node,"compatible",i,&length);
		if(!compatible||length<=0)continue;
		for(unsigned j=0;j<ARRAY_SIZE(keys);j++)
			if(strstr(compatible,keys[j]))return true;
	}
	return false;
}

static int test_group(fdt tree,unsigned first,unsigned last){
	char expected[QCOM_USB_COMPAT_MAX],actual[QCOM_USB_IRQ_MAX];
	char path[QCOM_USB_PATH_MAX];
	for(unsigned i=first;i<last;i++){
		qcom_usb_dt_row*row=&rows[i];
		int node=of_path_offset(tree,row->path);
		if(node<0){
			log_error("missing %s node %s",row->soc,row->path);
			check(false,"manifest node exists");
			continue;
		}
		row->seen=true;
		field_check(node_enabled(tree,node)==row->enabled,row->path,"state",
			row->enabled?"enabled":"disabled",
			node_enabled(tree,node)?"enabled":"disabled");
		memset(expected,0,sizeof(expected));
		if(compatible_string(tree,node,expected,sizeof(expected)))
			strcpy(expected,"invalid");
		field_check(!strcmp(expected,row->compatible),row->path,"compatible",
			row->compatible,expected);
		{
			unsigned usb2,usb3;
			int phy_error=phy_names(tree,node,&usb2,&usb3);
			if(phy_error)usb2=usb3=~0U;
			snprintf(expected,sizeof(expected),"usb2:%u usb3:%u",row->usb2,row->usb3);
			snprintf(actual,sizeof(actual),"usb2:%u usb3:%u",usb2,usb3);
			field_check(!phy_error&&usb2==row->usb2&&usb3==row->usb3,
				row->path,"PHY order",expected,actual);
		}
		field_check((fdt_getprop(tree,node,"reg",NULL)!=NULL)==row->has_reg,
			row->path,"reg",row->has_reg?"reg":"-",
			fdt_getprop(tree,node,"reg",NULL)?"reg":"-");
		if(node_irq_list(tree,node,actual,sizeof(actual)))strcpy(actual,"invalid");
		field_check(!strcmp(actual,row->irq),row->path,"irq",row->irq,actual);
		if(named_list(tree,node,"clocks","clock-names",actual,sizeof(actual)))
			strcpy(actual,"invalid");
		field_check(!strcmp(actual,row->clocks),row->path,"clocks",row->clocks,actual);
		if(named_list(tree,node,"resets","reset-names",actual,sizeof(actual)))
			strcpy(actual,"invalid");
		field_check(!strcmp(actual,row->resets),row->path,"resets",row->resets,actual);
		if(property_list(tree,node,false,actual,sizeof(actual)))strcpy(actual,"invalid");
		field_check(!strcmp(actual,row->supplies),row->path,"supplies",
			row->supplies,actual);
		if(graph_string(tree,node,actual,sizeof(actual)))strcpy(actual,"invalid");
		field_check(!strcmp(actual,row->graph),row->path,"graph",row->graph,actual);
		if(property_list(tree,node,true,actual,sizeof(actual)))strcpy(actual,"invalid");
		field_check(!strcmp(actual,row->role),row->path,"role",row->role,actual);
		{
			bool ambiguous=false;
			const driver*owner=node_owner(tree,node,&ambiguous);
			check(!ambiguous,"one binding owner for a core");
			if(!strcmp(row->owner,"-"))
				check(!owner,"known unsupported match remains explicit");
			else
				check(owner&&!strcmp(owner->id,row->owner),
					"expected binding owner");
			if(!strcmp(row->compatible,"qcom,msm8998-qmp-usb3-phy"))
				check(qmp_usbc_cfg_for_node(tree,node)==
					&qmp_usbc_msm8998_cfg,
					"MSM8998 QMP USB-C selects its own config");
			if(!strcmp(row->compatible,"qcom,sdm660-qmp-usb3-phy"))
				check(qmp_usbc_cfg_for_node(tree,node)==
					&qmp_usbc_sdm660_cfg,
					"SDM660 QMP USB-C selects its own config");
			if(owner&&(!strcmp(owner->id,"qcom-dwc3")||
			   !strcmp(owner->id,"dwc3-host"))){
				qcom_dwc3_node_kind kind=QCOM_DWC3_NODE_NONE;
				qcom_dwc3_node_kind expected_kind=QCOM_DWC3_NODE_WRAPPER;
				int classify=qcom_dwc3_node_classify(tree,node,&kind);
				if(!strcmp(owner->id,"dwc3-host")){
					bool child=fdt_node_check_compatible(tree,node,
						"snps,dwc3")==0;
					child=child||fdt_node_check_compatible(tree,node,
						"synopsys,dwc3")==0;
					if(child)expected_kind=QCOM_DWC3_NODE_CHILD;
					else expected_kind=QCOM_DWC3_NODE_FLAT;
				}
				check(!classify&&kind==expected_kind,
					"binding topology matches its owner");
			}
			if(row->enabled&&strcmp(row->owner,"-")){
				of_match*match=NULL;
				const driver*node_driver=driver_find_by_node(tree,node,&match);
				if(!owner||node_driver!=owner||!match)
					log_error("%s owner mismatch: want %s got %s",row->path,
						row->owner,node_driver?node_driver->id:"none");
				check(owner&&node_driver==owner&&match,
					"enabled node binds its owner");
			}
		}
		{
			int resource_error=check_resources(tree,node,row);
			if(resource_error)
			log_error("%s has an invalid resource graph: %s",row->path,
				strerror(resource_error));
			check(!resource_error,"resource and PHY references");
		}
	if(!strcmp(row->owner,"dwc3-host"))
		(void)qcom_usb_dt_check_ports(tree,row,node);
	if(!strcmp(row->owner,"dwc3-host")||!strcmp(row->owner,"qcom-dwc3"))
		(void)qcom_usb_dt_bind_real(tree,node,row);
}
	{
		int depth=0;
		for(int node=fdt_next_node(tree,-1,&depth);node>=0;
		    node=fdt_next_node(tree,node,&depth)){
			bool found=false;
			if(!usb_node(tree,node))continue;
			of_node named={.fdt=&tree,.node=node};
			if(of_node_full_name(&named,path,sizeof(path)))return EIO;
			for(unsigned i=first;i<last;i++)
				if(!strcmp(rows[i].path,path)){found=true;break;}
			if(!found){
				log_error("unmanifested USB node %s",path);
				check(false,"USB node covered by manifest");
			}
		}
	}
	return 0;
}

static int qcom_usb_dt_test(void){
	static const char manifest_path[]=QCOM_USB_FIXTURE_DIR"/manifest.tsv";
	char*manifest=NULL;
	size_t manifest_length=0;
	unsigned count=0,at=0;
	int r;
	passed=failed=0;
	if((r=read_file(manifest_path,(void**)&manifest,&manifest_length))!=0){
		if(!qcom_usb_dt_required)return ENODEV;
		log_error("required USB DT fixture manifest is unavailable: %s",strerror(r));
		return r;
	}
	if((r=parse_manifest(manifest,manifest_length,&count))!=0){
		log_error("invalid USB DT manifest: %s",strerror(r));
		free(manifest);
		return r;
	}
	free(manifest);
	while(at<count){
		char dtb_path[128];
		void*storage=NULL;
		size_t length=0;
		unsigned first=at,last=at;
		fdt tree;
		while(last<count&&!strcmp(rows[last].soc,rows[first].soc)){
			if(strcmp(rows[last].fixture,rows[first].fixture)){
				log_error("%s mixes fixture sources",rows[first].soc);
				failed++;
			}
			last++;
		}
		if(snprintf(dtb_path,sizeof(dtb_path),
			QCOM_USB_FIXTURE_DIR"/%s-%s.dtb",
			rows[first].soc,rows[first].fixture)>=(int)sizeof(dtb_path)){
			failed++;
			at=last;
			continue;
		}
		if((r=read_file(dtb_path,&storage,&length))!=0){
			log_error("missing %s fixture: %s",rows[first].soc,strerror(r));
			failed++;
			at=last;
			continue;
		}
		if(length<sizeof(struct fdt_header)||fdt_check_header(storage)||
		   fdt_totalsize(storage)>length){
			log_error("invalid %s fixture",rows[first].soc);
			failed++;
			free(storage);
			at=last;
			continue;
		}
		tree=storage;
		{
			irq_domain*domains[QCOM_USB_DOMAIN_MAX];
			unsigned domain_count=0;
			r=qcom_usb_dt_publish_domains(tree,domains,&domain_count);
			if(r){
				log_error("cannot publish interrupts for %s: %s",
					rows[first].soc,strerror(r));
				check(false,"publish fixture interrupt providers");
			}else{
				test_group(tree,first,last);
				qcom_usb_dt_release_domains(domains,domain_count);
			}
		}
		for(unsigned i=first;i<last;i++)
			if(!rows[i].seen){
				log_error("manifest node absent for %s: %s",
					rows[i].soc,rows[i].path);
				check(false,"manifest node exists");
			}
		free(storage);
		at=last;
	}
	check(count>0,"manifest has USB fixtures");
	for(unsigned i=0;i<count;i++){
		bool seen=false;
		for(unsigned j=0;j<i&&!seen;j++)
			seen=!strcmp(rows[i].soc,rows[j].soc);
		if(seen)continue;
		r=qcom_usb_dt_board_test(rows[i].soc);
		if(r&&r!=ENOENT){
			log_error("board fixture %s failed: %s",rows[i].soc,strerror(r));
			check(false,"validate the complete board device tree");
		}
	}
	log_info("=== Qualcomm USB DT self test: %u passed, %u failed ===",passed,failed);
	if(failed)return EIO;
	return qcom_usb_dt_required?0:ENODEV;
}

REGISTER_DRIVER_SELFTEST(qcom_usb_dt,"qcom-usb-dt","Qualcomm USB DT fixture validation",
	qcom_usb_dt_test,SELFTEST_ALLOW_ENODEV);
