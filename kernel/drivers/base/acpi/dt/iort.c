/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* IORT revision 0: SMMUv2 nodes, named components and root complexes. */

#include"acpi-dt.h"
#include<stdlib.h>

#define IORT_NODE_NAMED_COMPONENT 0x1
#define IORT_NODE_ROOT_COMPLEX 0x2
#define IORT_NODE_SMMU_V1_V2 0x3
#define IORT_ID_SINGLE_MAPPING (1U<<0)
#define IORT_MEMORY_COHERENT 1
#define IORT_MEMORY_FLAG_CCA (1U<<0)
#define IORT_SMMU_FLAG_COHERENT_WALK (1U<<1)
#define IORT_SMMU_INTERRUPT_LEVEL 0
#define IORT_SMMU_INTERRUPT_EDGE 1
#define IORT_MAX_NAMED 64
#define IORT_MAX_MASK_EXPANSION 64
#define IORT_MAX_SOURCES 8
#define IORT_DEFAULT_ADDRESS_BITS 48
#define IORT_IOMMU_MAP_CELLS 4
#define IORT_HEADER 36U

typedef struct __attribute__((packed)) iort_table{
	uint8_t header[IORT_HEADER];
	uint32_t nodes;
	uint32_t node_offset;
	uint32_t reserved;
}iort_table;

typedef struct __attribute__((packed)) iort_mapping{
	uint32_t input;
	uint32_t count;
	uint32_t output;
	uint32_t reference;
	uint32_t flags;
}iort_mapping;

typedef struct __attribute__((packed)) iort_node{
	uint8_t type;
	uint16_t length;
	uint8_t revision;
	uint32_t identifier;
	uint32_t mappings;
	uint32_t mapping_offset;
}iort_node;

typedef struct __attribute__((packed)) iort_memory{
	uint32_t coherent;
	uint8_t hints;
	uint16_t reserved;
	uint8_t flags;
}iort_memory;

typedef struct __attribute__((packed)) iort_named_component{
	iort_node node;
	uint32_t flags;
	iort_memory memory;
	uint8_t address_bits;
}iort_named_component;

typedef struct __attribute__((packed)) iort_root_complex{
	iort_node node;
	iort_memory memory;
	uint32_t ats;
	uint32_t segment;
	uint8_t address_bits;
	uint8_t reserved[3];
}iort_root_complex;

typedef struct __attribute__((packed)) iort_smmu_interrupt{
	uint32_t gsi;
	uint32_t flags;
}iort_smmu_interrupt;

typedef struct __attribute__((packed)) iort_smmu{
	iort_node node;
	uint64_t base;
	uint64_t span;
	uint32_t model;
	uint32_t flags;
	uint32_t global_offset;
	uint32_t contexts;
	uint32_t context_offset;
	uint32_t pmus;
	uint32_t pmu_offset;
	uint32_t global;
	uint32_t global_flags;
	uint32_t global_config;
	uint32_t global_config_flags;
}iort_smmu;

typedef struct iort_named{
	int sources[IORT_MAX_SOURCES];
	size_t source_count;
	const char*path;
	uint32_t mappings;
	uint32_t mapping_offset;
	bool coherent;
	uint32_t offset;
	uint32_t length;
}iort_named;

typedef struct iort_layout{
	const void*fdt;
	const acpi_dt_smmus*smmus;
	uint32_t smmu_offset[ACPI_SMMU_MAX];
	iort_named named[IORT_MAX_NAMED];
	size_t named_count;
	const acpi_dt_pcie*pcie;
	uint32_t pcie_offset[ACPI_PCIE_MAX];
	uint32_t pcie_mappings[ACPI_PCIE_MAX];
	uint32_t pcie_length[ACPI_PCIE_MAX];
}iort_layout;

static int smmu_by_phandle(const iort_layout*layout,uint32_t phandle){
	if(!phandle)return -1;
	for(size_t i=0;i<layout->smmus->count;i++)if(layout->smmus->entries[i].phandle==phandle)return (int)i;
	return -1;
}

/* A contiguous mask is one ranged mapping; a scattered one is expanded. */
static uint32_t mappings_for_mask(uint32_t mask){
	uint32_t count=1;
	if(!(mask&(mask+1)))return 1;
	for(uint32_t bits=mask;bits;bits>>=1)if(bits&1){
		count*=2;
		if(count>IORT_MAX_MASK_EXPANSION)return 1;
	}
	return count;
}

static bool next_iommu(const iort_layout*layout,int node,int*index,int*smmu,uint32_t*stream,uint32_t*mask){
	int length;
	const uint32_t*iommus=fdt_getprop(layout->fdt,node,"iommus",&length);
	if(!iommus)return false;
	length/=(int)sizeof(uint32_t);
	if(*index>=length)return false;
	if((*smmu=smmu_by_phandle(layout,fdt32_to_cpu(iommus[*index])))<0){
		acpi_dt_warn("%s names an IOMMU this table does not describe",fdt_get_name(layout->fdt,node,NULL));
		return false;
	}
	uint64_t cells=layout->smmus->entries[*smmu].iommu_cells;
	if(cells>ACPI_SMMU_CELLS_MAX||*index+1+(int)cells>length)return false;
	*stream=cells>=1?fdt32_to_cpu(iommus[*index+1]):0;
	*mask=cells>=2?fdt32_to_cpu(iommus[*index+2]):0;
	*index+=1+(int)cells;
	return true;
}

static uint32_t align4(uint32_t value){
	return (value+3)&~3U;
}

static void find_named_components(iort_layout*layout,const acpi_namespace*namespace){
	for(size_t i=0;i<namespace->count&&layout->named_count<IORT_MAX_NAMED;i++){
		int node=namespace->entries[i].node,sources[IORT_MAX_SOURCES];
		const char*path=namespace->entries[i].path;
		uint32_t stream,mask,count=0;
		size_t source_count,other;
		iort_named*named=NULL;
		if(acpi_dt_compatible_contains(layout->fdt,node,"gpi-dma"))continue;
		source_count=acpi_dt_iommu_sources(layout->fdt,node,sources,IORT_MAX_SOURCES);
		for(size_t source=0;source<source_count;source++){
			int cursor=0,smmu;
			while(next_iommu(layout,sources[source],&cursor,&smmu,&stream,&mask))count+=mappings_for_mask(mask);
		}
		if(!count)continue;
		/* A second tree node published under the same name joins the first. */
		for(other=0;other<layout->named_count;other++){
			named=layout->named+other;
			if(named->source_count&&!strcmp(named->path,path))break;
		}
		if(other==layout->named_count){
			named=layout->named+layout->named_count++;
			memset(named,0,sizeof(*named));
			named->path=path;
			named->coherent=acpi_dt_is_coherent(layout->fdt,node);
			named->mapping_offset=align4((uint32_t)(sizeof(iort_named_component)+strlen(path)+1));
		}
		for(size_t source=0;source<source_count&&named->source_count<IORT_MAX_SOURCES;source++)
			named->sources[named->source_count++]=sources[source];
		named->mappings+=count;
		named->length=named->mapping_offset+named->mappings*(uint32_t)sizeof(iort_mapping);
	}
	for(size_t i=0;i<layout->smmus->unmapped_count&&i<ACPI_SMMU_UNMAPPED_MAX&&layout->named_count<IORT_MAX_NAMED;i++){
		const char*path=layout->smmus->unmapped[i];
		if(!path)continue;
		iort_named*named=layout->named+layout->named_count++;
		memset(named,0,sizeof(*named));
		named->path=path;
		named->mapping_offset=align4((uint32_t)(sizeof(iort_named_component)+strlen(path)+1));
		named->length=named->mapping_offset;
	}
}

static uint32_t add_stream(iort_mapping*mapping,uint32_t input,uint32_t stream,uint32_t mask,uint32_t smmu,uint32_t flags){
	uint32_t count=mappings_for_mask(mask);
	if(count==1){
		if(mask&(mask+1))acpi_dt_warn("mask 0x%x on stream 0x%x is too scattered; covering the whole range",mask,stream);
		*mapping=(iort_mapping){.input=input,.count=mask,.output=stream,.reference=smmu,.flags=flags};
		return 1;
	}
	for(uint32_t i=0;i<count;i++){
		uint32_t scattered=0,bits=i;
		for(uint32_t bit=1;bit;bit<<=1){
			if(!(mask&bit))continue;
			if(bits&1)scattered|=bit;
			bits>>=1;
		}
		mapping[i]=(iort_mapping){.input=input+i,.count=0,.output=stream|scattered,.reference=smmu,.flags=flags};
	}
	return count;
}

static uint32_t edge_flags(uint32_t flags){
	return flags&(ACPI_DT_IRQ_EDGE_RISING|ACPI_DT_IRQ_EDGE_FALLING)?IORT_SMMU_INTERRUPT_EDGE:IORT_SMMU_INTERRUPT_LEVEL;
}

static void write_smmu(const iort_layout*layout,const acpi_dt_smmu*smmu,uint8_t*node){
	iort_smmu*out=(iort_smmu*)node;
	iort_smmu_interrupt*contexts=(iort_smmu_interrupt*)(out+1);
	uint32_t gsi,flags;
	out->node.type=IORT_NODE_SMMU_V1_V2;
	out->node.length=(uint16_t)(sizeof(*out)+smmu->context_count*sizeof(*contexts));
	out->base=smmu->base;
	out->span=smmu->span;
	out->model=smmu->model;
	out->flags=smmu->coherent_walk?IORT_SMMU_FLAG_COHERENT_WALK:0;
	out->global_offset=offsetof(iort_smmu,global);
	out->contexts=smmu->context_count;
	out->context_offset=(uint32_t)sizeof(*out);
	out->pmu_offset=out->node.length;
	if(!acpi_dt_get_interrupt(layout->fdt,smmu->node,0,&gsi,&flags)){
		out->global=gsi;
		out->global_flags=edge_flags(flags);
	}
	for(uint32_t i=0;i<smmu->context_count;i++){
		if(acpi_dt_get_interrupt(layout->fdt,smmu->node,smmu->global_count+i,&gsi,&flags))break;
		contexts[i].gsi=gsi;
		contexts[i].flags=edge_flags(flags);
	}
}

static void write_named(const iort_layout*layout,const iort_named*named,uint8_t*node){
	iort_named_component*out=(iort_named_component*)node;
	iort_mapping*mapping=(iort_mapping*)(node+named->mapping_offset);
	uint32_t stream,mask,written=0;
	int cursor,smmu;
	out->node.type=IORT_NODE_NAMED_COMPONENT;
	out->node.length=(uint16_t)named->length;
	out->node.mappings=named->mappings;
	out->node.mapping_offset=named->mapping_offset;
	out->memory.coherent=named->coherent?IORT_MEMORY_COHERENT:0;
	out->memory.flags=IORT_MEMORY_FLAG_CCA;
	out->address_bits=IORT_DEFAULT_ADDRESS_BITS;
	memcpy(out+1,named->path,strlen(named->path)+1);
	for(size_t source=0;source<named->source_count;source++)
		for(cursor=0;written<named->mappings&&next_iommu(layout,named->sources[source],&cursor,&smmu,&stream,&mask);)
			/* Without a single mapping the OS finds no parent for the device. */
			written+=add_stream(mapping+written,written,stream,mask,layout->smmu_offset[smmu],IORT_ID_SINGLE_MAPPING);
}

static void write_root_complex(const iort_layout*layout,const acpi_dt_pcie_bridge*bridge,uint32_t length,uint32_t count,uint8_t*node){
	iort_root_complex*out=(iort_root_complex*)node;
	iort_mapping*mapping=(iort_mapping*)(out+1);
	uint32_t written=0;
	int map_length;
	out->node.type=IORT_NODE_ROOT_COMPLEX;
	out->node.length=(uint16_t)length;
	out->node.mapping_offset=(uint32_t)sizeof(*out);
	out->memory.coherent=bridge->coherent?IORT_MEMORY_COHERENT:0;
	out->memory.flags=IORT_MEMORY_FLAG_CCA;
	out->segment=bridge->segment;
	out->address_bits=IORT_DEFAULT_ADDRESS_BITS;
	const uint32_t*map=fdt_getprop(layout->fdt,bridge->node,"iommu-map",&map_length);
	for(uint32_t i=0;map&&i<count;i++){
		const uint32_t*entry=map+i*IORT_IOMMU_MAP_CELLS;
		int smmu=smmu_by_phandle(layout,fdt32_to_cpu(entry[1]));
		if(smmu<0){
			acpi_dt_warn("segment %u maps requester 0x%x to an unknown IOMMU",bridge->segment,fdt32_to_cpu(entry[0]));
			continue;
		}
		mapping[written++]=(iort_mapping){
			.input=fdt32_to_cpu(entry[0]),.count=fdt32_to_cpu(entry[3])-1,.output=fdt32_to_cpu(entry[2]),
			.reference=layout->smmu_offset[smmu],
		};
	}
	out->node.mappings=written;
}

int acpi_dt_build_iort(acpi_dt_context*context,acpi_dt_table*table){
	if(!context->smmus.count)return ENODEV;
	iort_layout*layout=calloc(1,sizeof(*layout));
	if(!layout)return ENOMEM;
	layout->fdt=context->fdt;
	layout->smmus=&context->smmus;
	layout->pcie=&context->pcie;
	find_named_components(layout,&context->namespace);
	uint32_t offset=(uint32_t)sizeof(iort_table);
	for(size_t i=0;i<layout->smmus->count;i++){
		layout->smmu_offset[i]=offset;
		offset+=(uint32_t)sizeof(iort_smmu)+layout->smmus->entries[i].context_count*(uint32_t)sizeof(iort_smmu_interrupt);
	}
	for(size_t i=0;i<layout->named_count;i++){
		layout->named[i].offset=offset;
		offset+=layout->named[i].length;
	}
	for(size_t i=0;i<layout->pcie->count;i++){
		int length;
		if(fdt_getprop(layout->fdt,layout->pcie->entries[i].node,"iommu-map",&length))
			layout->pcie_mappings[i]=(uint32_t)(length/(int)(IORT_IOMMU_MAP_CELLS*sizeof(uint32_t)));
		layout->pcie_length[i]=(uint32_t)sizeof(iort_root_complex)+layout->pcie_mappings[i]*(uint32_t)sizeof(iort_mapping);
		layout->pcie_offset[i]=offset;
		offset+=layout->pcie_length[i];
	}
	uint8_t*bytes=calloc(1,offset);
	if(!bytes){
		free(layout);
		return ENOMEM;
	}
	iort_table*iort=(iort_table*)bytes;
	iort->nodes=(uint32_t)(layout->smmus->count+layout->named_count+layout->pcie->count);
	iort->node_offset=(uint32_t)sizeof(iort_table);
	for(size_t i=0;i<layout->smmus->count;i++)write_smmu(layout,layout->smmus->entries+i,bytes+layout->smmu_offset[i]);
	for(size_t i=0;i<layout->named_count;i++)write_named(layout,layout->named+i,bytes+layout->named[i].offset);
	for(size_t i=0;i<layout->pcie->count;i++)write_root_complex(
		layout,layout->pcie->entries+i,layout->pcie_length[i],layout->pcie_mappings[i],bytes+layout->pcie_offset[i]
	);
	memmove(bytes,bytes+IORT_HEADER,offset-IORT_HEADER);
	memcpy(table->signature,"IORT",4);
	table->revision=0;
	table->data=bytes;
	table->size=offset-IORT_HEADER;
	free(layout);
	return 0;
}
