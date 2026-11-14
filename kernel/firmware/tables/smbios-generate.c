/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifdef SMBIOS_HOST
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#ifndef MIN
#define MIN(a,b) ((a)<(b)?(a):(b))
#endif
#ifndef MAX
#define MAX(a,b) ((a)>(b)?(a):(b))
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a)/sizeof(*(a)))
#endif
#define zalloc(n) calloc(1,n)
#else
#include"table-private.h"
#endif
#include<stdio.h>
#include<ctype.h>
#include<libfdt.h>
#include<kernel/firmware/smbios-dt.h>
#include<kernel/firmware/smbios-platform.h>
#ifndef SMBIOS_HOST
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpufreq.h>
#include<kernel/mm/memory.h>
#if defined(__aarch64__)
#include<cpu-identity.h>
#endif
#endif

#define SMBIOS_STRINGS_MAX 8U
#define SMBIOS_GIB (UINT64_C(1)<<30)

typedef struct smbios_builder{
	uint8_t*data;
	size_t size;
	size_t capacity;
}smbios_builder;

typedef struct smbios_strings{
	const char*text[SMBIOS_STRINGS_MAX];
	size_t count;
}smbios_strings;

typedef struct smbios_machine{
	smbios_platform_info platform;
	char vendor[64];
	char board[64];
	const char*model;
	uint8_t chassis;
	bool pci;
	unsigned cpus;
	unsigned enabled;
	uint64_t midr;
	uint32_t max_mhz;
	uint64_t memory;
}smbios_machine;

static void put16(uint8_t*record,unsigned offset,uint16_t value){
	memcpy(record+offset,&value,sizeof(value));
}

static void put32(uint8_t*record,unsigned offset,uint32_t value){
	memcpy(record+offset,&value,sizeof(value));
}

static void put64(uint8_t*record,unsigned offset,uint64_t value){
	memcpy(record+offset,&value,sizeof(value));
}

static uint8_t string(smbios_strings*strings,const char*text){
	if(!text||!*text||strings->count>=SMBIOS_STRINGS_MAX)return 0;
	strings->text[strings->count++]=text;
	return (uint8_t)strings->count;
}

static int append(smbios_builder*builder,uint8_t*record,uint8_t type,uint8_t length,uint16_t handle,const smbios_strings*strings){
	size_t count=strings?strings->count:0,total=length+1+(count==0);
	for(size_t i=0;i<count;i++)total+=strlen(strings->text[i])+1;
	if(total>builder->capacity-builder->size)return ENOSPC;
	record[0]=type,record[1]=length;
	put16(record,2,handle);
	memcpy(builder->data+builder->size,record,length);
	builder->size+=length;
	for(size_t i=0;i<count;i++){
		size_t size=strlen(strings->text[i])+1;
		memcpy(builder->data+builder->size,strings->text[i],size);
		builder->size+=size;
	}
	builder->data[builder->size++]=0;
	if(!count)builder->data[builder->size++]=0;
	return 0;
}

static const char*root_string(const void*tree,const char*name){
	int length;
	const char*value;
	if(!tree||(value=fdt_getprop(tree,0,name,&length))==NULL)return NULL;
	if(length<=1||length>256||value[length-1])return NULL;
	return value;
}

static void identity(const void*tree,smbios_machine*machine){
	static const struct{
		const char*prefix;
		const char*name;
	}vendors[]={
		{"qcom","Qualcomm"},
		{"arm","Arm"},
		{"linux","Linux"},
	};
	const char*compatible=root_string(tree,"compatible"),*comma;
	machine->model=root_string(tree,"model");
	if(!compatible||!(comma=strchr(compatible,','))||comma==compatible)return;
	size_t length=MIN((size_t)(comma-compatible),sizeof(machine->vendor)-1);
	memcpy(machine->vendor,compatible,length);
	machine->vendor[length]=0;
	snprintf(machine->board,sizeof(machine->board),"%s",comma+1);
	for(size_t i=0;i<ARRAY_SIZE(vendors);i++)if(!strcmp(machine->vendor,vendors[i].prefix)){
		snprintf(machine->vendor,sizeof(machine->vendor),"%s",vendors[i].name);
		return;
	}
	machine->vendor[0]=(char)toupper((unsigned char)machine->vendor[0]);
}

static uint8_t chassis_type(const void*tree){
	static const struct{
		const char*name;
		uint8_t type;
	}types[]={
		{"desktop",0x03},{"laptop",0x09},{"convertible",0x1F},{"server",0x11},
		{"tablet",0x1E},{"handset",0x0B},{"watch",0x0B},{"embedded",0x22},
	};
	const char*name=root_string(tree,"chassis-type");
	for(size_t i=0;name&&i<ARRAY_SIZE(types);i++)if(!strcmp(name,types[i].name))return types[i].type;
	return 0x02;
}

static bool has_pci(const void*tree){
	int node=-1;
	while(tree&&(node=fdt_next_node(tree,node,NULL))>=0){
		int length;
		const char*type=fdt_getprop(tree,node,"device_type",&length);
		if(type&&length==4&&!memcmp(type,"pci",4))return true;
	}
	return false;
}

static void platform(const void*tree,smbios_platform_info*info){
	#ifdef SMBIOS_HOST
	const char*serial=root_string(tree,"serial-number");
	if(serial)snprintf(info->serial,sizeof(info->serial),"%s",serial);
	#else
	(void)tree;
	FOREACH_INITDATA(INITDATA_SMBIOS_SOURCE,item){
		const smbios_platform_source*source=item.data->value;
		if(source&&source->describe)source->describe(info);
	}
	#endif
}

static void processors(const void*tree,smbios_machine*machine){
	#ifdef SMBIOS_HOST
	int parent=tree?of_path_offset(tree,"/cpus"):-1,node;
	if(parent>=0)fdt_for_each_subnode(node,tree,parent){
		int len;
		const char*type=fdt_getprop(tree,node,"device_type",&len);
		if(!type||len!=4||memcmp(type,"cpu",4))continue;
		machine->cpus++,machine->enabled++;
		const fdt32_t*hz=fdt_getprop(tree,node,"clock-frequency",&len);
		if(hz&&len==4)machine->max_mhz=MAX(machine->max_mhz,fdt32_to_cpu(*hz)/1000000U);
	}
	#else
	(void)tree;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		cpufreq_domain*domain;
		if(!c)continue;
		machine->cpus++;
		if(c->status==CPU_RUNNING)machine->enabled++;
		if(!(domain=cpufreq_cpu_get_domain(c)))continue;
		for(size_t o=0;o<cpufreq_domain_opp_count(domain);o++){
			const cpufreq_opp*opp=cpufreq_domain_get_opp(domain,o);
			if(opp&&opp->frequency_hz/1000000U>machine->max_mhz&&opp->frequency_hz/1000000U<=UINT16_MAX)
				machine->max_mhz=(uint32_t)(opp->frequency_hz/1000000U);
		}
	}
	#if defined(__aarch64__)
	arm_cpu_identity cpu_identity;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i]&&arm_cpu_identity_get(cpus_virt_map[i]->index,&cpu_identity)){
		machine->midr=cpu_identity.midr;
		break;
	}
	#endif
	#endif
}

static const char*implementer(uint64_t midr){
	static const struct{
		uint8_t id;
		const char*name;
	}names[]={
		{0x41,"ARM"},{0x42,"Broadcom"},{0x43,"Cavium"},{0x46,"Fujitsu"},{0x48,"HiSilicon"},{0x4E,"NVIDIA"},
		{0x50,"Applied Micro"},{0x51,"Qualcomm"},{0x53,"Samsung"},{0x56,"Marvell"},{0x61,"Apple"},
		{0x69,"Intel"},{0x6D,"Microsoft"},{0xC0,"Ampere"},
	};
	for(size_t i=0;midr&&i<ARRAY_SIZE(names);i++)if(names[i].id==(uint8_t)(midr>>24))return names[i].name;
	return NULL;
}

static int bios(smbios_builder*builder,const smbios_machine*machine){
	uint8_t record[26]={0};
	smbios_strings strings={0};
	record[4]=string(&strings,"AuxiliaryOS");
	record[5]=string(&strings,"EFI execution environment");
	put64(record,10,(1ULL<<16)|(machine->pci?1ULL<<7:0));
	record[18]=1U<<0;
	record[19]=(1U<<2)|(1U<<3);
	record[20]=record[21]=0xFF;
	record[22]=record[23]=0xFF;
	return append(builder,record,0,sizeof(record),0,&strings);
}

static int system_information(smbios_builder*builder,const smbios_machine*machine){
	uint8_t record[27]={0};
	smbios_strings strings={0};
	record[4]=string(&strings,machine->vendor);
	record[5]=string(&strings,machine->model);
	record[6]=string(&strings,machine->board);
	record[7]=string(&strings,machine->platform.serial);
	if(machine->platform.has_uuid)memcpy(record+8,machine->platform.uuid,16);
	else memset(record+8,0xFF,16);
	record[24]=0x06;
	return append(builder,record,1,sizeof(record),1,&strings);
}

static int baseboard(smbios_builder*builder,const smbios_machine*machine){
	uint8_t record[15]={0};
	smbios_strings strings={0};
	record[4]=string(&strings,machine->vendor);
	record[5]=string(&strings,machine->board[0]?machine->board:machine->model);
	record[7]=string(&strings,machine->platform.serial);
	record[9]=1;
	put16(record,11,3);
	record[13]=0x0A;
	return append(builder,record,2,sizeof(record),2,&strings);
}

static int enclosure(smbios_builder*builder,const smbios_machine*machine){
	uint8_t record[22]={0};
	smbios_strings strings={0};
	record[4]=string(&strings,machine->vendor);
	record[5]=machine->chassis;
	record[7]=string(&strings,machine->platform.serial);
	record[9]=record[10]=record[11]=record[12]=0x02;
	return append(builder,record,3,sizeof(record),3,&strings);
}

#if defined(__aarch64__)&&!defined(SMBIOS_HOST)
static uint8_t associativity(uint32_t ways){
	switch(ways){
		case 1:return 0x03;
		case 2:return 0x04;
		case 4:return 0x05;
		case 8:return 0x07;
		case 12:return 0x09;
		case 16:return 0x08;
		case 20:return 0x0E;
		case 24:return 0x0A;
		case 32:return 0x0B;
		case 48:return 0x0C;
		case 64:return 0x0D;
		default:return 0x01;
	}
}

/* A CPU's cluster: its DT next-level-cache, else the MPIDR level above the cores. */
static uint64_t cluster_of(const void*tree,uint64_t mpidr){
	uint64_t affinity=mpidr&UINT64_C(0xFF00FFFFFF);
	int cpus=tree?of_path_offset(tree,"/cpus"):-1,node;
	if(cpus>=0)fdt_for_each_subnode(node,tree,cpus){
		int length;
		const fdt32_t*reg=fdt_getprop(tree,node,"reg",&length),*next=fdt_getprop(tree,node,"next-level-cache",NULL);
		uint64_t value=0;
		if(!reg||!next||length<4||length>8)continue;
		for(int i=0;i<length/4;i++)value=value<<32|fdt32_to_cpu(reg[i]);
		if(value==affinity)return UINT64_C(1)<<40|fdt32_to_cpu(*next);
	}
	return mpidr&(1ULL<<24)?(mpidr>>16)&0xFFU:(mpidr>>8)&0xFFU;
}

typedef struct smbios_cache_total{
	uint8_t level;
	uint8_t kind;
	uint32_t ways;
	uint64_t bytes;
}smbios_cache_total;

/* Totals per cache kind: L1 per core, L2 per cluster, L3 and up once. */
#define SMBIOS_CLUSTERS 16U

static size_t cache_totals(const void*tree,smbios_cache_total*totals,size_t capacity){
	uint64_t clusters[ARM_CPU_IDENTITY_CACHES][SMBIOS_CLUSTERS];
	size_t cluster_counts[ARM_CPU_IDENTITY_CACHES]={0},count=0;
	arm_cpu_identity cpu_identity;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		if(!cpus_virt_map[i]||!arm_cpu_identity_get(cpus_virt_map[i]->index,&cpu_identity))continue;
		for(unsigned c=0;c<cpu_identity.cache_count;c++){
			const arm_cpu_cache*cache=&cpu_identity.caches[c];
			uint64_t bytes=(uint64_t)cache->ways*cache->sets*cache->line,cluster=cluster_of(tree,cpu_identity.mpidr);
			size_t slot=0;
			while(slot<count&&(totals[slot].level!=cache->level||totals[slot].kind!=cache->kind))slot++;
			if(slot==count){
				if(count==capacity)continue;
				totals[count++]=(smbios_cache_total){.level=cache->level,.kind=cache->kind,.ways=cache->ways};
			}
			if(cache->level==2){
				bool seen=false;
				for(size_t k=0;k<cluster_counts[slot];k++)if(clusters[slot][k]==cluster)seen=true;
				if(seen||cluster_counts[slot]>=SMBIOS_CLUSTERS)continue;
				clusters[slot][cluster_counts[slot]++]=cluster;
			}else if(cache->level>2&&totals[slot].bytes)continue;
			totals[slot].bytes+=bytes;
			if(cache->ways!=totals[slot].ways)totals[slot].ways=0;
		}
	}
	return count;
}

static int caches(smbios_builder*builder,const void*tree,const smbios_machine*machine,uint16_t handles[3]){
	smbios_cache_total totals[ARM_CPU_IDENTITY_CACHES+1];
	static const char*const names[][4]={
		{NULL,"L1 Instruction Cache","L1 Data Cache","L1 Cache"},
		{NULL,"L2 Instruction Cache","L2 Data Cache","L2 Cache"},
		{NULL,"L3 Instruction Cache","L3 Data Cache","L3 Cache"},
	};
	size_t count=cache_totals(tree,totals,ARRAY_SIZE(totals)-1);
	bool l3=false;
	for(size_t i=0;i<count;i++)if(totals[i].level>=3)l3=true;
	if(!l3&&machine->platform.system_cache_kb)totals[count++]=(smbios_cache_total){
		.level=3,.kind=ARM_CPU_CACHE_UNIFIED,.ways=machine->platform.system_cache_ways,
		.bytes=(uint64_t)machine->platform.system_cache_kb*1024U,
	};
	for(size_t i=0;i<count;i++){
		uint8_t record[27]={0};
		smbios_strings strings={0};
		uint64_t kib=totals[i].bytes/1024U;
		uint16_t handle=(uint16_t)(0x70U+i);
		if(totals[i].level<=ARRAY_SIZE(names))record[4]=string(&strings,names[totals[i].level-1][totals[i].kind]);
		put16(record,5,(uint16_t)(0x0380U|(totals[i].level-1U)));
		uint32_t size2=kib<0x80000000ULL?(uint32_t)kib:(uint32_t)(0x80000000ULL|MIN(kib/64U,0x7FFFFFFFULL));
		uint16_t size=kib<0x8000U?(uint16_t)kib:(uint16_t)(0x8000U|MIN(kib/64U,0x7FFFU));
		put16(record,7,size),put16(record,9,size);
		put16(record,11,1U<<1),put16(record,13,1U<<1);
		record[16]=0x02;
		record[17]=totals[i].kind==ARM_CPU_CACHE_INSTRUCTION?0x03:totals[i].kind==ARM_CPU_CACHE_DATA?0x04:0x05;
		record[18]=associativity(totals[i].ways);
		put32(record,19,size2),put32(record,23,size2);
		int error=append(builder,record,7,sizeof(record),handle,&strings);
		if(error)return error;
		if(totals[i].level<=3&&totals[i].kind!=ARM_CPU_CACHE_INSTRUCTION)handles[totals[i].level-1]=handle;
	}
	return 0;
}
#endif

static int processor(smbios_builder*builder,const smbios_machine*machine,const uint16_t caches[3]){
	uint8_t record[50]={0};
	smbios_strings strings={0};
	char version[96];
	const char*maker=implementer(machine->midr),*soc=machine->platform.soc;
	size_t at;
	if(*machine->platform.processor)at=snprintf(version,sizeof(version),"%s",machine->platform.processor);
	else at=snprintf(version,sizeof(version),"%s%s%s",maker?maker:"",maker&&*soc?" ":"",*soc?soc:(maker?" processor":"ARM64"));
	if(machine->max_mhz&&at<sizeof(version))
		snprintf(version+at,sizeof(version)-at," @ %u.%02u GHz",machine->max_mhz/1000U,(machine->max_mhz%1000U)/10U);
	record[4]=string(&strings,"SoC");
	record[5]=3;
	record[6]=0xFE;
	record[7]=string(&strings,maker);
	put32(record,8,(uint32_t)machine->midr);
	record[16]=string(&strings,version);
	put16(record,20,(uint16_t)machine->max_mhz),put16(record,22,(uint16_t)machine->max_mhz);
	record[24]=0x41;
	record[25]=0x06;
	put16(record,26,caches[0]),put16(record,28,caches[1]),put16(record,30,caches[2]);
	record[34]=string(&strings,soc);
	record[35]=record[37]=(uint8_t)MIN(machine->cpus,255U);
	record[36]=(uint8_t)MIN(machine->enabled,255U);
	put16(record,38,(uint16_t)((1U<<2)|(1U<<5)|(machine->cpus>1?1U<<3:0)));
	put16(record,40,0x101);
	put16(record,42,(uint16_t)MIN(machine->cpus,UINT16_MAX)),put16(record,44,(uint16_t)MIN(machine->enabled,UINT16_MAX));
	put16(record,46,(uint16_t)MIN(machine->cpus,UINT16_MAX)),put16(record,48,(uint16_t)MIN(machine->enabled,UINT16_MAX));
	return append(builder,record,4,sizeof(record),4,&strings);
}

static int memory_array(smbios_builder*builder,const smbios_machine*machine){
	uint8_t record[23]={0};
	uint64_t installed=(machine->memory+SMBIOS_GIB-1)&~(SMBIOS_GIB-1);
	record[4]=0x03,record[5]=0x03,record[6]=0x02;
	put32(record,7,0x80000000U);
	put16(record,11,0xFFFE),put16(record,13,1);
	put64(record,15,installed);
	return append(builder,record,16,sizeof(record),16,NULL);
}

static int memory_device(smbios_builder*builder,const smbios_machine*machine){
	uint8_t record[84]={0};
	smbios_strings strings={0};
	const smbios_platform_info*info=&machine->platform;
	uint64_t installed=(machine->memory+SMBIOS_GIB-1)&~(SMBIOS_GIB-1),mib=installed>>20;
	put16(record,4,16),put16(record,6,0xFFFE);
	put16(record,8,info->memory_width?info->memory_width:0xFFFF);
	put16(record,10,info->memory_width?info->memory_width:0xFFFF);
	put16(record,12,mib>=0x7FFF?0x7FFF:(uint16_t)mib);
	if(mib>=0x7FFF)put32(record,28,(uint32_t)MIN(mib,0x7FFFFFFFULL));
	record[14]=info->memory_type?0x0B:0x02;
	record[16]=string(&strings,"System memory");
	record[17]=string(&strings,"Bank 0");
	record[18]=info->memory_type?info->memory_type:0x02;
	put16(record,19,info->memory_type?1U<<7:1U<<2);
	put16(record,21,info->memory_speed),put16(record,32,info->memory_speed);
	record[23]=string(&strings,info->memory_vendor);
	record[40]=0x03;
	put16(record,41,1U<<3);
	put64(record,60,installed);
	return append(builder,record,17,sizeof(record),17,&strings);
}

typedef struct smbios_range{
	uint64_t base;
	uint64_t end;
}smbios_range;

#ifdef SMBIOS_HOST
static bool fdt_get_memory(void*tree,int index,uint64_t*base,uint64_t*size){
	int node,ac=fdt_address_cells(tree,0),sc=fdt_size_cells(tree,0);
	if(ac<1||ac>2||sc<1||sc>2)return false;
	fdt_for_each_subnode(node,tree,0){
		int len;
		const char*type=fdt_getprop(tree,node,"device_type",&len);
		if(!type||len!=7||memcmp(type,"memory",7))continue;
		const fdt32_t*reg=fdt_getprop(tree,node,"reg",&len);
		if(!reg||len%(4*(ac+sc)))continue;
		for(int at=0;at<len/4;at+=ac+sc){
			if(index--)continue;
			*base=*size=0;
			for(int i=0;i<ac;i++)*base=(*base<<32)|fdt32_to_cpu(reg[at+i]);
			for(int i=0;i<sc;i++)*size=(*size<<32)|fdt32_to_cpu(reg[at+ac+i]);
			return true;
		}
	}
	return false;
}
#endif

/* Merge ranges[at] with the neighbours it touches; ranges stays sorted. */
static size_t merge_range(smbios_range*ranges,size_t count,size_t at){
	while(at>0&&ranges[at].base<=ranges[at-1].end)at--;
	while(at+1<count&&ranges[at+1].base<=ranges[at].end){
		ranges[at].end=MAX(ranges[at].end,ranges[at+1].end);
		memmove(ranges+at+1,ranges+at+2,(count-at-2)*sizeof(*ranges));
		count--;
	}
	return count;
}

/*
 * The /memory ranges of tree widened to whole GiB, sorted and merged as they
 * are read. The table holds one slot per range, so a kexec's hundreds of
 * 2 MiB-granular ranges all count and no gap is reported as RAM.
 */
static int mapped_ranges(const void*tree,smbios_range**out,size_t*count){
	uint64_t base,size;
	size_t entries=0;
	smbios_range*ranges;
	*out=NULL;
	*count=0;
	while(tree&&fdt_get_memory((void*)tree,(int)entries,&base,&size))entries++;
	if(!entries)return 0;
	ranges=malloc(entries*sizeof(*ranges));
	if(!ranges)return ENOMEM;
	for(size_t i=0;i<entries&&fdt_get_memory((void*)tree,(int)i,&base,&size);i++){
		/* Bootloaders leave empty ranges in /memory; they describe nothing. */
		if(!size||base>UINT64_MAX-size||base+size>UINT64_MAX-SMBIOS_GIB)continue;
		smbios_range range={base&~(SMBIOS_GIB-1),(base+size+SMBIOS_GIB-1)&~(SMBIOS_GIB-1)};
		size_t at=0;
		while(at<*count&&ranges[at].base<range.base)at++;
		memmove(ranges+at+1,ranges+at,(*count-at)*sizeof(*ranges));
		ranges[at]=range;
		*count=merge_range(ranges,*count+1,at);
	}
	*out=ranges;
	return 0;
}

/* The bytes of RAM the /memory ranges of tree cover, in whole GiB. */
static uint64_t mapped_memory(const void*tree,size_t*count){
	smbios_range*ranges;
	uint64_t total=0;
	if(mapped_ranges(tree,&ranges,count))return 0;
	for(size_t i=0;i<*count;i++)total+=ranges[i].end-ranges[i].base;
	free(ranges);
	return total;
}

#ifdef CONFIG_FULL_SELFTEST
/* The bytes of RAM machine->memory reports for tree. */
uint64_t smbios_test_mapped_memory(const void*tree,size_t*count){
	return mapped_memory(tree,count);
}
#endif

static int mapped_addresses(smbios_builder*builder,const void*tree){
	smbios_range*ranges;
	size_t count;
	int error=mapped_ranges(tree,&ranges,&count);
	for(size_t i=0;!error&&i<count;i++){
		uint8_t record[31]={0};
		put32(record,4,UINT32_MAX),put32(record,8,UINT32_MAX),put16(record,12,16);
		record[14]=1;
		put64(record,15,ranges[i].base),put64(record,23,ranges[i].end-1);
		error=append(builder,record,19,sizeof(record),(uint16_t)(0x100U+i),NULL);
	}
	free(ranges);
	return error;
}

int smbios_generate_records(const void*tree,uint8_t**output,size_t*size){
	uint8_t record[16]={0},*data=zalloc(16384);
	uint16_t cache_handles[3]={0xFFFF,0xFFFF,0xFFFF};
	smbios_builder builder={.data=data,.capacity=16384};
	smbios_machine*machine=zalloc(sizeof(*machine));
	size_t ranges_count;
	int error=ENOMEM;
	if(!data||!machine)goto done;
	identity(tree,machine);
	machine->chassis=chassis_type(tree);
	machine->pci=has_pci(tree);
	platform(tree,&machine->platform);
	processors(tree,machine);
	machine->memory=mapped_memory(tree,&ranges_count);
	#ifndef SMBIOS_HOST
	if(!machine->memory)
		machine->memory=mm_get_phy_type_size(MEM_AVAILABLE)+mm_get_phy_type_size(MEM_HEAP)+mm_get_phy_type_size(MEM_KERNEL);
	#endif
	error=ENOSPC;
	if(bios(&builder,machine))goto done;
	if(system_information(&builder,machine)||baseboard(&builder,machine)||enclosure(&builder,machine))goto done;
	#if defined(__aarch64__)&&!defined(SMBIOS_HOST)
	if(caches(&builder,tree,machine,cache_handles))goto done;
	#endif
	if(processor(&builder,machine,cache_handles))goto done;
	if(memory_array(&builder,machine)||memory_device(&builder,machine)||mapped_addresses(&builder,tree))goto done;
	if(append(&builder,record,32,11,32,NULL))goto done;
	if(append(&builder,record,127,4,127,NULL))goto done;
	*output=data,*size=builder.size,data=NULL,error=0;
done:
	free(machine);
	free(data);
	return error;
}

#ifndef SMBIOS_HOST
firmware_table*firmware_table_generate_smbios(void){
	return firmware_table_generate_smbios_fdt(fdt_address);
}

firmware_table*firmware_table_generate_smbios_fdt(const void*tree){
	uint8_t*data=NULL;
	size_t size,used,count;
	firmware_table*table=NULL;
	smbios3_entry entry={0};
	if(smbios_generate_records(tree,&data,&size))goto done;
	if(smbios_validate_records(data,size,&used,&count))goto done;
	memcpy(entry.anchor,"_SM3_",5);
	entry.length=sizeof(entry);
	entry.major=3,entry.minor=6,entry.revision=1;
	entry.maximum_size=used;
	entry.checksum=0-firmware_checksum(&entry,sizeof(entry));
	table=firmware_table_capture_smbios(&entry,sizeof(entry),data,used);
done:
	free(data);
	if(!table)errno=EINVAL;
	return table;
}
#endif
