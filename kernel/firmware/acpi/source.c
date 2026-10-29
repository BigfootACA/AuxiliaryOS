/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-private.h"
#include<kernel/core/log.h>

_Static_assert(sizeof(acpi_header)==36,"ACPI description header");
_Static_assert(sizeof(acpi_rsdp)==36,"ACPI 2.0 RSDP");
_Static_assert(offsetof(acpi_fadt_links,x_firmware_ctrl)==132,"FADT X_FIRMWARE_CTRL");
_Static_assert(offsetof(acpi_fadt_links,x_dsdt)==140,"FADT X_DSDT");
_Static_assert(sizeof(acpi_bgrt)==56,"BGRT image descriptor");

uint8_t acpi_checksum(const void*buffer,size_t size){
	const uint8_t*bytes=buffer;
	uint8_t sum=0;
	for(size_t i=0;i<size;i++)sum+=bytes[i];
	return sum;
}

static int read_bytes(acpi_source_read read,void*context,uint64_t address,void*buffer,size_t size){
	if(!address||!size||address>UINT64_MAX-size)return EOVERFLOW;
	return read(context,address,buffer,size);
}

static int validate_source(acpi_source_read read,void*context,uint64_t address,size_t size,bool checksum){
	uint8_t buffer[256],sum=0;
	while(size){
		size_t count=MIN(size,sizeof(buffer));
		int error=read_bytes(read,context,address,buffer,count);
		if(error)return error;
		sum+=acpi_checksum(buffer,count);
		address+=count;
		size-=count;
	}
	return checksum&&sum?EINVAL:0;
}

static int add_node(acpi_graph*graph,uint64_t address,size_t length,acpi_node_kind kind,const char*signature,uint16_t*index){
	acpi_region_kind region=kind==ACPI_NODE_FACS?ACPI_REGION_NVS:ACPI_REGION_RECLAIM;
	if(!address||!length||length>ACPI_SOURCE_LIMIT||address>UINT64_MAX-length)return EOVERFLOW;
	for(unsigned i=0;i<graph->count;i++){
		acpi_node*node=graph->nodes+i;
		if(address<node->source+node->length&&node->source<address+length)return EEXIST;
	}
	if(graph->count==ACPI_NODE_LIMIT)return E2BIG;
	size_t offset=round_up(graph->sizes[region],kind==ACPI_NODE_FACS?64:8);
	if(offset>ACPI_SOURCE_LIMIT-length)return E2BIG;
	if(offset+length+graph->sizes[region==ACPI_REGION_RECLAIM?ACPI_REGION_NVS:ACPI_REGION_RECLAIM]>ACPI_SOURCE_LIMIT)return E2BIG;
	*index=graph->count++;
	acpi_node*node=graph->nodes+*index;
	*node=(acpi_node){
		.source=address,
		.length=length,
		.offset=offset,
		.dsdt=ACPI_NODE_ABSENT,
		.facs=ACPI_NODE_ABSENT,
		.asset=ACPI_NODE_ABSENT,
		.kind=kind,
		.region=region,
	};
	if(signature)memcpy(node->signature,signature,sizeof(node->signature));
	graph->sizes[region]=offset+length;
	return 0;
}

static int add_table(acpi_graph*graph,uint64_t address,const char*expected,acpi_source_read read,void*context,uint16_t*index){
	acpi_header header;
	int error=read_bytes(read,context,address,&header,sizeof(header));
	if(error)return error;
	if(expected&&memcmp(header.signature,expected,sizeof(header.signature)))return EINVAL;
	if(header.length<sizeof(header)||header.length>ACPI_SOURCE_LIMIT)return EINVAL;
	if(address>UINT64_MAX-header.length)return EOVERFLOW;
	if((error=validate_source(read,context,address,header.length,true)))return error;
	return add_node(graph,address,header.length,ACPI_NODE_TABLE,header.signature,index);
}

static int add_fadt_links(acpi_graph*graph,unsigned index,acpi_source_read read,void*context){
	acpi_node*node=graph->nodes+index;
	acpi_fadt_links links={0};
	int error;
	if(node->length<offsetof(acpi_fadt_links,x_firmware_ctrl))return EINVAL;
	if((error=read_bytes(read,context,node->source,&links,MIN(node->length,sizeof(links)))))return error;
	uint64_t dsdt=links.dsdt,facs=links.firmware_ctrl;
	if(node->length>=offsetof(acpi_fadt_links,x_dsdt)&&links.x_firmware_ctrl)facs=links.x_firmware_ctrl;
	if(node->length>=sizeof(links)&&links.x_dsdt)dsdt=links.x_dsdt;
	if(!dsdt)return EINVAL;
	if((error=add_table(graph,dsdt,"DSDT",read,context,&node->dsdt)))return error;
	if(!facs)return 0;
	struct{char signature[4];uint32_t length;}header;
	if((error=read_bytes(read,context,facs,&header,sizeof(header))))return error;
	if(memcmp(header.signature,"FACS",4)||header.length<64||header.length>ACPI_SOURCE_LIMIT)return EINVAL;
	if((error=validate_source(read,context,facs,header.length,false)))return error;
	return add_node(graph,facs,header.length,ACPI_NODE_FACS,header.signature,&node->facs);
}

static int add_bgrt_image(acpi_graph*graph,unsigned index,acpi_source_read read,void*context){
	acpi_node*node=graph->nodes+index;
	acpi_bgrt bgrt;
	uint8_t header[14];
	uint32_t size;
	int error;
	if(node->length<sizeof(bgrt)){
		log_info("acpi-tables: BGRT is too short; keeping the table without its image");
		return 0;
	}
	if((error=read_bytes(read,context,node->source,&bgrt,sizeof(bgrt))))return error;
	if(!bgrt.image)return 0;
	/* Only the boot logo bitmap format is relocatable.  Firmware may use a
	 * private image type; preserve the table but leave its asset in place. */
	if(bgrt.image_type)return 0;
	if((error=read_bytes(read,context,bgrt.image,header,sizeof(header)))){
		log_info("acpi-tables: BGRT image cannot be read (%s); keeping the table without its image",strerror(error));
		return 0;
	}
	memcpy(&size,header+2,sizeof(size));
	if(memcmp(header,"BM",2)||size<54||size>ACPI_SOURCE_LIMIT){
		log_info("acpi-tables: BGRT image is not a usable bitmap; keeping the table without its image");
		return 0;
	}
	if((error=validate_source(read,context,bgrt.image,size,false))){
		log_info("acpi-tables: BGRT image cannot be preserved (%s); keeping the table without its image",strerror(error));
		return 0;
	}
	if((error=add_node(graph,bgrt.image,size,ACPI_NODE_BUFFER,NULL,&node->asset))){
		log_info("acpi-tables: BGRT image cannot be relocated (%s); keeping the table without its image",strerror(error));
		return 0;
	}
	return 0;
}

int acpi_graph_discover(acpi_graph*graph,uint64_t root,acpi_source_read read,void*context){
	acpi_rsdp rsdp;
	uint16_t index;
	int error;
	if(!graph||!read)return EINVAL;
	memset(graph,0,sizeof(*graph));
	if((error=read_bytes(read,context,root,&rsdp,sizeof(rsdp))))return error;
	if(memcmp(rsdp.signature,"RSD PTR ",8)||rsdp.revision<2||rsdp.length<sizeof(rsdp)||rsdp.length>4096||!rsdp.xsdt)return EINVAL;
	if(acpi_checksum(&rsdp,offsetof(acpi_rsdp,length)))return EINVAL;
	if((error=validate_source(read,context,root,rsdp.length,true)))return error;
	if((error=add_node(graph,root,rsdp.length,ACPI_NODE_RSDP,NULL,&index)))return error;
	if((error=add_table(graph,rsdp.xsdt,"XSDT",read,context,&graph->xsdt)))return error;
	acpi_node*xsdt=graph->nodes+graph->xsdt;
	size_t entries=xsdt->length-sizeof(acpi_header);
	bool performance=false;
	if(entries%sizeof(uint64_t)||!entries)return EINVAL;
	entries/=sizeof(uint64_t);
	if(entries>ACPI_NODE_LIMIT-2)return E2BIG;
	for(size_t i=0;i<entries;i++){
		uint64_t address;
		if((error=read_bytes(read,context,rsdp.xsdt+sizeof(acpi_header)+i*sizeof(address),&address,sizeof(address))))return error;
		if((error=add_table(graph,address,NULL,read,context,&index)))return error;
		const char*signature=graph->nodes[index].signature;
		if(!memcmp(signature,"XSDT",4)||!memcmp(signature,"RSDT",4)||!memcmp(signature,"DSDT",4)||!memcmp(signature,"FACS",4))return EINVAL;
		/* Performance records live outside the table and cannot be relocated;
		 * dropping them must not reject the rest of the firmware source. */
		if(!memcmp(signature,"FPDT",4)){
			log_info("acpi-tables: skipping FPDT: its performance records cannot be relocated");
			graph->sizes[graph->nodes[index].region]=graph->nodes[index].offset;
			graph->count--;
			performance=true;
			continue;
		}
		/* Error and runtime records must be retained with their external data. */
		if(!memcmp(signature,"BERT",4)||!memcmp(signature,"UEFI",4))return ENOTSUP;
		graph->roots[graph->root_count++]=index;
	}
	/* Keep the relocated XSDT from retaining a pointer to the dropped table. */
	if(performance)
		graph->nodes[graph->xsdt].length=sizeof(acpi_header)+graph->root_count*sizeof(uint64_t);
	bool fadt=false;
	unsigned tables=graph->count;
	for(unsigned i=0;i<tables;i++)if(!memcmp(graph->nodes[i].signature,"FACP",4)){
		if(fadt)return EEXIST;
		fadt=true;
		if((error=add_fadt_links(graph,i,read,context)))return error;
	}else if(!memcmp(graph->nodes[i].signature,"BGRT",4)){
		if((error=add_bgrt_image(graph,i,read,context)))return error;
	}
	return fadt?0:EINVAL;
}

int acpi_source_walk(uint64_t root,acpi_source_read read,acpi_source_visit visit,void*context){
	acpi_graph graph;
	int error=acpi_graph_discover(&graph,root,read,context);
	if(error||!visit)return error;
	for(unsigned i=0;i<graph.count;i++){
		const acpi_node*node=graph.nodes+i;
		if((error=visit(context,node->region,node->source,node->length)))return error;
	}
	return 0;
}
