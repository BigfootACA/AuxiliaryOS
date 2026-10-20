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

enum exit_limits{
	EXIT_API=3,
	EXIT_MAX_CPUS=256,
	EXIT_BUCKETS=16384,
	EXIT_MAX_IMAGE=512U*1024U*1024U,
	EXIT_VECTOR_READY=4,
	EXIT_EL2H=9,
	EXIT_MODE_MASK=31,
	EXIT_SYNC_LOWER=0x2121,
	EXIT_IRQ_LOWER=0x2122,
	EXIT_FIQ_LOWER=0x2124,
	EXIT_SERROR_LOWER=0x2128,
	EXIT_SYS64=0x18,
	EXIT_SYS_RT_MASK=31U<<5,
};

/* The authenticated trap entry loads the saved vector into X1. Observe the
 * following instruction, before it changes X2. No guest memory read or write
 * is needed, and async vectors never inherit a stale synchronous syndrome. */
#define EXIT_VECTOR_LOAD UINT32_C(0xf940a3e1)

typedef struct exit_key{
	uint64_t vector,esr,pc;
}exit_key;

typedef struct exit_bucket{
	exit_key key;
	uint64_t traps,full;
}exit_bucket;

typedef struct exit_cpu{
	struct qemu_plugin_register*vector,*esr,*elr,*pstate;
	GByteArray*bytes;
	GHashTable*buckets;
	exit_key pending;
	uint64_t raw_esr,traps,full,trap_overflow,full_overflow,errors;
	bool active;
}exit_cpu;

QEMU_PLUGIN_EXPORT int qemu_plugin_version=EXIT_API;

static uint64_t kernel_start,kernel_end,physical_start,hyp_start,hyp_end,marker,stop,trap,full_exit;
static uint8_t*kernel_bytes;
static char elf_hash[65];
static const char*output;
static unsigned cpus;
static exit_cpu*states;
static atomic_bool started,stopped,invalid;

static bool read_map(const char*path){
	FILE*file=fopen(path,"r");
	if(!file)return false;
	bool valid=fscanf(
		file,"elf %64s\nkernel %"SCNx64" %"SCNx64" %"SCNx64"\nmarker %"SCNx64"\nhyp %"SCNx64" %"SCNx64"\n",
		elf_hash,&kernel_start,&kernel_end,&physical_start,&marker,&hyp_start,&hyp_end
	)==7;
	valid=valid&&strlen(elf_hash)==64&&strspn(elf_hash,"0123456789abcdef")==64;
	valid=valid&&kernel_start<kernel_end&&kernel_end-kernel_start<=EXIT_MAX_IMAGE;
	valid=valid&&marker>=kernel_start&&marker<kernel_end&&hyp_start>=kernel_start&&hyp_start<hyp_end&&hyp_end<=kernel_end;
	valid=valid&&kernel_end-kernel_start<=UINT64_MAX-physical_start;
	uint64_t first,last;
	char name[256];
	int result;
	while(valid&&(result=fscanf(file,"%"SCNx64" %"SCNx64" %255s",&first,&last,name))!=EOF){
		valid=result==3&&first>=kernel_start&&first<last&&last<=kernel_end;
		uint64_t*entry=NULL;
		if(!strcmp(name,"kexec_arm64_enter"))entry=&stop;
		if(!strcmp(name,"hyp_vcpu_trap"))entry=&trap;
		if(!strcmp(name,"hyp_vcpu_exit"))entry=&full_exit;
		if(valid&&entry){
			if(*entry||last-first<2*sizeof(uint32_t))valid=false;
			*entry=first;
		}
	}
	fclose(file);
	if(!valid||!stop||stop==marker||trap<hyp_start||trap>=hyp_end||full_exit<hyp_start||full_exit>=hyp_end)return false;
	char image[PATH_MAX];
	int length=snprintf(image,sizeof(image),"%s.image",path);
	if(length<0||(size_t)length>=sizeof(image))return false;
	file=fopen(image,"rb");
	if(!file)return false;
	size_t size=kernel_end-kernel_start;
	kernel_bytes=malloc(size);
	valid=kernel_bytes&&fread(kernel_bytes,1,size,file)==size&&fgetc(file)==EOF;
	fclose(file);
	if(!valid)return false;
	const uint8_t*bytes=kernel_bytes+trap-kernel_start;
	uint32_t instruction=(uint32_t)bytes[0]|(uint32_t)bytes[1]<<8|(uint32_t)bytes[2]<<16|(uint32_t)bytes[3]<<24;
	return instruction==EXIT_VECTOR_LOAD;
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

static guint key_hash(gconstpointer data){
	const exit_key*key=data;
	uint64_t value=key->pc^(key->esr<<17)^(key->vector<<41);
	return (guint)(value^(value>>32));
}

static gboolean key_equal(gconstpointer left,gconstpointer right){
	const exit_key*a=left,*b=right;
	return a->vector==b->vector&&a->esr==b->esr&&a->pc==b->pc;
}

static void initialize(qemu_plugin_id_t id,unsigned cpu){
	(void)id;
	if(cpu>=cpus||states[cpu].bytes){
		atomic_store(&invalid,true);
		return;
	}
	exit_cpu*state=&states[cpu];
	state->bytes=g_byte_array_sized_new(sizeof(uint64_t));
	state->buckets=g_hash_table_new_full(key_hash,key_equal,NULL,g_free);
	GArray*registers=qemu_plugin_get_registers();
	for(guint index=0;index<registers->len;index++){
		qemu_plugin_reg_descriptor*entry=&g_array_index(registers,qemu_plugin_reg_descriptor,index);
		if(!entry->name)continue;
		if(!g_ascii_strcasecmp(entry->name,"cpsr"))state->pstate=entry->handle;
		if(!g_ascii_strcasecmp(entry->name,"x1"))state->vector=entry->handle;
		if(!g_ascii_strcasecmp(entry->name,"ESR_EL2"))state->esr=entry->handle;
		if(!g_ascii_strcasecmp(entry->name,"ELR_EL2"))state->elr=entry->handle;
	}
	g_array_free(registers,true);
	if(!state->pstate||!state->vector||!state->esr||!state->elr){
		atomic_store(&invalid,true);
		qemu_plugin_outs("EFI full-exit observer: required EL2 register handles are unavailable\n");
	}
}

static bool read_register(exit_cpu*state,struct qemu_plugin_register*handle,unsigned size,uint64_t*value){
	if(!handle||!state->bytes)return false;
	g_byte_array_set_size(state->bytes,0);
	if(qemu_plugin_read_register(handle,state->bytes)!=(int)size||state->bytes->len!=size)return false;
	*value=0;
	for(unsigned byte=0;byte<size;byte++)*value|=(uint64_t)state->bytes->data[byte]<<(8*byte);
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

static void increment(exit_cpu*state,const exit_key*key,bool full){
	exit_bucket*bucket=g_hash_table_lookup(state->buckets,key);
	if(!bucket&&g_hash_table_size(state->buckets)<EXIT_BUCKETS){
		bucket=g_new0(exit_bucket,1);
		bucket->key=*key;
		g_hash_table_insert(state->buckets,&bucket->key,bucket);
	}
	if(bucket){
		if(full)bucket->full++;
		else bucket->traps++;
	}else if(full)state->full_overflow++;
	else state->trap_overflow++;
}

static void observe(unsigned cpu,void*data){
	if(!atomic_load_explicit(&started,memory_order_acquire)||atomic_load_explicit(&stopped,memory_order_acquire))return;
	if(cpu>=cpus){
		atomic_store(&invalid,true);
		return;
	}
	exit_cpu*state=&states[cpu];
	uint64_t mode,esr,pc;
	bool full=data!=NULL;
	if(!read_register(state,state->pstate,4,&mode)||(mode&EXIT_MODE_MASK)!=EXIT_EL2H||
		!read_register(state,state->esr,8,&esr)||!read_register(state,state->elr,8,&pc))goto failed;
	if(full){
		if(!state->active||state->raw_esr!=esr||state->pending.pc!=pc)goto failed;
		state->active=false;
		state->full++;
		increment(state,&state->pending,true);
		return;
	}
	uint64_t vector;
	if(!read_register(state,state->vector,8,&vector))goto failed;
	if(vector!=EXIT_SYNC_LOWER&&vector!=EXIT_IRQ_LOWER&&vector!=EXIT_FIQ_LOWER&&vector!=EXIT_SERROR_LOWER)goto failed;
	state->raw_esr=esr;
	if(vector!=EXIT_SYNC_LOWER)esr=0;
	else if(((esr>>26)&63)==EXIT_SYS64)esr&=~(uint64_t)EXIT_SYS_RT_MASK;
	state->pending=(exit_key){.vector=vector,.esr=esr,.pc=pc};
	state->active=true;
	state->traps++;
	increment(state,&state->pending,false);
	return;
failed:
	state->active=false;
	state->errors++;
	atomic_store(&invalid,true);
}

static void translate(qemu_plugin_id_t id,struct qemu_plugin_tb*tb){
	(void)id;
	uint64_t first=normalize(qemu_plugin_tb_vaddr(tb));
	if(first<kernel_start||first>=kernel_end)return;
	bool authenticated=false;
	for(size_t index=0;index<qemu_plugin_tb_n_insns(tb);index++){
		struct qemu_plugin_insn*insn=qemu_plugin_tb_get_insn(tb,index);
		uint64_t address=normalize(qemu_plugin_insn_vaddr(insn));
		if(address!=marker&&address!=stop&&address!=trap+EXIT_VECTOR_READY&&address!=full_exit)continue;
		if(!authenticated){
			if(!kernel_code(tb))continue;
			authenticated=true;
		}
		if(address==marker)qemu_plugin_register_vcpu_insn_exec_cb(insn,begin,QEMU_PLUGIN_CB_NO_REGS,NULL);
		if(address==stop)qemu_plugin_register_vcpu_insn_exec_cb(insn,end,QEMU_PLUGIN_CB_NO_REGS,NULL);
		if(address==trap+EXIT_VECTOR_READY)qemu_plugin_register_vcpu_insn_exec_cb(insn,observe,QEMU_PLUGIN_CB_R_REGS,NULL);
		if(address==full_exit)qemu_plugin_register_vcpu_insn_exec_cb(insn,observe,QEMU_PLUGIN_CB_R_REGS,&full_exit);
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
		fprintf(file,"# format\tarm64-exit-v1\n# elf_sha256\t%s\n# scope\tauthenticated native EL2 exits\n",elf_hash);
		fprintf(
			file,"# measured\t%u\n# stopped\t%u\n# invalid\t%u\n# cpus\t%u\n",(unsigned)atomic_load(&started),
			(unsigned)atomic_load(&stopped),(unsigned)atomic_load(&invalid),cpus
		);
		fprintf(file,"# S: cpu traps full trap_overflow full_overflow read_errors\n# B: cpu vector syndrome_without_SYS64_Rt guest_pc traps full\n");
		for(unsigned cpu=0;cpu<cpus;cpu++){
			exit_cpu*state=&states[cpu];
			fprintf(
				file,"S\t%u\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\t%"PRIu64"\n",
				cpu,state->traps,state->full,state->trap_overflow,state->full_overflow,state->errors
			);
			if(!state->buckets)continue;
			GHashTableIter iterator;
			gpointer entry;
			g_hash_table_iter_init(&iterator,state->buckets);
			while(g_hash_table_iter_next(&iterator,NULL,&entry)){
				exit_bucket*bucket=entry;
				fprintf(
					file,"B\t%u\t0x%"PRIx64"\t0x%"PRIx64"\t0x%"PRIx64"\t%"PRIu64"\t%"PRIu64"\n",
					cpu,bucket->key.vector,bucket->key.esr,bucket->key.pc,bucket->traps,bucket->full
				);
			}
		}
		if(fclose(file))qemu_plugin_outs("EFI full-exit observer: output flush failed\n");
	}else qemu_plugin_outs("EFI full-exit observer: could not create the owned output file\n");
	for(unsigned cpu=0;cpu<cpus;cpu++){
		if(states[cpu].bytes)g_byte_array_unref(states[cpu].bytes);
		if(states[cpu].buckets)g_hash_table_destroy(states[cpu].buckets);
	}
	free(states);
	free(kernel_bytes);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,const qemu_info_t*info,int argc,char**argv){
	if(!info->system_emulation||strcmp(info->target_name,"aarch64"))return -1;
	if(info->system.smp_vcpus<=0||info->system.smp_vcpus>EXIT_MAX_CPUS)return -1;
	const char*map=NULL;
	for(int index=0;index<argc;index++){
		if(!strncmp(argv[index],"map=",4))map=argv[index]+4;
		else if(!strncmp(argv[index],"out=",4))output=argv[index]+4;
		else return -1;
	}
	if(!map||!output||strlen(output)>PATH_MAX-32||!read_map(map))return -1;
	cpus=info->system.smp_vcpus;
	states=calloc(cpus,sizeof(*states));
	if(!states)return -1;
	qemu_plugin_register_vcpu_init_cb(id,initialize);
	qemu_plugin_register_vcpu_tb_trans_cb(id,translate);
	qemu_plugin_register_atexit_cb(id,finish,NULL);
	return 0;
}
