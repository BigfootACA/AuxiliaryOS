/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-private.h"

static uint64_t node_address(const acpi_snapshot*snapshot,uint16_t index,const acpi_region*regions){
	if(index==ACPI_NODE_ABSENT)return 0;
	const acpi_node*node=snapshot->graph.nodes+index;
	return regions[node->region].physical+node->offset;
}

static bool overlap(uint64_t left,size_t left_size,uint64_t right,size_t right_size){
	return left_size&&right_size&&left<right+right_size&&right<left+left_size;
}

static int preflight(const acpi_snapshot*snapshot,const acpi_region*regions){
	if(!snapshot||!regions)return EINVAL;
	size_t bytes=sizeof(*snapshot)+snapshot->graph.sizes[ACPI_REGION_RECLAIM]+snapshot->graph.sizes[ACPI_REGION_NVS];
	uint64_t source=(uintptr_t)snapshot;
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
		size_t size=snapshot->graph.sizes[i];
		if(!size)continue;
		if(!regions[i].data||regions[i].size<size)return ENOSPC;
		uint64_t target=(uintptr_t)regions[i].data;
		if(!regions[i].physical||regions[i].physical>UINT64_MAX-size||target>UINTPTR_MAX-size)return EOVERFLOW;
		if(regions[i].physical%(i==ACPI_REGION_NVS?64:8))return EINVAL;
		if(overlap(target,size,source,bytes))return EINVAL;
		for(unsigned j=0;j<i;j++){
			size_t other=snapshot->graph.sizes[j];
			if(overlap(regions[i].physical,size,regions[j].physical,other))return EINVAL;
			if(overlap(target,size,(uintptr_t)regions[j].data,other))return EINVAL;
		}
	}
	for(unsigned i=0;i<snapshot->graph.count;i++){
		const acpi_node*node=snapshot->graph.nodes+i;
		if(memcmp(node->signature,"FACP",4))continue;
		if(node->length<sizeof(acpi_fadt_links)&&node_address(snapshot,node->dsdt,regions)>UINT32_MAX)return EOVERFLOW;
		if(node->length<offsetof(acpi_fadt_links,x_dsdt)&&node_address(snapshot,node->facs,regions)>UINT32_MAX)return EOVERFLOW;
	}
	return 0;
}

int acpi_snapshot_materialize(const acpi_snapshot*snapshot,const acpi_region regions[ACPI_REGION_COUNT]){
	int error=preflight(snapshot,regions);
	if(error)return error;
	const acpi_graph*graph=&snapshot->graph;
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++)if(graph->sizes[i])memset(regions[i].data,0,graph->sizes[i]);
	for(unsigned i=0;i<graph->count;i++){
		const acpi_node*node=graph->nodes+i;
		void*target=(uint8_t*)regions[node->region].data+node->offset;
		memcpy(target,acpi_node_bytes(snapshot,node),node->length);
		if(!memcmp(node->signature,"FACP",4)){
			acpi_fadt_links*links=target;
			uint64_t dsdt=node_address(snapshot,node->dsdt,regions),facs=node_address(snapshot,node->facs,regions);
			links->dsdt=dsdt<=UINT32_MAX?dsdt:0;
			links->firmware_ctrl=facs<=UINT32_MAX?facs:0;
			if(node->length>=offsetof(acpi_fadt_links,x_dsdt))links->x_firmware_ctrl=facs;
			if(node->length>=sizeof(*links))links->x_dsdt=dsdt;
		}else if(!memcmp(node->signature,"XSDT",4)){
			((acpi_header*)target)->length=sizeof(acpi_header)+graph->root_count*sizeof(uint64_t);
		}else if(!memcmp(node->signature,"BGRT",4)&&node->length>=sizeof(acpi_bgrt)){
			acpi_bgrt*bgrt=target;
			bgrt->image=node_address(snapshot,node->asset,regions);
		}
	}
	const acpi_node*root=graph->nodes;
	acpi_rsdp*rsdp=(void*)((uint8_t*)regions[root->region].data+root->offset);
	const acpi_node*root_node=graph->nodes+graph->root_table;
	uint8_t*root_table=(uint8_t*)regions[root_node->region].data+root_node->offset;
	acpi_header*root_header=(void*)root_table;
	size_t entry_size=graph->root64?sizeof(uint64_t):sizeof(uint32_t);
	uint64_t root_address=node_address(snapshot,graph->root_table,regions);
	size_t root_length=sizeof(*root_header)+graph->root_count*entry_size;
	if(root_length>root_node->length)return EOVERFLOW;
	memset(root_table+root_length,0,root_node->length-root_length);
	root_header->length=root_length;
	rsdp->rsdt=0;
	if(root->length>=sizeof(acpi_rsdp)){
		rsdp->xsdt=0;
		if(graph->root64)rsdp->xsdt=root_address;
	}else if(graph->root64)return EINVAL;
	if(!graph->root64)rsdp->rsdt=root_address;
	for(unsigned i=0;i<graph->root_count;i++){
		uint64_t address=node_address(snapshot,graph->roots[i],regions);
		uint8_t*entry=root_table+sizeof(acpi_header)+i*entry_size;
		if(graph->root64)memcpy(entry,&address,sizeof(uint64_t));
		else{
			if(address>UINT32_MAX)return EOVERFLOW;
			uint32_t address32=(uint32_t)address;
			memcpy(entry,&address32,sizeof(address32));
		}
	}
	for(unsigned i=0;i<graph->count;i++)if(graph->nodes[i].kind==ACPI_NODE_TABLE){
		const acpi_node*node=graph->nodes+i;
		acpi_header*header=(void*)((uint8_t*)regions[node->region].data+node->offset);
		header->checksum=0;
		header->checksum=0-acpi_checksum(header,node->length);
	}
	rsdp->checksum=0;
	rsdp->checksum=0-acpi_checksum(rsdp,offsetof(acpi_rsdp,length));
	if(root->length>=sizeof(acpi_rsdp)){
		rsdp->extended_checksum=0;
		rsdp->extended_checksum=0-acpi_checksum(rsdp,sizeof(acpi_rsdp));
	}
	return 0;
}
