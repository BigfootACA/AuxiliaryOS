/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<qemu-plugin.h>
#include<stdatomic.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<limits.h>

/* API3 supplies instruction bytes as well as per-vCPU inline counters. */
enum profile_api{
	PROFILE_API_MINIMUM=3,
};

enum profile_bucket{
	PROFILE_KERNEL_OTHER,
	PROFILE_NON_KERNEL,
	PROFILE_FUNCTION_BASE,
};

enum profile_limits{
	PROFILE_MAX_FUNCTIONS=65536,
};

QEMU_PLUGIN_EXPORT int qemu_plugin_version=PROFILE_API_MINIMUM;

typedef struct function_range{
	uint64_t start,end;
	char name[256];
}function_range;

typedef struct profile_count{
	uint64_t blocks;
	uint64_t instructions;
}profile_count;

static function_range*functions;
static size_t count,capacity;
static uint64_t kernel_start,kernel_end,physical_start,marker;
static uint64_t hyp_start,hyp_end;
static char elf_hash[65];
static const char*output;
static unsigned cpus;
static struct qemu_plugin_scoreboard*score;
static profile_count*initial;
static uint8_t*kernel_bytes;
static atomic_bool marking,started;

static qemu_plugin_u64 field(size_t index,size_t offset){
	return (qemu_plugin_u64){.score=score,.offset=index*sizeof(profile_count)+offset};
}

static bool append(const function_range*range){
	if(count==PROFILE_MAX_FUNCTIONS)return false;
	if(count==capacity){
		size_t next=capacity?capacity*2:256;
		function_range*data=realloc(functions,next*sizeof(*data));
		if(!data)return false;
		functions=data;
		capacity=next;
	}
	functions[count++]=*range;
	return true;
}

static bool read_map(const char*path){
	FILE*file=fopen(path,"r");
	if(!file)return false;
	bool valid=fscanf(
		file,"elf %64s\nkernel %"SCNx64" %"SCNx64" %"SCNx64"\nmarker %"SCNx64"\nhyp %"SCNx64" %"SCNx64"\n",
		elf_hash,&kernel_start,&kernel_end,&physical_start,&marker,&hyp_start,&hyp_end
	)==7;
	valid=valid&&strlen(elf_hash)==64&&kernel_start<kernel_end&&marker>=kernel_start&&marker<kernel_end;
	valid=valid&&hyp_start>=kernel_start&&hyp_start<hyp_end&&hyp_end<=kernel_end;
	if(kernel_end-kernel_start>UINT64_MAX-physical_start)valid=false;
	function_range special={.name="kernel-unattributed"};
	if(valid)valid=append(&special);
	strcpy(special.name,"non-kernel");
	if(valid)valid=append(&special);
	function_range range;
	int result;
	while(valid&&(result=fscanf(file,"%"SCNx64" %"SCNx64" %255s",&range.start,&range.end,range.name))!=EOF){
		valid=result==3&&range.start>=kernel_start&&range.start<range.end&&range.end<=kernel_end;
		if(count>PROFILE_FUNCTION_BASE&&range.start<=functions[count-1].start)valid=false;
		if(valid)valid=append(&range);
	}
	fclose(file);
	return valid&&count>PROFILE_FUNCTION_BASE;
}

static bool read_image(const char*map){
	char path[PATH_MAX];
	int length=snprintf(path,sizeof(path),"%s.image",map);
	if(length<0||(size_t)length>=sizeof(path))return false;
	FILE*file=fopen(path,"rb");
	if(!file)return false;
	size_t size=kernel_end-kernel_start;
	kernel_bytes=malloc(size);
	bool valid=kernel_bytes&&fread(kernel_bytes,1,size,file)==size&&fgetc(file)==EOF;
	fclose(file);
	return valid;
}

static uint64_t normalize(uint64_t address){
	if(address>=physical_start&&address-physical_start<kernel_end-kernel_start){
		uint64_t virtual=kernel_start+address-physical_start;
		/* Only the monitor runs at this physical alias after the marker.
		 * An EFI application's own low VA may overlap the kernel's PA. */
		if(virtual>=hyp_start&&virtual<hyp_end)return virtual;
	}
	return address;
}

static size_t find_function(uint64_t address){
	if(address<kernel_start||address>=kernel_end)return PROFILE_NON_KERNEL;
	size_t low=PROFILE_FUNCTION_BASE,high=count;
	while(low<high){
		size_t middle=low+(high-low)/2;
		if(functions[middle].start<=address)low=middle+1;
		else high=middle;
	}
	if(low>PROFILE_FUNCTION_BASE&&address<functions[low-1].end)return low-1;
	return PROFILE_KERNEL_OTHER;
}

static bool kernel_code(struct qemu_plugin_tb*tb,uint64_t address){
	if(address<kernel_start||address>=kernel_end)return false;
	size_t instructions=qemu_plugin_tb_n_insns(tb);
	if(instructions>(kernel_end-address)/sizeof(uint32_t))return false;
	for(size_t index=0;index<instructions;index++){
		uint32_t value;
		struct qemu_plugin_insn*insn=qemu_plugin_tb_get_insn(tb,index);
		if(qemu_plugin_insn_data(insn,&value,sizeof(value))!=sizeof(value))return false;
		if(memcmp(kernel_bytes+address-kernel_start+index*sizeof(value),&value,sizeof(value)))return false;
	}
	return true;
}

static void begin(unsigned cpu,void*data){
	(void)cpu;
	(void)data;
	bool expected=false;
	if(!atomic_compare_exchange_strong(&marking,&expected,true))return;
	for(unsigned id=0;id<cpus;id++)for(size_t index=0;index<count;index++){
		profile_count*entry=&initial[(size_t)id*count+index];
		entry->blocks=qemu_plugin_u64_get(field(index,offsetof(profile_count,blocks)),id);
		entry->instructions=qemu_plugin_u64_get(field(index,offsetof(profile_count,instructions)),id);
	}
	atomic_store_explicit(&started,true,memory_order_release);
}

static void translate(qemu_plugin_id_t id,struct qemu_plugin_tb*tb){
	(void)id;
	uint64_t address=normalize(qemu_plugin_tb_vaddr(tb));
	size_t index=find_function(address);
	if(index!=PROFILE_NON_KERNEL&&!kernel_code(tb,address))index=PROFILE_NON_KERNEL;
	if(index!=PROFILE_NON_KERNEL&&address==marker)qemu_plugin_register_vcpu_tb_exec_cb(tb,begin,QEMU_PLUGIN_CB_NO_REGS,NULL);
	qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb,QEMU_PLUGIN_INLINE_ADD_U64,field(index,offsetof(profile_count,blocks)),1);
	qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(
		tb,QEMU_PLUGIN_INLINE_ADD_U64,field(index,offsetof(profile_count,instructions)),qemu_plugin_tb_n_insns(tb)
	);
}

static void finish(qemu_plugin_id_t id,void*data){
	(void)id;
	(void)data;
	char path[PATH_MAX];
	int size=snprintf(path,sizeof(path),"%s.%ld.tsv",output,(long)getpid());
	FILE*file=NULL;
	if(size>0&&(size_t)size<sizeof(path))file=fopen(path,"wx");
	if(!file){
		qemu_plugin_outs("EFI profile: could not create the owned output file\n");
		return;
	}
	bool measured=atomic_load_explicit(&started,memory_order_acquire);
	fprintf(file,"# elf_sha256\t%s\n# measured\t%u\n# unit\tTB-entry instruction estimate\n",elf_hash,(unsigned)measured);
	fprintf(file,"cpu\tfunction\tblocks\tinstruction_estimate\n");
	if(measured)for(unsigned cpu=0;cpu<cpus;cpu++)for(size_t index=0;index<count;index++){
		profile_count*start=&initial[(size_t)cpu*count+index];
		uint64_t blocks=qemu_plugin_u64_get(field(index,offsetof(profile_count,blocks)),cpu)-start->blocks;
		uint64_t instructions=qemu_plugin_u64_get(field(index,offsetof(profile_count,instructions)),cpu)-start->instructions;
		if(blocks)fprintf(file,"%u\t%s\t%"PRIu64"\t%"PRIu64"\n",cpu,functions[index].name,blocks,instructions);
	}
	fclose(file);
	qemu_plugin_scoreboard_free(score);
	free(initial);
	free(functions);
	free(kernel_bytes);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,const qemu_info_t*info,int argc,char**argv){
	if(!info->system_emulation||strcmp(info->target_name,"aarch64")||info->system.smp_vcpus<=0)return -1;
	const char*map=NULL;
	for(int index=0;index<argc;index++){
		if(!strncmp(argv[index],"map=",4))map=argv[index]+4;
		else if(!strncmp(argv[index],"out=",4))output=argv[index]+4;
		else return -1;
	}
	if(!map||!output||strlen(output)>PATH_MAX-32||!read_map(map)||!read_image(map))return -1;
	cpus=info->system.smp_vcpus;
	if(cpus>SIZE_MAX/count/sizeof(profile_count))return -1;
	initial=calloc((size_t)cpus*count,sizeof(*initial));
	score=qemu_plugin_scoreboard_new(count*sizeof(profile_count));
	if(!initial||!score)return -1;
	qemu_plugin_register_vcpu_tb_trans_cb(id,translate);
	qemu_plugin_register_atexit_cb(id,finish,NULL);
	return 0;
}
