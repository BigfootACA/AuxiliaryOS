/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-private.h"
#include<kernel/core/log.h>

_Static_assert(sizeof(acpi_header)==36,"ACPI description header");
_Static_assert(sizeof(acpi_rsdp)==36,"ACPI 2.0 RSDP");
_Static_assert(offsetof(acpi_fadt_links,x_firmware_ctrl)==132,"FADT X_FIRMWARE_CTRL");
_Static_assert(offsetof(acpi_fadt_links,x_dsdt)==140,"FADT X_DSDT");
_Static_assert(sizeof(acpi_bgrt)==56,"BGRT image descriptor");

#define ACPI_FADT_V1_SIZE 116U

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
	if(node->length<ACPI_FADT_V1_SIZE)return EINVAL;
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
		log_warn("ACPI BGRT is too short; keeping the table without its image");
		return 0;
	}
	if((error=read_bytes(read,context,node->source,&bgrt,sizeof(bgrt))))return error;
	if(!bgrt.image)return 0;
	if(bgrt.image_type)return 0;
	if((error=read_bytes(read,context,bgrt.image,header,sizeof(header)))){
		log_warn("ACPI BGRT image is unreadable; keeping the table without its image");
		return 0;
	}
	memcpy(&size,header+2,sizeof(size));
	if(memcmp(header,"BM",2)||size<54||size>ACPI_SOURCE_LIMIT){
		log_warn("ACPI BGRT image is not usable; keeping the table without its image");
		return 0;
	}
	if((error=validate_source(read,context,bgrt.image,size,false))){
		log_warn("ACPI BGRT image failed validation; keeping the table without its image");
		return 0;
	}
	if((error=add_node(graph,bgrt.image,size,ACPI_NODE_BUFFER,NULL,&node->asset))){
		log_warn("ACPI BGRT image cannot be retained; keeping the table without its image");
		return 0;
	}
	return 0;
}

static bool required_table(const char*signature){
	return !memcmp(signature,"FACP",4);
}

static void discard_optional_table(acpi_graph*graph,unsigned index,int error){
	const acpi_node*node=graph->nodes+index;
	log_warn("ACPI optional table %c%c%c%c at 0x%"FMT_H64" discarded: %s",
		node->signature[0],node->signature[1],node->signature[2],node->signature[3],
		node->source,strerror(error));
	graph->sizes[node->region]=node->offset;
	if(index+1==graph->count)graph->count=index;
}

static int add_root_table(acpi_graph*graph,uint64_t address,acpi_source_read read,void*context,uint16_t*index){
	acpi_header header;
	int error=read_bytes(read,context,address,&header,sizeof(header));
	if(error){
		log_warn("ACPI root table at 0x%"FMT_H64" is unreadable: %s",address,strerror(error));
		*index=ACPI_NODE_ABSENT;
		return 0;
	}
	error=add_table(graph,address,NULL,read,context,index);
	if(error&&required_table(header.signature))return error;
	if(error){
		log_warn("ACPI optional table %c%c%c%c at 0x%"FMT_H64" discarded: %s",
			header.signature[0],header.signature[1],header.signature[2],header.signature[3],
			address,strerror(error));
		*index=ACPI_NODE_ABSENT;
	}
	return 0;
}

static int discover_roots(acpi_graph*graph,uint64_t address,acpi_source_read read,void*context){
	uint16_t index;
	int error=add_table(graph,address,graph->root64?"XSDT":"RSDT",read,context,&graph->root_table);
	if(error)return error;
	acpi_node*root=graph->nodes+graph->root_table;
	size_t entry_size=graph->root64?sizeof(uint64_t):sizeof(uint32_t);
	size_t entries=root->length-sizeof(acpi_header);
	if(entries%entry_size||!entries)return EINVAL;
	entries/=entry_size;
	if(entries>ACPI_ROOT_LIMIT)return E2BIG;
	for(size_t i=0;i<entries;i++){
		uint64_t pointer=0;
		uint64_t position=address+sizeof(acpi_header)+i*entry_size;
		if(graph->root64){
			if((error=read_bytes(read,context,position,&pointer,sizeof(uint64_t))))return error;
		}else{
			uint32_t pointer32;
			if((error=read_bytes(read,context,position,&pointer32,sizeof(pointer32))))return error;
			pointer=pointer32;
		}
		if(!pointer)continue;
		if(graph->root_count==ACPI_ROOT_LIMIT)return E2BIG;
		error=add_root_table(graph,pointer,read,context,&index);
		if(error)return error;
		if(index==ACPI_NODE_ABSENT)continue;
		const char*signature=graph->nodes[index].signature;
		if(!memcmp(signature,"XSDT",4)||!memcmp(signature,"RSDT",4)||
			!memcmp(signature,"DSDT",4)||!memcmp(signature,"FACS",4)){
			discard_optional_table(graph,index,EINVAL);
			continue;
		}
		if(!memcmp(signature,"FPDT",4)||!memcmp(signature,"UEFI",4)||
			!memcmp(signature,"BERT",4)){
			discard_optional_table(graph,index,ENOTSUP);
			continue;
		}
		graph->roots[graph->root_count++]=index;
	}
	return 0;
}

int acpi_graph_discover(acpi_graph*graph,uint64_t root,acpi_source_read read,void*context){
	acpi_rsdp rsdp;
	uint8_t prefix[20];
	uint16_t index;
	int error;
	if(!graph||!read)return EINVAL;
	memset(graph,0,sizeof(*graph));
	memset(&rsdp,0,sizeof(rsdp));
	if((error=read_bytes(read,context,root,prefix,sizeof(prefix))))return error;
	memcpy(&rsdp,prefix,sizeof(prefix));
	if(memcmp(rsdp.signature,"RSD PTR ",8)||acpi_checksum(prefix,sizeof(prefix)))return EINVAL;
	size_t root_length=sizeof(prefix);
	uint64_t root_address=rsdp.rsdt;
	if(rsdp.revision>=2){
		if((error=read_bytes(read,context,root,&rsdp,sizeof(rsdp))))return error;
		if(rsdp.length<sizeof(rsdp)||rsdp.length>4096)return EINVAL;
		if((error=validate_source(read,context,root,rsdp.length,true)))return error;
		root_length=rsdp.length;
		if(rsdp.xsdt)root_address=rsdp.xsdt,graph->root64=true;
	}
	if(!root_address)return EINVAL;
	if((error=add_node(graph,root,root_length,ACPI_NODE_RSDP,NULL,&index)))return error;
	error=discover_roots(graph,root_address,read,context);
	if(error&&graph->root64&&rsdp.rsdt){
		graph->count=1;
		graph->root_count=0;
		graph->root_table=ACPI_NODE_ABSENT;
		graph->root64=false;
		graph->sizes[ACPI_REGION_RECLAIM]=root_length;
		graph->sizes[ACPI_REGION_NVS]=0;
		log_warn("ACPI XSDT is unusable (%s); falling back to the RSDT",strerror(error));
		error=discover_roots(graph,rsdp.rsdt,read,context);
	}
	if(error)return error;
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
