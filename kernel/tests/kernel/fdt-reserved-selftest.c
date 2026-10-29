/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "fdt-reserved-test"
#include<kernel/tests/selftest.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<errno.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<libfdt.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int reserved_tree(fdt tree,unsigned cells,size_t capacity){
	int parent,node;
	if(fdt_create_empty_tree(tree,capacity))return -1;
	if(fdt_setprop_u32(tree,0,"#address-cells",cells)||fdt_setprop_u32(tree,0,"#size-cells",cells))return -1;
	if((parent=fdt_add_subnode(tree,0,"reserved-memory"))<0)return -1;
	if(fdt_setprop_u32(tree,parent,"#address-cells",cells)||fdt_setprop_u32(tree,parent,"#size-cells",cells)||
	   fdt_setprop(tree,parent,"ranges",NULL,0))return -1;
	if((node=fdt_add_subnode(tree,parent,"console"))<0)return -1;
	return node;
}

static int many_allocations(void){
	fdt tree=zalloc(16384);
	fdt64_t range[]={cpu_to_fdt64(0x80000000),cpu_to_fdt64(0x400000)};
	char name[32];
	uint64_t base,size;
	int parent,node,r=EIO;
	if(!tree)return ENOMEM;
	if((node=reserved_tree(tree,2,16384))<0)goto out;
	parent=fdt_parent_offset(tree,node);
	for(unsigned i=0;i<64;i++){
		snprintf(name,sizeof(name),"region-%u",i);
		if((node=fdt_add_subnode(tree,parent,name))<0||
		   fdt_setprop_u64(tree,node,"size",0x1000)||
		   fdt_setprop(tree,node,"alloc-ranges",range,sizeof(range)))goto out;
	}
	for(unsigned i=0;i<64;i++){
		snprintf(name,sizeof(name),"region-%u",i);
		node=fdt_subnode_offset(tree,parent,name);
		check(fdt_set_reserved_alloc(tree,node,0x80000000+i*0x2000,0x1000),
			"retain every placement beyond the early eight-entry limit");
	}
	for(unsigned i=0;i<64;i++){
		snprintf(name,sizeof(name),"region-%u",i);
		node=fdt_subnode_offset(tree,parent,name);
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)&&
		      base==0x80000000+i*0x2000&&size==0x1000,
			"resolve each independently retained dynamic reservation");
	}
	fdt_clear_reserved_allocs(tree);
	check(!fdt_get_reserved_reg(tree,node,0,&base,&size),
		"clearing a tree releases its dynamic placements");
	r=0;
out:
	fdt_clear_reserved_allocs(tree);
	free(tree);
	return r;
}

static int reserved_selftest(void){
	fdt tree=zalloc(4096);
	uint64_t base,size;
	int node,r=EIO;
	passed=failed=0;
	if(!tree)return ENOMEM;
	for(unsigned cells=1;cells<=2;cells++){
		fdt32_t ranges[]={0,cpu_to_fdt32(0xc2000000),0,cpu_to_fdt32(0x400000)};
		fdt32_t requested[]={0,cpu_to_fdt32(0x400000)};
		fdt32_t tuple[4];
		uint64_t length,alignment,allocated;
		fdt_clear_reserved_allocs(tree);
		if((node=reserved_tree(tree,cells,4096))<0)goto out;
		if(cells==1)tuple[0]=ranges[1],tuple[1]=ranges[3];
		else memcpy(tuple,ranges,sizeof(tuple));
		#define SET(_name,_data,_length) do{if(fdt_setprop(tree,node,_name,_data,_length))goto out;}while(0)
		SET("size",requested+2-cells,cells*sizeof(fdt32_t));
		SET("alloc-ranges",tuple,2*cells*sizeof(fdt32_t));
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)&&base==0xc2000000&&size==0x400000,
			"resolve a fixed allocation with the parent's cell widths");
		check(!fdt_get_reserved_reg(tree,node,1,&base,&size)&&!base&&!size,
			"a single allocation has no second resource");
		SET("alignment",requested+2-cells,cells*sizeof(fdt32_t));
		check(fdt_get_reserved_reg(tree,node,0,&base,&size),"accept an aligned fixed range");
		requested[1]=cpu_to_fdt32(0x400001);
		SET("alignment",requested+2-cells,cells*sizeof(fdt32_t));
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size),"reject non-power-of-two alignment");
		requested[1]=cpu_to_fdt32(0x4000000);
		SET("alignment",requested+2-cells,cells*sizeof(fdt32_t));
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size),"reject an unaligned fixed range");
		if(fdt_delprop(tree,node,"alignment"))goto out;
		requested[1]=cpu_to_fdt32(0x200000);
		SET("size",requested+2-cells,cells*sizeof(fdt32_t));
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size),"flexible allocations require an allocator");
		check(fdt_get_reserved_alloc(tree,node,0,&base,&length,&size,&alignment)&&
		      base==0xc2000000&&length==0x400000&&size==0x200000&&!alignment,
		      "report a flexible allocation request and its containing range");
		check(!fdt_get_reserved_alloc(tree,node,1,&base,&length,&size,&alignment),
		      "a single alloc-ranges tuple has no second range");
		check(fdt_set_reserved_alloc(tree,node,0xc2200000,0x200000),
		      "record an allocator-chosen placement");
		check(fdt_get_reserved_reg(tree,node,0,&allocated,&size)&&
		      allocated==0xc2200000&&size==0x200000,
		      "reserved-memory resolution returns the allocator's placement");
		check(!fdt_set_reserved_alloc(tree,node,0xc2f00000,0x200000),
		      "reject a placement outside alloc-ranges");
		SET("reg",tuple,2*cells*sizeof(fdt32_t));
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)&&base==0xc2000000&&size==0x400000,
			"static reg takes precedence over allocation properties");
		SET("reg",tuple,sizeof(fdt32_t));
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size),"malformed reg cannot fall back to allocation properties");
		SET("reg",tuple,2*cells*sizeof(fdt32_t));
		SET("status","disabled",sizeof("disabled"));
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size),"disabled reserved regions are ignored");
		#undef SET
	}
	if((node=reserved_tree(tree,2,4096))<0)goto out;
	{
		const fdt64_t overflow[]={cpu_to_fdt64(UINT64_MAX-4095),cpu_to_fdt64(4096)};
		if(fdt_setprop(tree,node,"reg",overflow,sizeof(overflow)))goto out;
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size),"reject overflowing physical extents");
		if(fdt_setprop_u64(tree,node,"size",4096)||
		   fdt_setprop(tree,node,"alloc-ranges",overflow,sizeof(overflow))||fdt_delprop(tree,node,"reg"))goto out;
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size),"reject overflowing fixed allocations");
	}
	r=many_allocations();
	if(!r&&failed)r=EIO;
out:
	if(r&&!failed)failed++,log_error("FAIL: construct reserved-memory fixture");
	fdt_clear_reserved_allocs(tree);
	free(tree);
	log_info("reserved memory self test done: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(fdt_reserved,"fdt-reserved","Fixed reserved-memory resource resolution",reserved_selftest,SELFTEST_DEFAULT);
