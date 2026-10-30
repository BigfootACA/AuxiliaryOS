/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"set-private.h"

/* This private reader uses an offset namespace, never a host/guest pointer.
 * The snapshot materializer replaces every reference before publication. */
#define ACPI_ASSEMBLY_ORIGIN UINT64_C(0x1000)

typedef struct acpi_assembly{
	uint8_t*bytes;
	size_t size;
}acpi_assembly;

static int read_assembly(void*context,uint64_t address,void*buffer,size_t size){
	acpi_assembly*assembly=context;
	if(address<ACPI_ASSEMBLY_ORIGIN||address-ACPI_ASSEMBLY_ORIGIN>assembly->size)return EFAULT;
	size_t offset=address-ACPI_ASSEMBLY_ORIGIN;
	if(size>assembly->size-offset)return EFAULT;
	memcpy(buffer,assembly->bytes+offset,size);
	return 0;
}

static uint64_t link_address(const uint32_t*offsets,acpi_table_token token){
	return token?ACPI_ASSEMBLY_ORIGIN+offsets[token-1]:0;
}

static int validate_set(const acpi_set_builder*builder,unsigned*root_count){
	unsigned fadt_count=0;
	*root_count=0;
	for(unsigned i=0;i<builder->count;i++){
		const acpi_set_item*item=builder->items+i;
		if(item->root)(*root_count)++;
		if(item->kind==ACPI_SET_DESCRIPTION&&!memcmp(((acpi_header*)item->bytes)->signature,"FACP",4)){
			fadt_count++;
			if(!item->dsdt)return EINVAL;
		}
		if(item->root)continue;
		bool referenced=false;
		for(unsigned j=0;j<builder->count;j++){
			const acpi_set_item*origin=builder->items+j;
			if(origin->dsdt==i+1||origin->facs==i+1||origin->asset==i+1)referenced=true;
		}
		if(!referenced)return EINVAL;
	}
	if(fadt_count!=1)return EINVAL;
	return 0;
}

acpi_snapshot*acpi_set_assemble_locked(acpi_set_builder*builder){
	unsigned root_count;
	int error=validate_set(builder,&root_count);
	if(error)EPRET(error);
	uint32_t offsets[ACPI_NODE_LIMIT]={0};
	size_t xsdt_offset=round_up(sizeof(acpi_rsdp),8);
	size_t xsdt_size=sizeof(acpi_header)+root_count*sizeof(uint64_t);
	size_t size=xsdt_offset+xsdt_size;
	for(unsigned i=0;i<builder->count;i++){
		size=round_up(size,64);
		if(size>ACPI_SOURCE_LIMIT-builder->items[i].size)EPRET(E2BIG);
		offsets[i]=size;
		size+=builder->items[i].size;
	}
	acpi_assembly assembly={.bytes=zalloc(size),.size=size};
	if(!assembly.bytes)return NULL;
	acpi_rsdp*rsdp=(void*)assembly.bytes;
	memcpy(rsdp->signature,"RSD PTR ",8);
	memcpy(rsdp->oem_id,builder->identity.oem_id,sizeof(rsdp->oem_id));
	rsdp->revision=2;
	rsdp->length=sizeof(*rsdp);
	rsdp->xsdt=ACPI_ASSEMBLY_ORIGIN+xsdt_offset;
	acpi_header*xsdt=(void*)(assembly.bytes+xsdt_offset);
	acpi_set_header(xsdt,&builder->identity,"XSDT",1,xsdt_size);
	unsigned root_index=0;
	for(unsigned i=0;i<builder->count;i++){
		const acpi_set_item*item=builder->items+i;
		void*target=assembly.bytes+offsets[i];
		memcpy(target,item->bytes,item->size);
		if(item->root){
			uint64_t address=ACPI_ASSEMBLY_ORIGIN+offsets[i];
			memcpy((uint8_t*)xsdt+sizeof(*xsdt)+root_index++*sizeof(address),&address,sizeof(address));
		}
		if(item->kind!=ACPI_SET_DESCRIPTION)continue;
		acpi_header*header=target;
		if(!memcmp(header->signature,"FACP",4)){
			acpi_fadt_links*fadt=target;
			fadt->dsdt=fadt->x_dsdt=link_address(offsets,item->dsdt);
			fadt->firmware_ctrl=fadt->x_firmware_ctrl=link_address(offsets,item->facs);
		}else if(!memcmp(header->signature,"BGRT",4)){
			acpi_bgrt*bgrt=target;
			bgrt->image=link_address(offsets,item->asset);
		}
		header->checksum=0;
		header->checksum=0-acpi_checksum(header,item->size);
	}
	xsdt->checksum=0-acpi_checksum(xsdt,xsdt_size);
	rsdp->checksum=0-acpi_checksum(rsdp,offsetof(acpi_rsdp,length));
	rsdp->extended_checksum=0-acpi_checksum(rsdp,sizeof(*rsdp));
	acpi_snapshot*snapshot=acpi_snapshot_capture(ACPI_ASSEMBLY_ORIGIN,read_assembly,&assembly);
	if(snapshot)snapshot->provenance=ACPI_TABLE_GENERATED;
	int saved_error=errno;
	free(assembly.bytes);
	errno=saved_error;
	return snapshot;
}
