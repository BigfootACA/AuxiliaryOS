/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test-private.h"
#include"../../../firmware/acpi/aml/aml-private.h"

static void package_boundaries(void){
	const size_t bodies[]={0,62,63,4093,4094,1048572,1048573};
	for(unsigned i=0;i<ARRAY_SIZE(bodies);i++){
		uint8_t encoded[4]={0};
		size_t count=0;
		int error=aml_package_length(bodies[i],&count);
		if(error){
			acpi_generation_check(false,"measure an AML package boundary");
			continue;
		}
		acpi_generation_check(aml_write_package_length(encoded,bodies[i])==count,"write the measured AML package length");
		unsigned following=encoded[0]>>6;
		size_t decoded=following?encoded[0]&15:encoded[0]&63;
		for(unsigned j=0;j<following;j++)decoded|=(size_t)encoded[j+1]<<(4+j*8);
		acpi_generation_check(decoded==bodies[i]+count&&following+1==count,"decode each package-length width across its boundary");
	}
}

void acpi_aml_tests(void){
	package_boundaries();
	aml_tree*tree=aml_tree_create(65536);
	acpi_generation_check(tree!=NULL,"create a quota-controlled structured AML tree");
	if(!tree)return;
	aml_node*root=aml_tree_root(tree),*scope=aml_scope(root,"\\_SB_"),*dev=scope?aml_device(scope,"COM0"):NULL;
	acpi_generation_check(scope&&dev,"construct an absolute scope and a device declaration");
	if(!dev)goto done;
	aml_node*hid=aml_name(dev,"_HID");
	acpi_generation_check(hid&&aml_string(hid,"ARMH0011"),"create an ACPI UART hardware ID through a typed name and string");
	aml_node*uid=aml_name(dev,"_UID");
	acpi_generation_check(uid&&aml_integer(uid,0),"encode an optimized zero UID");
	acpi_generation_check(!aml_name(dev,"_UID")&&errno==EEXIST,"reject duplicate declarations within a device");
	aml_node*alias=aml_scope(root,"\\_SB_.COM0");
	acpi_generation_check(alias&&!aml_name(alias,"_UID")&&errno==EEXIST,"detect duplicate paths reached through a reopened absolute scope");
	acpi_generation_check(!aml_device(scope,"bad0")&&errno==EINVAL,"reject lowercase ACPI declaration names");
	acpi_generation_check(!aml_scope(root,"^TEST")&&errno==EINVAL,"reject namespace traversal above the root");
	acpi_resources*resources=acpi_resources_create(128);
	if(resources){
		int error=acpi_resources_memory32(resources,0x9000000,0x1000,true);
		if(!error)error=acpi_resources_interrupt(resources,33,ACPI_RESOURCE_IRQ_LEVEL,ACPI_RESOURCE_IRQ_HIGH,false);
		if(!error)error=acpi_resources_finish(resources);
		size_t bytes=0;
		const void*data=acpi_resources_data(resources,&bytes);
		aml_node*crs=aml_name(dev,"_CRS");
		acpi_generation_check(!error&&data&&crs&&aml_buffer(crs,data,bytes),"own a resource-template buffer independently of its builder");
		acpi_resources_destroy(resources);
	}else acpi_generation_check(false,"allocate a UART resource template");
	aml_node*method=aml_method(dev,"_STA",(aml_method_attributes){0}),*ret=method?aml_return(method):NULL;
	acpi_generation_check(ret&&aml_integer(ret,15),"create a zero-argument method returning device status");
	size_t size=0;
	acpi_generation_check(aml_tree_emit(tree,NULL,&size)==ENOSPC&&size>0,"report the exact serialized AML size before allocating");
	uint8_t*bytes=malloc(size+sizeof(acpi_header));
	if(!bytes)goto done;
	memset(bytes,0x5a,size+sizeof(acpi_header));
	size_t short_size=size-1;
	uint32_t before=crc32(bytes,size);
	acpi_generation_check(aml_tree_emit(tree,bytes,&short_size)==ENOSPC&&short_size==size,"a short AML destination reports its exact required size");
	acpi_generation_check(crc32(bytes,size)==before,"short-buffer serialization does not write partial AML");
	acpi_generation_check(!aml_tree_emit(tree,bytes+sizeof(acpi_header),&size),"serialize the complete structured device tree");
	acpi_header*header=(void*)bytes;
	memset(header,0,sizeof(*header));
	memcpy(header->signature,"DSDT",4);
	header->length=sizeof(*header)+size;
	header->revision=2;
	memcpy(header->oem_id,"AUXOS ",6);
	memcpy(header->oem_table_id,"AMLTEST ",8);
	memcpy(header->creator_id,"AUX ",4);
	header->checksum=0-acpi_checksum(header,header->length);
	acpi_test_export_aml(bytes,header->length);
	free(bytes);
	size_t alias_size=1024;
	acpi_generation_check(aml_tree_emit(tree,root,&alias_size)==EINVAL,"reject serialization into the tree's own metadata");
	aml_node*bad=aml_name(dev,"BAD0");
	acpi_generation_check(bad!=NULL,"construct an incomplete declaration to test validation");
	size_t invalid_size=256;
	uint8_t invalid[256];
	memset(invalid,0x5a,sizeof(invalid));
	acpi_generation_check(aml_tree_emit(tree,invalid,&invalid_size)==EINVAL&&invalid[0]==0x5a,"invalid nodes never produce partial AML");
done:
	aml_tree_destroy(tree);
}
