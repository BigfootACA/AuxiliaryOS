/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "of-conformance"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/sections.h>
#include<kernel/tests/selftest.h>
#include"of-fixture.h"
#include"../../drivers/base/bus-private.h"
#include"../../drivers/base/of/policy-private.h"
#include"../../drivers/base/of/tree-private.h"

#define BACKEND_COUNT 3U

static unsigned passed,failed;

static const driver slot_test_driver={.id="of-slot-test",.type=DRIVER_GENERIC};

static void check(bool good,const char*what){
	if(good)passed++;
	else if(failed++<12)log_error("FAIL: %s",what);
}

static void check_numbers(of_node*node,of_node*ref,const char*name){
	uint8_t a8,b8;uint16_t a16,b16;uint32_t a32,b32;
	uint64_t a64,b64;uintn_t an,bn;
	check(of_count_u8(node,name)==of_count_u8(ref,name),"count u8");
	check(of_count_u16(node,name)==of_count_u16(ref,name),"count u16");
	check(of_count_u32(node,name)==of_count_u32(ref,name),"count u32");
	check(of_count_u64(node,name)==of_count_u64(ref,name),"count u64");
	check(of_count_un(node,name)==of_count_un(ref,name),"count native");
	for(int i=-1;i<5;i++){
		a8=b8=0xa8;a16=b16=0xa16;a32=b32=0xa32;
		a64=b64=0xa64;an=bn=(uintn_t)0xa6;
		check(of_read_u8_index(node,name,i,&a8)==of_read_u8_index(ref,name,i,&b8)&&a8==b8,"read u8 index");
		check(of_read_u16_index(node,name,i,&a16)==of_read_u16_index(ref,name,i,&b16)&&a16==b16,"read u16 index");
		check(of_read_u32_index(node,name,i,&a32)==of_read_u32_index(ref,name,i,&b32)&&a32==b32,"read u32 index");
		check(of_read_u64_index(node,name,i,&a64)==of_read_u64_index(ref,name,i,&b64)&&a64==b64,"read u64 index");
		check(of_read_un_index(node,name,i,&an)==of_read_un_index(ref,name,i,&bn)&&an==bn,"read native index");
	}
	check(of_read_u8(node,name,&a8)==of_read_u8(ref,name,&b8)&&a8==b8,"read u8");
	check(of_read_u16(node,name,&a16)==of_read_u16(ref,name,&b16)&&a16==b16,"read u16");
	check(of_read_u32(node,name,&a32)==of_read_u32(ref,name,&b32)&&a32==b32,"read u32");
	check(of_read_u64(node,name,&a64)==of_read_u64(ref,name,&b64)&&a64==b64,"read u64");
	check(of_read_un(node,name,&an)==of_read_un(ref,name,&bn)&&an==bn,"read native");
}

static void check_failed_reads_preserve(of_node*node){
	uint8_t u8=0x18;
	uint16_t u16=0x1829;
	uint32_t u32=0x18293847;
	uint64_t u64=0x1829384758697a8bULL;
	uintn_t un=(uintn_t)0x18293847;
	check(of_read_u8(node,"missing",&u8)==-FDT_ERR_NOTFOUND&&u8==0x18,
		"missing u8 leaves output untouched");
	check(of_read_u16(node,"missing",&u16)==-FDT_ERR_NOTFOUND&&u16==0x1829,
		"missing u16 leaves output untouched");
	check(of_read_u32(node,"missing",&u32)==-FDT_ERR_NOTFOUND&&u32==0x18293847,
		"missing u32 leaves output untouched");
	check(of_read_u64(node,"missing",&u64)==-FDT_ERR_NOTFOUND&&u64==0x1829384758697a8bULL,
		"missing u64 leaves output untouched");
	check(of_read_un(node,"missing",&un)==-FDT_ERR_NOTFOUND&&un==(uintn_t)0x18293847,
		"missing native read leaves output untouched");
}

static bool in_blob(fdt blob,const void*value){
	return (uintptr_t)value-(uintptr_t)blob<(size_t)fdt_totalsize(blob);
}

static void check_malformed(
	const char*name,unsigned backend,fdt corrupt,int expected
){
	char what[96];
	unsigned before=of_tree_live_count();
	errno=0;
	of_tree*tree=of_tree_create(corrupt,(of_backend)backend);
	int error=errno;
	bool registered=of_tree_registered(corrupt);
	bool rejected=!tree&&error==expected&&!registered&&
		of_tree_live_count()==before;
	of_tree_destroy(tree);
	snprintf(what,sizeof(what),"%s rejected by backend %u",name,backend);
	check(rejected,what);
}

typedef struct fixture_node{
	int offset,ac,sc;
	size_t path_length;
}fixture_node;

static int fixture_cells(fdt blob,int offset,const char*name,int inherited){
	int length;
	const fdt32_t*value=fdt_getprop(blob,offset,name,&length);
	return value?length==4?(int)fdt32_to_cpu(*value):-1:inherited;
}

static void check_node(fdt blob,of_tree*tree,of_tree*reference,
	const fixture_node*oracle,int po,const char*expected,int controller,
	const int*phandle_offsets,of_backend backend){
	of_node node,ref,parent={0},child,found={0};
	char actual[1024];
	int length,r,child_offset,offset=oracle->offset;
	check(!of_tree_get_node(tree,offset,&node),"node handle");
	check(!of_tree_get_node(reference,offset,&ref),"reference handle");
	check(of_node_get_fdt(&node)==blob&&of_node_tree(&node)==tree,"tree identity");
	check(of_node_is_valid(&node)&&of_node_equal(&node,&ref)&&of_node_hash(&node)==of_node_hash(&ref),"node identity");
	check(of_node_legacy_offset(&node)==offset,"legacy bridge");
	r=of_get_parent(&node,&parent);
	check(po<0?r==ENOENT:!r&&of_node_legacy_offset(&parent)==po,"parent");
	check(of_parent_offset(blob,offset)==po,"parent offset bridge");
	child_offset=fdt_first_subnode(blob,offset);
	for(r=of_get_next_child(&node,NULL,&child);!r;r=of_get_next_child(&node,&child,&child)){
		check(of_node_legacy_offset(&child)==child_offset,"child/sibling order");
		const char*name=fdt_get_name(blob,child_offset,NULL);
		check(!of_get_child_by_name(&node,name,&found)&&of_node_equal(&found,&child),"child by name");
		check(of_subnode_offset(blob,offset,name)==child_offset,"subnode offset bridge");
		child_offset=fdt_next_subnode(blob,child_offset);
	}
	check(child_offset<0&&r==ENOENT,"child end");
	check(!of_node_full_name(&node,actual,sizeof(actual))&&!strcmp(expected,actual),"path");
	check(!of_find_node_by_path(&node,expected,&found)&&of_node_equal(&node,&found),"path lookup");
	check(of_path_offset(blob,expected)==offset,"path offset bridge");
	char*copy=of_get_name(&node,NULL);
	check(offset==0?!copy:copy&&!strcmp(copy,fdt_get_name(blob,offset,NULL)),"allocated name");free(copy);
	const char*name=of_node_name(&node,&length);
	check(name&&!strcmp(name,fdt_get_name(blob,offset,NULL))&&length==(int)strlen(name),"borrowed name");
	check(backend==OF_BACKEND_UNFLATTENED?!in_blob(blob,name):name==fdt_get_name(blob,offset,NULL),"name ownership");
	check(of_is_enabled(&node)==fdt_is_enabled(blob,offset),"enabled");
	check(of_is_compatible(&node,"test,shape")==!fdt_node_check_compatible(blob,offset,"test,shape"),"compatible");
	check(of_node_offset_by_compatible(blob,-1,"test,shape")==
		fdt_node_offset_by_compatible(blob,-1,"test,shape"),"compatible offset bridge");
	check(of_get_address_cells(&node)==oracle->ac,"address cells");
	check(of_get_size_cells(&node)==oracle->sc,"size cells");
	uint32_t phandle=fdt_get_phandle(blob,offset);
	if(phandle&&phandle!=UINT32_MAX){
		int found_offset,first=phandle_offsets[phandle];
		check(!of_find_node_by_phandle(&node,phandle,&found)&&of_node_legacy_offset(&found)==first,"phandle");
		check(!of_find_node_offset_by_phandle(blob,phandle,&found_offset)&&found_offset==first,"phandle offset bridge");
		check(of_node_offset_by_phandle(blob,phandle)==first,"phandle offset value");
	}
	check(of_find_node_by_phandle(&node,0,&found)==EINVAL&&
		of_find_node_by_phandle(&node,UINT32_MAX,&found)==ENOENT,"invalid phandle");
	of_prop_iter iter={0};
	int prop=fdt_first_property_offset(blob,offset);
	while(!of_next_property(&node,&iter)){
		const char*name;
		const void*value=fdt_getprop_by_offset(blob,prop,&name,&length);
		check(value&&length==iter.length&&!strcmp(name,iter.name)&&!memcmp(value,iter.value,(size_t)length),"property iteration");
		int got;
		const void*property=of_get_property(&node,name,&got);
		check(property&&got==length&&!memcmp(property,value,(size_t)length),"property value/length");
		if(backend==OF_BACKEND_UNFLATTENED)
			check(!in_blob(blob,property)&&!in_blob(blob,iter.name),"unflattened property ownership");
		else check(property==value,"borrowed property pointer");
		check(of_read_bool(&node,name),"boolean property");
		prop=fdt_next_property_offset(blob,prop);
	}
	check(prop<0,"property end");
	iter.position=UINT_MAX;
	check(of_next_property(&node,&iter)==ENOENT,"property iterator end bound");
	check(!of_get_property(&node,"missing-property",&length)&&length==-FDT_ERR_NOTFOUND,"missing property");
	check(!of_read_bool(&node,"missing-property"),"missing boolean");
	uint64_t a,b,c,d;
	bool valid=of_get_reg(&node,0,&a,&b);
	bool ref_valid=po>=0&&fdt_get_reg_with_parent(blob,offset,po,0,&c,&d);
	check(valid==ref_valid&&(!valid||(a==c&&b==d)),"reg");
	uint64_t x,y;
	valid=of_get_ranges(&node,0,&a,&b,&x);
	const void*ranges=fdt_getprop(blob,offset,"ranges",&length);
	ref_valid=ranges&&length>0?fdt_get_ranges(blob,offset,0,&c,&d,&y):false;
	check(valid==ref_valid&&(!valid||(a==c&&b==d&&x==y)),"ranges");
	a=c=0x7000;
	check(!of_translate_address(&node,&a)&&a==c,"identity address translation");
	parent=(of_node){0};found=(of_node){0};
	r=of_irq_get_parent(&node,&parent);
	bool soc=!strcmp(expected,"/soc")||!strncmp(expected,"/soc/",5);
	check(soc?!r&&of_node_legacy_offset(&parent)==controller:r==ENOENT,"inherited IRQ parent");
	if(!of_read_bool(&node,"interrupts")&&!of_read_bool(&node,"interrupts-extended"))return;
	unsigned irq,ref_irq,irqs[4],ref_irqs[4],count,ref_count;
	irq_type type,ref_type,types[4],ref_types[4];
	r=of_irq_get(&node,0,&irq,&type);
	int ref_error=of_irq_get(&ref,0,&ref_irq,&ref_type);
	check(r==ref_error&&irq==ref_irq&&type==ref_type,"IRQ decode");
	r=of_irq_get_array(&node,irqs,types,4,&count);
	ref_error=of_irq_get_array(&ref,ref_irqs,ref_types,4,&ref_count);
	check(r==ref_error&&count==ref_count,"IRQ array decode");
}

typedef struct owned_reference{
	of_node target;
	unsigned count;
	bool wrong;
}owned_reference;

static void check_owned_reference(const of_phandle_args*args,const char*property,void*data){
	owned_reference*reference=data;
	if(strcmp(property,"test-supply"))return;
	reference->count++;
	if(!of_node_equal(&reference->target,&args->node))reference->wrong=true;
}

static int check_edges(void){
	fdt blob=malloc(16384);
	if(!blob)return ENOMEM;
	int r=fdt_create_empty_tree(blob,16384),source,sink,ports,port,endpoint,remote;
	if(r)goto done;
	fdt_setprop_u32(blob,0,"#address-cells",2);
	fdt_setprop_u32(blob,0,"#size-cells",2);
	source=fdt_add_subnode(blob,0,"source");
	fdt_setprop_u32(blob,source,"phandle",2);
	fdt_setprop_u32(blob,source,"numa-node-id",7);
	ports=fdt_add_subnode(blob,source,"ports");
	port=fdt_add_subnode(blob,ports,"port@0");
	fdt_setprop_u32(blob,port,"reg",0);
	endpoint=fdt_add_subnode(blob,port,"endpoint@0");
	fdt_setprop_u32(blob,endpoint,"reg",0);
	fdt_setprop_u32(blob,endpoint,"phandle",1);
	fdt_setprop_u32(blob,endpoint,"remote-endpoint",3);
	sink=fdt_add_subnode(blob,0,"sink");
	port=fdt_add_subnode(blob,sink,"port");
	remote=fdt_add_subnode(blob,port,"endpoint");
	fdt_setprop_u32(blob,remote,"linux,phandle",3);
	fdt_setprop_u32(blob,remote,"remote-endpoint",1);
	int bad=fdt_add_subnode(blob,0,"edge");
	fdt_setprop_u32(blob,bad,"phandle",2);
	const char partial[]="test,partial\0broken";
	fdt_setprop(blob,bad,"compatible",partial,sizeof(partial)-1);
	fdt_setprop(blob,bad,"#address-cells","x",1);
	fdt_setprop(blob,bad,"numa-node-id","x",1);
	fdt_setprop(blob,bad,"test,bytes","x",1);
	fdt_setprop_string(blob,bad,"status","OK");
	int bus=fdt_add_subnode(blob,0,"bus");
	fdt_setprop_u32(blob,bus,"#address-cells",1);
	fdt_setprop_u32(blob,bus,"#size-cells",1);
	fdt32_t map[]={cpu_to_fdt32(0),cpu_to_fdt32(0),cpu_to_fdt32(0x10000000),cpu_to_fdt32(0x1000)};
	fdt_setprop(blob,bus,"ranges",map,sizeof(map));
	int leaf=fdt_add_subnode(blob,bus,"leaf");
	fdt32_t reg[]={cpu_to_fdt32(0x20),cpu_to_fdt32(0x40)};
	fdt_setprop(blob,leaf,"reg",reg,sizeof(reg));
	fdt_setprop_u32(blob,fdt_node_offset_by_phandle(blob,3),"#interrupt-cells",1);
	fdt_setprop_u32(blob,fdt_path_offset(blob,"/source"),"interrupt-parent",3);
	fdt_setprop_u32(blob,fdt_path_offset(blob,"/source"),"interrupts",17);
	fdt_setprop_u32(blob,fdt_path_offset(blob,"/source"),"test-supply",3);
	bad=fdt_path_offset(blob,"/edge");
	void*corrupt=malloc(fdt_totalsize(blob));
	if(!corrupt){r=ENOMEM;goto done;}
	int prop_offset=fdt_first_property_offset(blob,bad);
	int end_offset=0,next;
	while(fdt_next_tag(blob,end_offset,&next)!=FDT_END)end_offset=next;
	static const char*const faults[]={
		"bad magic","nonempty root name","nameoff past strings",
		"wrapped property length","truncated header",
		"property length past struct block","unbalanced nesting",
		"truncated deep nesting",
	};
	for(unsigned fault=0;fault<ARRAYLEN(faults);fault++){
		memcpy(corrupt,blob,fdt_totalsize(blob));
		char*structure=(char*)corrupt+fdt_off_dt_struct(corrupt);
		struct fdt_property*prop=(void*)(structure+prop_offset);
		if(fault==0)fdt_set_magic(corrupt,0);
		if(fault==1)structure[4]='x';
		if(fault==2)prop->nameoff=cpu_to_fdt32(fdt_size_dt_strings(corrupt));
		if(fault==3)prop->len=cpu_to_fdt32(UINT32_MAX);
		if(fault==4)fdt_set_totalsize(corrupt,FDT_V1_SIZE-1);
		if(fault==5)prop->len=cpu_to_fdt32(fdt_size_dt_struct(corrupt));
		if(fault==6)*(fdt32_t*)structure=cpu_to_fdt32(FDT_END_NODE);
		if(fault==7)*(fdt32_t*)(structure+end_offset)=cpu_to_fdt32(FDT_BEGIN_NODE);
		for(unsigned backend=0;backend<BACKEND_COUNT;backend++)
			check_malformed(faults[fault],backend,corrupt,EINVAL);
	}
	free(corrupt);
	of_node raw_root={.fdt=&blob,.node=0},raw_child;
	int raw_source=fdt_path_offset(blob,"/source"),raw_found=-1;
	check(!of_tree_registered(blob)&&!of_get_child_by_name(&raw_root,"source",&raw_child)&&
		of_node_legacy_offset(&raw_child)==raw_source&&of_parent_offset(blob,raw_source)==0&&
		!of_find_node_offset_by_phandle(blob,3,&raw_found)&&
		raw_found==fdt_node_offset_by_phandle(blob,3),"unregistered blob lookup");
	check(of_get_child_by_name(&raw_root,"source-extra",&raw_child)==ENOENT&&
		of_parent_offset(blob,0)==-FDT_ERR_NOTFOUND&&
		of_find_node_offset_by_phandle(blob,UINT32_MAX,&raw_found)==ENOENT,"unregistered blob miss");
	for(unsigned backend=0;backend<BACKEND_COUNT;backend++){
		of_tree*tree=of_tree_create(blob,(of_backend)backend);
		if(!tree){r=ENOMEM;goto done;}
		of_node root,node,p,e,other;
		of_tree_get_node(tree,0,&root);
		check(!of_find_node_by_path(&root,"/source",&node),"graph source");
		check(of_get_child_by_name(&root,"source-extra",&other)==ENOENT&&
			of_get_child_by_name(&root,"source",NULL)==EINVAL,"invalid child lookup");
		check(!of_graph_get_port_by_id(&node,0,&p),"graph port");
		check(!of_graph_get_endpoint_by_id(&node,0,0,&e),"graph endpoint");
		uint32_t inherited;
		check(!of_get_numa_id(&e,&inherited)&&inherited==7,"positive NUMA inheritance");
		check(!of_graph_get_next_endpoint(&node,NULL,&other)&&of_node_equal(&e,&other),"graph iterator");
		check(of_graph_get_next_endpoint(&node,&other,&other)==ENOENT,"graph iterator end");
		check(!of_find_node_by_phandle(&root,2,&other)&&
			of_node_legacy_offset(&other)==fdt_node_offset_by_phandle(blob,2),"first phandle");
		check(!of_graph_get_remote_endpoint(&e,&other)&&
			of_node_legacy_offset(&other)==fdt_node_offset_by_phandle(blob,3),"graph remote");
		check(!of_graph_get_remote_port_parent(&e,&other)&&
			of_node_legacy_offset(&other)==fdt_path_offset(blob,"/sink"),"graph remote parent");
		if(backend==OF_BACKEND_UNFLATTENED){
			int container=fdt_path_offset(blob,"/source/ports");
			int controller=fdt_node_offset_by_phandle(blob,3);
			fdt32_t zero=0,one=cpu_to_fdt32(1);
			check(!fdt_set_name(blob,container,"xxxxx"),"mutate source graph name");
			check(!of_graph_get_port_by_id(&node,0,&other)&&of_node_equal(&p,&other),"owned graph traversal");
			check(!fdt_setprop_inplace(blob,controller,"#interrupt-cells",&zero,sizeof(zero)),"mutate source IRQ cells");
			unsigned irq,irqs[2],count;
			irq_type type,types[2];
			check(of_irq_get(&node,0,&irq,&type)==EPROBE_DEFER,"owned IRQ decoding");
			check(of_irq_get_array(&node,irqs,types,2,&count)==EPROBE_DEFER&&!count,"owned IRQ array decoding");
			check(!fdt_setprop_inplace(blob,controller,"#interrupt-cells",&one,sizeof(one)),"restore source IRQ cells");
			check(!fdt_set_name(blob,container,"ports"),"restore source graph name");
			const struct fdt_property*binding=fdt_get_property(blob,fdt_path_offset(blob,"/source"),"test-supply",NULL);
			char*name=binding?(char*)fdt_string(blob,fdt32_to_cpu(binding->nameoff)):NULL;
			check(name!=NULL,"source supplier property name");
			if(name){
				char saved=name[5];
				name[5]='x';
				owned_reference reference={0};
				check(!of_find_node_by_phandle(&node,3,&reference.target),"owned supplier target");
				device_for_each_reference(&node,check_owned_reference,&reference);
				check(reference.count==1&&!reference.wrong,"owned supplier property iteration");
				name[5]=saved;
			}
		}
		check(!of_find_node_by_path(&root,"/edge",&node),"edge node");
		check(of_get_address_cells(&node)==-1,"malformed cells");
		uint32_t nid;
		check(of_get_numa_id(&node,&nid)==EINVAL,"malformed NUMA");
		check(of_count_string(&node,"compatible")==-FDT_ERR_BADVALUE,"unterminated compatible");
		check(!of_find_compatible_node(&root,NULL,"test,partial",&other)&&
			of_node_equal(&node,&other),"compatible prefix before malformed tail");
		check(of_is_enabled(&node),"uppercase status");
		uint32_t word;
		word=0xfeedcafe;
		check(of_read_u32(&node,"test,bytes",&word)==-FDT_ERR_BADVALUE&&word==0xfeedcafe,
			"wrong-size integer leaves caller default");
		uint8_t bad8=0x18;
		uint16_t bad16=0x1829;
		uint64_t bad64=0x1829384758697a8bULL;
		uintn_t badn=(uintn_t)0x18293847;
		check(of_read_u8_index(&node,"test,bytes",1,&bad8)==-FDT_ERR_BADOFFSET&&bad8==0x18,
			"u8 index error leaves caller default");
		check(of_read_u16(&node,"test,bytes",&bad16)==-FDT_ERR_BADVALUE&&bad16==0x1829,
			"u16 size error leaves caller default");
		check(of_read_u64(&node,"test,bytes",&bad64)==-FDT_ERR_BADVALUE&&bad64==0x1829384758697a8bULL,
			"u64 size error leaves caller default");
		check(of_read_un(&node,"test,bytes",&badn)==-FDT_ERR_BADVALUE&&badn==(uintn_t)0x18293847,
			"native size error leaves caller default");
		{
			struct device**slot=of_node_device_slot(&node);
			check(slot&&!*slot,"empty device slot");
			if(slot){*slot=(struct device*)&word;check(*of_node_device_slot(&node)==(struct device*)&word,"device slot identity");*slot=NULL;}
		}
		uint64_t address,span,target;
		check(!of_find_node_by_path(&root,"/bus/leaf",&node),"mapped leaf");
		check(of_get_reg(&node,0,&address,&span)&&address==0x20&&span==0x40,"parent bus cell widths");
		check(!of_address_to_resource(&node,0,&address,&span)&&address==0x10000020&&span==0x40,"mapped resource");
		address=0x20;
		check(!of_translate_address(&node,&address)&&address==0x10000020,"nonidentity translation");
		check(!of_find_node_by_path(&root,"/bus",&node),"mapped bus");
		check(of_get_ranges(&node,0,&address,&target,&span)&&address==0&&target==0x10000000&&span==0x1000,"range tuple");
		of_tree_destroy(tree);
	}
done:
	free(blob);return r;
}

static void check_registry(void){
	of_node root=drv_system->of,node;
	device*first=NULL,*second=NULL;
	int r=of_find_node_by_path(&root,"/chosen",&node);
	check(!r,"registry fixture node");
	if(r)return;
	int offset=of_node_legacy_offset(&node);
	check(!device_find_by_node(fdt_address,offset),"registry node initially empty");
	if(device_find_by_node(fdt_address,offset))return;
	first=device_create_by_driver(&slot_test_driver);
	second=device_create_by_driver(&slot_test_driver);
	check(first&&second,"registry test devices");
	if(!first||!second)goto done;
	strlcpy(first->id,"of-slot-first",sizeof(first->id));
	strlcpy(second->id,"of-slot-second",sizeof(second->id));
	if(device_fill_of_node(first,&node)||device_fill_of_node(second,&node)){
		check(false,"registry node assignment");goto done;
	}
	first->bus_unmatched=true;
	if(device_register(drv_system,first)||device_register(drv_system,second)){
		check(false,"registry test registration");goto done;
	}
	check(device_find_by_id(first->id)==first&&device_find_by_id(second->id)==second,"device ID index");
	check(device_find_by_node(fdt_address,offset)==second&&
		device_find_owner_by_node(fdt_address,offset)==second,"owner before placeholder");
	first->bus_unmatched=false;
	check(device_find_by_node(fdt_address,offset)==first,"shared node registration order");
	check(!device_unregister(first),"unregister first owner");
	check(!device_find_by_id(first->id)&&device_find_by_node(fdt_address,offset)==second,"remove first indices");
	check(!device_unregister(second),"unregister last owner");
	check(!device_find_by_id(second->id)&&!device_find_by_node(fdt_address,offset),"empty indices after removal");
done:
	if(first){if(first->bus_registered)(void)device_unregister(first);if(!first->bus_registered)free(first);}
	if(second){if(second->bus_registered)(void)device_unregister(second);if(!second->bus_registered)free(second);}
}

static int check_fixture(const char*name){
	fdt blob=NULL;
	of_tree*trees[BACKEND_COUNT]={0};
	fixture_node ancestor[16];
	char path[1024];
	int*phandle_offsets=NULL;
	int r=of_fixture_load(name,&blob),offset=-1,depth=-1;
	bool small=!strcmp(name,"small");
	unsigned nodes=small?300U:5310U;
	if(r)return r;
	for(unsigned backend=0;backend<BACKEND_COUNT;backend++){
		trees[backend]=of_tree_create(blob,(of_backend)backend);
		if(!trees[backend]){r=errno?:ENOMEM;goto done;}
	}
	phandle_offsets=malloc(nodes*sizeof(*phandle_offsets));
	if(!phandle_offsets){r=ENOMEM;goto done;}
	for(unsigned i=0;i<nodes;i++)phandle_offsets[i]=-FDT_ERR_NOTFOUND;
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0){
		uint32_t phandle=fdt_get_phandle(blob,offset);
		if(!phandle||phandle==UINT32_MAX)continue;
		if(phandle>=nodes){r=EINVAL;goto done;}
		if(phandle_offsets[phandle]<0)phandle_offsets[phandle]=offset;
	}
	unsigned visited=0;
	int controller=phandle_offsets[1];
	offset=depth=-1;
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0){
		if((unsigned)depth>=ARRAYLEN(ancestor)){r=EOVERFLOW;goto done;}
		fixture_node parent=depth?ancestor[depth-1]:(fixture_node){
			.offset=-FDT_ERR_NOTFOUND,.ac=-FDT_ERR_NOTFOUND,.sc=-FDT_ERR_NOTFOUND,
		};
		int length;
		const char*node_name=fdt_get_name(blob,offset,&length);
		size_t used=parent.path_length;
		if(!node_name||length<0||used+(size_t)length+2>sizeof(path)){r=EINVAL;goto done;}
		path[used]='/';
		memcpy(path+used+1,node_name,(size_t)length+1);
		fixture_node*oracle=&ancestor[depth];
		*oracle=(fixture_node){
			.offset=offset,.path_length=depth?used+(size_t)length+1:0,
			.ac=fixture_cells(blob,offset,"#address-cells",parent.ac),
			.sc=fixture_cells(blob,offset,"#size-cells",parent.sc),
		};
		if(small){
			char raw[1024];
			check(fdt_parent_offset(blob,offset)==parent.offset&&
				!fdt_get_path(blob,offset,raw,sizeof(raw))&&!strcmp(raw,path),"fixture topology oracle");
		}
		for(unsigned backend=0;backend<BACKEND_COUNT;backend++)
			check_node(blob,trees[backend],trees[0],oracle,parent.offset,path,controller,
				phandle_offsets,(of_backend)backend);
		if(!(++visited%1024))log_debug("%s: checked %u nodes",name,visited);
	}
	of_tree_stats stats;
	of_tree_get_stats(trees[1],&stats);
	check(visited==nodes&&stats.nodes==nodes,"fixture node count");
	check(stats.properties==(small?1600U:24511U),"fixture property count");
	for(unsigned backend=0;backend<BACKEND_COUNT;backend++){
		of_tree_stats actual;
		of_tree_get_stats(trees[backend],&actual);
		check(actual.nodes==stats.nodes&&actual.properties==stats.properties,"backend counts");
		of_node root,node,provider;
		check(!of_tree_get_root(trees[backend],&root),"root");
		int walk_offset=-1,walk_depth=-1;
		int next;
		size_t walked=0;
		for(next=of_get_next_node(&root,NULL,&node);!next;next=of_get_next_node(&root,&node,&node)){
			walk_offset=fdt_next_node(blob,walk_offset,&walk_depth);
			check(walk_depth>=0&&of_node_legacy_offset(&node)==walk_offset,"all-node traversal order");
			walked++;
		}
		check(next==ENOENT&&walked==stats.nodes,"all-node traversal ends");
		of_node foreign;
		check(!of_tree_get_root(trees[(backend+1)%BACKEND_COUNT],&foreign)&&
			!of_node_same_tree(&root,&foreign)&&of_get_next_node(&root,&foreign,&node)==EINVAL,"traversal rejects foreign tree");
		check(of_tree_get_node(trees[backend],offset,&node)==ENOENT,"end sentinel rejected");
		int previous=-1;
		for(int error=of_find_compatible_node(&root,NULL,"test,shape",&node);!error;
			error=of_find_compatible_node(&root,&node,"test,shape",&node)){
			previous=fdt_node_offset_by_compatible(blob,previous,"test,shape");
			check(of_node_legacy_offset(&node)==previous,"compatible iteration order");
		}
		check(fdt_node_offset_by_compatible(blob,previous,"test,shape")<0,"compatible end");
		check(!of_find_node_by_path(&root,"/soc/device@7000",&node),"consumer fixture");
		char*path=of_get_path(&node,NULL);
		check(path&&!strcmp(path,"/soc/device@7000"),"allocated path");free(path);
		uint64_t address,size;
		check(!of_address_to_resource(&node,0,&address,&size)&&address==0x7000&&size==0x1000,"identity resource");
		uint32_t nid;
		check(of_get_numa_id(&node,&nid)==ENOENT,"missing NUMA inheritance");
		check(of_count_phandle_with_args(&node,"clocks","#clock-cells")==1,"count phandle args");
		of_phandle_args args;
		check(!of_parse_phandle_with_args(&node,"clocks","#clock-cells",0,&args)&&args.args_count==1&&args.args[0]==7,"parse phandle args");
		check(!of_find_node_by_phandle(&root,2,&provider)&&of_node_equal(&provider,&args.node),"provider");
		check(!of_parse_phandle_with_fixed_args(&node,"clocks",1,0,&args),"fixed phandle args");
		check(!of_parse_phandle_with_args_by_name(&node,"clocks","#clock-cells","clock-names","core",&args),"named phandle args");
		check(of_count_string(&node,"test,strings")==2,"string count");
		char*text=of_read_string(&node,"test,strings",NULL);
		check(text&&!strcmp(text,"first"),"read string");free(text);
		text=of_read_string_index(&node,"test,strings",1,NULL);
		check(text&&!strcmp(text,"second"),"read string index");free(text);
		of_node ref;
		of_tree_get_node(trees[0],of_node_legacy_offset(&node),&ref);
		check_numbers(&node,&ref,"test,bytes");
		uint8_t u8;uint16_t u16;uint32_t u32;uint64_t u64;
		check(!of_read_u8(&node,"test,bytes",&u8)&&u8==1,"u8 reference");
		check(!of_read_u16(&node,"test,bytes",&u16)&&u16==0x0102,"u16 reference");
		check(!of_read_u32(&node,"test,bytes",&u32)&&u32==0x01020304,"u32 reference");
		check(!of_read_u64(&node,"test,bytes",&u64)&&u64==0x0102030405060708ULL,"u64 reference");
		check(of_read_u32_index(&node,"test,bytes",2,&u32)==-FDT_ERR_BADOFFSET,"index end");
		u32=0xfeedcafe;
		check(of_read_u32(&node,"missing",&u32)==-FDT_ERR_NOTFOUND&&u32==0xfeedcafe,
			"missing integer leaves caller default");
		check_failed_reads_preserve(&node);
		check(!of_get_parent(&node,&provider),"consumer parent");
		check(of_is_child_enabled(&provider,"/device@7000")==of_is_enabled(&node),"child enabled");
		check(of_is_child_compatible(&provider,"/device@7000","test,shape"),"child compatible");
	}
done:
	for(unsigned backend=0;backend<BACKEND_COUNT;backend++)of_tree_destroy(trees[backend]);
	free(phandle_offsets);free(blob);
	return r;
}

static int conformance(void){
	passed=failed=0;
	check(!of_tree_create(NULL,OF_BACKEND_INDEX),"reject absent blob");
	of_node invalid={0};
	check(!of_node_is_valid(&invalid)&&!of_get_property(&invalid,"status",NULL),"invalid handle");
	check(device_find_by_node(fdt_address,0)==drv_system,"early root device indexed");
	of_node main_root;
	check(!of_get_root(&main_root)&&device_find_by_of_node(&main_root)==drv_system,"opaque early root lookup");
	of_tree*wrapped=of_tree_create(fdt_address,OF_BACKEND_BLOB);
	check(wrapped!=NULL,"wrap the main blob with the reference backend");
	if(wrapped){
		of_node root;
		check(!of_tree_get_node(wrapped,0,&root)&&of_node_tree(&root)==wrapped,"explicit backend wins over default");
		struct device**slot=of_node_device_slot(&root);
		check(slot&&!*slot,"explicit wrapper keeps its own device slots");
		of_tree_destroy(wrapped);
	}
	int r=check_fixture("small");
	if(!r)r=check_fixture("large");
	if(!r)r=check_edges();
	if(!r)check_registry();
	log_info("of API conformance: %u passed, %u failed",passed,failed);
	return r?r:!passed||failed?EIO:0;
}

static int boot_inventory(void){
	size_t count=0;
	device**devices=device_bus_snapshot(&count);
	if(!devices)return errno?:ENODEV;
	unsigned errors=0;
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		char path[1024]="-";
		if(device_find_by_id(dev->id)!=dev)errors++;
		if(of_node_is_valid(&dev->of)){
			if(of_node_full_name(&dev->of,path,sizeof(path)))errors++;
			device*expected=NULL,*placeholder=NULL;
			for(size_t j=0;j<count;j++){
				device*candidate=devices[j];
				if(!candidate->driver||!of_node_equal(&candidate->of,&dev->of))continue;
				if(!candidate->bus_unmatched){expected=candidate;break;}
				if(!placeholder)placeholder=candidate;
			}
			if(device_find_by_node(of_node_get_fdt(&dev->of),of_node_legacy_offset(&dev->of))!=
				(expected?:placeholder))errors++;
			if(device_find_by_of_node(&dev->of)!=(expected?:placeholder))errors++;
		}
		log_debug("boot device: %s %s %s %s",dev->id,path,
			dev->driver?dev->driver->id:"-",device_bus_status(dev));
	}
	if(device_find_by_node(fdt_address,0)!=drv_system)errors++;
	device_bus_snapshot_put(devices,count);
	log_debug("OF boot inventory: %zu devices, %u failed",count,errors);
	return errors?EIO:0;
}

static int unflattened_smoke(void){
	fdt blob=NULL;
	int r=of_fixture_load("small",&blob);
	if(r)return r;
	of_tree*tree=of_tree_create(blob,OF_BACKEND_UNFLATTENED);
	if(!tree){free(blob);return ENODEV;}
	of_node root;
	r=of_tree_get_node(tree,0,&root);
	const char*model=r?NULL:of_property_string(&root,"compatible",0,NULL);
	if(!model||in_blob(blob,model))r=EIO;
	if(!r){
		char*original=(char*)fdt_getprop(blob,0,"compatible",NULL);
		char saved=*original;
		*original=saved=='x'?'y':'x';
		const char*copied=of_property_string(&root,"compatible",0,NULL);
		if(!copied||*copied!=saved)r=EIO;
		*original=saved;
		of_node soc;
		int offset=fdt_path_offset(blob,"/soc");
		if(offset<0||fdt_set_name(blob,offset,"xxx"))r=EIO;
		else{
			if(of_get_child_by_name(&root,"soc",&soc))r=EIO;
			if(fdt_set_name(blob,offset,"soc"))r=EIO;
		}
	}
	of_tree_destroy(tree);free(blob);
	return r;
}

static int policy_smoke(void){
	of_backend backend;
	uint64_t gib=1024ULL*1024*1024;
	if(of_tree_policy(0,NULL,&backend)||backend!=OF_BACKEND_INDEX)return EIO;
	if(of_tree_policy(2*gib-1,"auto",&backend)||backend!=OF_BACKEND_INDEX)return EIO;
	if(of_tree_policy(2*gib,NULL,&backend)||backend!=OF_BACKEND_UNFLATTENED)return EIO;
	if(of_tree_policy(UINT64_MAX,"",&backend)||backend!=OF_BACKEND_UNFLATTENED)return EIO;
	if(of_tree_policy(0,"unflattened",&backend)||backend!=OF_BACKEND_UNFLATTENED)return EIO;
	if(of_tree_policy(4*gib,"index",&backend)||backend!=OF_BACKEND_INDEX)return EIO;
	if(of_tree_policy(4*gib,"blob",&backend)||backend!=OF_BACKEND_BLOB)return EIO;
	if(of_tree_policy(gib,"tree",&backend)!=EINVAL||of_tree_policy(gib,"invalid",&backend)!=EINVAL)return EIO;
	if(of_tree_policy(gib,NULL,NULL)!=EINVAL)return EIO;
	if(of_tree_fallback(OF_BACKEND_UNFLATTENED,&backend)||backend!=OF_BACKEND_INDEX)return EIO;
	if(of_tree_fallback(OF_BACKEND_INDEX,&backend)||backend!=OF_BACKEND_BLOB)return EIO;
	if(of_tree_fallback(OF_BACKEND_BLOB,&backend)!=ENOENT)return EIO;
	return 0;
}

REGISTER_DRIVER_SELFTEST(of_api_conformance,"of-api-conformance",
	"OF blob/index/unflattened API conformance",conformance,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(of_boot_inventory,"of-boot",
	"OF boot device inventory and registry",boot_inventory,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(of_unflattened_smoke,"of-unflattened",
	"OF unflattened backend ownership",unflattened_smoke,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(of_policy_smoke,"of-policy",
	"OF RAM policy and fallback chain",policy_smoke,SELFTEST_EXPLICIT);
