/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<qemu-plugin.h>
#include<stdatomic.h>
#include<stdbool.h>
#include<stdint.h>
#include<inttypes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<unistd.h>

enum observer_limits{
	OBSERVER_API=3,
	OBSERVER_GP_REGISTERS=31,
	OBSERVER_VALUES=32,
	OBSERVER_MAX_CPUS=256,
	OBSERVER_MAX_IMAGE=512U*1024U*1024U,
};

enum observed_mode{
	OBSERVED_EL1T=4,
	OBSERVED_EL1H=5,
	OBSERVED_MODE_MASK=31,
};

typedef enum observed_operation{
	REGISTER_SCTLR,
	REGISTER_TCR,
	REGISTER_TTBR0,
	REGISTER_TTBR1,
	REGISTER_MAIR,
	CACHE_DC_IVAC,
	CACHE_DC_CVAC,
	CACHE_DC_CVAU,
	CACHE_DC_CIVAC,
	CACHE_DC_ISW,
	CACHE_DC_CSW,
	CACHE_DC_CISW,
	CACHE_DC_ZVA,
	CACHE_DC_CVAP,
	CACHE_DC_CVADP,
	CACHE_IC_IVAU,
	CACHE_IC_IALLU,
	CACHE_IC_IALLUIS,
	TLBI_VMALLE1IS,
	TLBI_VMALLE1,
	TLBI_VAE1IS,
	TLBI_VAE1,
	TLBI_ASIDE1IS,
	TLBI_ASIDE1,
	TLBI_VAAE1IS,
	TLBI_VAAE1,
	TLBI_VALE1IS,
	TLBI_VALE1,
	TLBI_VAALE1IS,
	TLBI_VAALE1,
	OPERATION_COUNT,
}observed_operation;

typedef struct operation_description{
	const char*name;
	uint32_t instruction;
	bool architectural,zero_only;
}operation_description;

static const operation_description descriptions[OPERATION_COUNT]={
	[REGISTER_SCTLR]={"SCTLR_EL1",UINT32_C(0xd5181000),true,false},
	[REGISTER_TCR]={"TCR_EL1",UINT32_C(0xd5182040),true,false},
	[REGISTER_TTBR0]={"TTBR0_EL1",UINT32_C(0xd5182000),true,false},
	[REGISTER_TTBR1]={"TTBR1_EL1",UINT32_C(0xd5182020),true,false},
	[REGISTER_MAIR]={"MAIR_EL1",UINT32_C(0xd518a200),true,false},
	[CACHE_DC_IVAC]={"DC_IVAC",UINT32_C(0xd5087620),false,false},
	[CACHE_DC_CVAC]={"DC_CVAC",UINT32_C(0xd50b7a20),false,false},
	[CACHE_DC_CVAU]={"DC_CVAU",UINT32_C(0xd50b7b20),false,false},
	[CACHE_DC_CIVAC]={"DC_CIVAC",UINT32_C(0xd50b7e20),false,false},
	[CACHE_DC_ISW]={"DC_ISW",UINT32_C(0xd5087640),false,false},
	[CACHE_DC_CSW]={"DC_CSW",UINT32_C(0xd5087a40),false,false},
	[CACHE_DC_CISW]={"DC_CISW",UINT32_C(0xd5087e40),false,false},
	[CACHE_DC_ZVA]={"DC_ZVA",UINT32_C(0xd50b7420),false,false},
	[CACHE_DC_CVAP]={"DC_CVAP",UINT32_C(0xd50b7c20),false,false},
	[CACHE_DC_CVADP]={"DC_CVADP",UINT32_C(0xd50b7d20),false,false},
	[CACHE_IC_IVAU]={"IC_IVAU",UINT32_C(0xd50b7520),false,false},
	[CACHE_IC_IALLU]={"IC_IALLU",UINT32_C(0xd5087500),false,true},
	[CACHE_IC_IALLUIS]={"IC_IALLUIS",UINT32_C(0xd5087100),false,true},
	[TLBI_VMALLE1IS]={"TLBI_VMALLE1IS",UINT32_C(0xd5088300),false,true},
	[TLBI_VMALLE1]={"TLBI_VMALLE1",UINT32_C(0xd5088700),false,true},
	[TLBI_VAE1IS]={"TLBI_VAE1IS",UINT32_C(0xd5088320),false,false},
	[TLBI_VAE1]={"TLBI_VAE1",UINT32_C(0xd5088720),false,false},
	[TLBI_ASIDE1IS]={"TLBI_ASIDE1IS",UINT32_C(0xd5088340),false,false},
	[TLBI_ASIDE1]={"TLBI_ASIDE1",UINT32_C(0xd5088740),false,false},
	[TLBI_VAAE1IS]={"TLBI_VAAE1IS",UINT32_C(0xd5088360),false,false},
	[TLBI_VAAE1]={"TLBI_VAAE1",UINT32_C(0xd5088760),false,false},
	[TLBI_VALE1IS]={"TLBI_VALE1IS",UINT32_C(0xd50883a0),false,false},
	[TLBI_VALE1]={"TLBI_VALE1",UINT32_C(0xd50887a0),false,false},
	[TLBI_VAALE1IS]={"TLBI_VAALE1IS",UINT32_C(0xd50883e0),false,false},
	[TLBI_VAALE1]={"TLBI_VAALE1",UINT32_C(0xd50887e0),false,false},
};

typedef struct value_count{
	uint64_t value,count;
}value_count;

typedef struct operation_count{
	uint64_t attempts,same_previous,read_errors,overflow,last;
	uint64_t architectural_reads,operand_equals_register,architectural_errors;
	unsigned used;
	bool previous;
	value_count values[OBSERVER_VALUES];
}operation_count;

typedef struct cpu_registers{
	struct qemu_plugin_register*registers[OBSERVER_GP_REGISTERS];
	struct qemu_plugin_register*system[OPERATION_COUNT];
	struct qemu_plugin_register*pstate;
	GByteArray*bytes;
	operation_count counts[OPERATION_COUNT];
}cpu_registers;

typedef struct instruction_site{
	uint64_t address;
	uint32_t instruction;
	observed_operation kind;
	unsigned source;
	atomic_uint_fast64_t attempts;
}instruction_site;

QEMU_PLUGIN_EXPORT int qemu_plugin_version=OBSERVER_API;

static uint64_t kernel_start,kernel_end,physical_start,hyp_start,hyp_end,marker,stop;
static uint8_t*kernel_bytes;
static char elf_hash[65];
static const char*output;
static unsigned cpus;
static cpu_registers*states;
static GPtrArray*sites;
static GMutex sites_lock;
static atomic_bool started,stopped,invalid;

static bool read_map(const char*path){
	FILE*file=fopen(path,"r");
	if(!file)return false;
	bool valid=fscanf(
		file,"elf %64s\nkernel %"SCNx64" %"SCNx64" %"SCNx64"\nmarker %"SCNx64"\nhyp %"SCNx64" %"SCNx64"\n",
		elf_hash,&kernel_start,&kernel_end,&physical_start,&marker,&hyp_start,&hyp_end
	)==7;
	valid=valid&&strlen(elf_hash)==64&&strspn(elf_hash,"0123456789abcdef")==64;
	valid=valid&&kernel_start<kernel_end&&kernel_end-kernel_start<=OBSERVER_MAX_IMAGE;
	valid=valid&&marker>=kernel_start&&marker<kernel_end&&hyp_start>=kernel_start&&hyp_start<hyp_end&&hyp_end<=kernel_end;
	valid=valid&&kernel_end-kernel_start<=UINT64_MAX-physical_start;
	uint64_t first,last;
	char name[256];
	int result;
	while(valid&&(result=fscanf(file,"%"SCNx64" %"SCNx64" %255s",&first,&last,name))!=EOF){
		valid=result==3&&first>=kernel_start&&first<last&&last<=kernel_end;
		if(valid&&!strcmp(name,"kexec_arm64_enter")){
			if(stop&&stop!=first)valid=false;
			stop=first;
		}
	}
	fclose(file);
	if(!valid||!stop||stop==marker)return false;
	char image[PATH_MAX];
	int length=snprintf(image,sizeof(image),"%s.image",path);
	if(length<0||(size_t)length>=sizeof(image))return false;
	file=fopen(image,"rb");
	if(!file)return false;
	size_t size=kernel_end-kernel_start;
	kernel_bytes=malloc(size);
	valid=kernel_bytes&&fread(kernel_bytes,1,size,file)==size&&fgetc(file)==EOF;
	fclose(file);
	return valid;
}

static uint64_t normalize(uint64_t address){
	if(address>=physical_start&&address-physical_start<kernel_end-kernel_start){
		uint64_t translated=kernel_start+address-physical_start;
		if(translated>=hyp_start&&translated<hyp_end)return translated;
	}
	return address;
}

static bool kernel_code(struct qemu_plugin_tb*tb){
	uint64_t address=normalize(qemu_plugin_tb_vaddr(tb));
	size_t count=qemu_plugin_tb_n_insns(tb);
	if(address<kernel_start||address>=kernel_end||count>(kernel_end-address)/sizeof(uint32_t))return false;
	for(size_t index=0;index<count;index++){
		uint8_t bytes[sizeof(uint32_t)];
		struct qemu_plugin_insn*insn=qemu_plugin_tb_get_insn(tb,index);
		if(normalize(qemu_plugin_insn_vaddr(insn))!=address+index*sizeof(bytes))return false;
		if(qemu_plugin_insn_data(insn,bytes,sizeof(bytes))!=sizeof(bytes))return false;
		if(memcmp(bytes,kernel_bytes+address-kernel_start+index*sizeof(bytes),sizeof(bytes)))return false;
	}
	return true;
}

static void begin(unsigned cpu,void*data){
	(void)cpu;
	(void)data;
	atomic_store_explicit(&started,true,memory_order_release);
}

static void end(unsigned cpu,void*data){
	(void)cpu;
	(void)data;
	atomic_store_explicit(&stopped,true,memory_order_release);
}

static void initialize(qemu_plugin_id_t id,unsigned cpu){
	(void)id;
	if(cpu>=cpus||states[cpu].bytes){
		atomic_store(&invalid,true);
		return;
	}
	cpu_registers*state=&states[cpu];
	state->bytes=g_byte_array_sized_new(sizeof(uint64_t));
	GArray*registers=qemu_plugin_get_registers();
	for(guint index=0;index<registers->len;index++){
		qemu_plugin_reg_descriptor*entry=&g_array_index(registers,qemu_plugin_reg_descriptor,index);
		if(!entry->name)continue;
		if(!g_ascii_strcasecmp(entry->name,"cpsr"))state->pstate=entry->handle;
		for(observed_operation kind=0;kind<OPERATION_COUNT;kind++)if(descriptions[kind].architectural)
			if(!g_ascii_strcasecmp(entry->name,descriptions[kind].name))state->system[kind]=entry->handle;
		if(entry->name[0]!='x')continue;
		char*end;
		unsigned long number=strtoul(entry->name+1,&end,10);
		if(end!=entry->name+1&&!*end&&number<OBSERVER_GP_REGISTERS)state->registers[number]=entry->handle;
	}
	g_array_free(registers,true);
	if(!state->pstate)atomic_store(&invalid,true);
	for(unsigned index=0;index<OBSERVER_GP_REGISTERS;index++)if(!state->registers[index])atomic_store(&invalid,true);
}

static bool read_register(cpu_registers*state,struct qemu_plugin_register*handle,uint64_t*value){
	if(!handle||!state->bytes)return false;
	g_byte_array_set_size(state->bytes,0);
	if(qemu_plugin_read_register(handle,state->bytes)!=(int)sizeof(*value)||state->bytes->len!=sizeof(*value))return false;
	*value=0;
	for(unsigned byte=0;byte<sizeof(*value);byte++)*value|=(uint64_t)state->bytes->data[byte]<<(8*byte);
	return true;
}

static void observe(unsigned cpu,void*data){
	if(!atomic_load_explicit(&started,memory_order_acquire)||atomic_load_explicit(&stopped,memory_order_acquire))return;
	if(cpu>=cpus){
		atomic_store(&invalid,true);
		return;
	}
	instruction_site*site=data;
	cpu_registers*state=&states[cpu];
	if(!state->bytes||!state->pstate){
		atomic_store(&invalid,true);
		return;
	}
	g_byte_array_set_size(state->bytes,0);
	if(qemu_plugin_read_register(state->pstate,state->bytes)!=(int)sizeof(uint32_t)||state->bytes->len!=sizeof(uint32_t)){
		atomic_store(&invalid,true);
		return;
	}
	unsigned mode=state->bytes->data[0]&OBSERVED_MODE_MASK;
	if(mode!=OBSERVED_EL1T&&mode!=OBSERVED_EL1H)return;
	operation_count*count=&state->counts[site->kind];
	count->attempts++;
	atomic_fetch_add_explicit(&site->attempts,1,memory_order_relaxed);
	uint64_t value=0;
	if(site->source<OBSERVER_GP_REGISTERS){
		struct qemu_plugin_register*handle=state->registers[site->source];
		if(!read_register(state,handle,&value)){
			count->read_errors++;
			count->previous=false;
			atomic_store(&invalid,true);
			return;
		}
	}
	if(state->system[site->kind]){
		uint64_t architectural;
		if(read_register(state,state->system[site->kind],&architectural)){
			count->architectural_reads++;
			if(architectural==value)count->operand_equals_register++;
		}else count->architectural_errors++;
	}
	if(count->previous&&count->last==value)count->same_previous++;
	count->last=value;
	count->previous=true;
	for(unsigned index=0;index<count->used;index++)if(count->values[index].value==value){
		count->values[index].count++;
		return;
	}
	if(count->used==OBSERVER_VALUES)count->overflow++;
	else count->values[count->used++]=(value_count){.value=value,.count=1};
}

static void translate(qemu_plugin_id_t id,struct qemu_plugin_tb*tb){
	(void)id;
	for(size_t index=0;index<qemu_plugin_tb_n_insns(tb);index++){
		struct qemu_plugin_insn*insn=qemu_plugin_tb_get_insn(tb,index);
		uint64_t address=normalize(qemu_plugin_insn_vaddr(insn));
		if(address==marker&&kernel_code(tb))qemu_plugin_register_vcpu_insn_exec_cb(insn,begin,QEMU_PLUGIN_CB_NO_REGS,NULL);
		if(address==stop&&kernel_code(tb))qemu_plugin_register_vcpu_insn_exec_cb(insn,end,QEMU_PLUGIN_CB_NO_REGS,NULL);
		if(address>=kernel_start&&address<kernel_end)continue;
		uint8_t bytes[sizeof(uint32_t)];
		if(qemu_plugin_insn_data(insn,bytes,sizeof(bytes))!=sizeof(bytes))continue;
		uint32_t opcode=(uint32_t)bytes[0]|(uint32_t)bytes[1]<<8|(uint32_t)bytes[2]<<16|(uint32_t)bytes[3]<<24;
		for(observed_operation kind=0;kind<OPERATION_COUNT;kind++){
			if((opcode&~UINT32_C(31))!=descriptions[kind].instruction)continue;
			if(descriptions[kind].zero_only&&(opcode&31)!=31)continue;
			instruction_site*site=g_new0(instruction_site,1);
			site->address=address;
			site->instruction=opcode;
			site->kind=kind;
			site->source=opcode&31;
			atomic_init(&site->attempts,0);
			g_mutex_lock(&sites_lock);
			g_ptr_array_add(sites,site);
			g_mutex_unlock(&sites_lock);
			qemu_plugin_register_vcpu_insn_exec_cb(insn,observe,QEMU_PLUGIN_CB_R_REGS,site);
			break;
		}
	}
}

static void finish(qemu_plugin_id_t id,void*data){
	(void)id;
	(void)data;
	char path[PATH_MAX];
	int length=snprintf(path,sizeof(path),"%s.%ld.tsv",output,(long)getpid());
	FILE*file=NULL;
	if(length>0&&(size_t)length<sizeof(path))file=fopen(path,"wx");
	if(file){
		fprintf(file,"# format\tarm64-mmu-v1\n# elf_sha256\t%s\n",elf_hash);
		fprintf(file,"# scope\tnon-kernel EL1\n");
		fprintf(
			file,"# measured\t%u\n# stopped\t%u\n# invalid\t%u\n",(unsigned)atomic_load(&started),
			(unsigned)atomic_load(&stopped),(unsigned)atomic_load(&invalid)
		);
		fprintf(file,"# S: cpu operation attempts same_previous_attempt read_errors untracked_value_attempts arch_reads operand_equals_register arch_errors\n");
		fprintf(file,"# A: cpu operation exposed_handle\n");
		fprintf(file,"# V: cpu operation operand attempts\n# I: pc operation source instruction attempts\n");
		for(unsigned cpu=0;cpu<cpus;cpu++)for(observed_operation kind=0;kind<OPERATION_COUNT;kind++){
			operation_count*count=&states[cpu].counts[kind];
			fprintf(file,"A\t%u\t%s\t%u\n",cpu,descriptions[kind].name,(unsigned)(states[cpu].system[kind]!=NULL));
			fprintf(
				file,"S\t%u\t%s\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\n",
				cpu,descriptions[kind].name,count->attempts,count->same_previous,count->read_errors,count->overflow,
				count->architectural_reads,count->operand_equals_register,count->architectural_errors
			);
			for(unsigned index=0;index<count->used;index++)fprintf(
				file,"V\t%u\t%s\t0x%"PRIx64"\t%"PRIu64"\n",
				cpu,descriptions[kind].name,count->values[index].value,count->values[index].count
			);
		}
		for(guint index=0;index<sites->len;index++){
			instruction_site*site=g_ptr_array_index(sites,index);
			uint64_t attempts=atomic_load(&site->attempts);
			if(attempts)fprintf(
				file,"I\t0x%"PRIx64"\t%s\t%u\t0x%"PRIx32"\t%"PRIu64"\n",
				site->address,descriptions[site->kind].name,site->source,site->instruction,attempts
			);
		}
		fclose(file);
	}else qemu_plugin_outs("EFI register observer: could not create the owned output file\n");
	for(unsigned cpu=0;cpu<cpus;cpu++)if(states[cpu].bytes)g_byte_array_unref(states[cpu].bytes);
	g_ptr_array_free(sites,true);
	g_mutex_clear(&sites_lock);
	free(states);
	free(kernel_bytes);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,const qemu_info_t*info,int argc,char**argv){
	if(!info->system_emulation||strcmp(info->target_name,"aarch64"))return -1;
	if(info->system.smp_vcpus<=0||info->system.smp_vcpus>OBSERVER_MAX_CPUS)return -1;
	const char*map=NULL;
	for(int index=0;index<argc;index++){
		if(!strncmp(argv[index],"map=",4))map=argv[index]+4;
		else if(!strncmp(argv[index],"out=",4))output=argv[index]+4;
		else return -1;
	}
	if(!map||!output||strlen(output)>PATH_MAX-32||!read_map(map))return -1;
	cpus=info->system.smp_vcpus;
	states=calloc(cpus,sizeof(*states));
	sites=g_ptr_array_new_with_free_func(g_free);
	if(!states||!sites)return -1;
	qemu_plugin_register_vcpu_init_cb(id,initialize);
	qemu_plugin_register_vcpu_tb_trans_cb(id,translate);
	qemu_plugin_register_atexit_cb(id,finish,NULL);
	return 0;
}
