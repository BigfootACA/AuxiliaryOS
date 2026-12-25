/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "previous-masters-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include"../../arch/arm64/cpu/previous-masters.h"

#define SPE (UINT64_C(1)<<32)
#define TRBE (UINT64_C(1)<<44)
#define OWNED_ABOVE BIT(4)

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static uint64_t fake_regs[PREVIOUS_PROFILE_LIMIT+1];
static unsigned fake_reads[PREVIOUS_PROFILE_LIMIT+1];

static uint64_t fake_read(previous_sysreg reg){
	fake_reads[reg]++;
	return fake_regs[reg];
}

static bool traces(uint64_t features,uint64_t trace_id,uint64_t trace_limit,uint64_t profile_id,uint64_t profile_limit){
	memset(fake_reads,0,sizeof(fake_reads));
	fake_regs[PREVIOUS_DEBUG_FEATURES]=features;
	fake_regs[PREVIOUS_TRACE_ID]=trace_id;
	fake_regs[PREVIOUS_TRACE_LIMIT]=trace_limit;
	fake_regs[PREVIOUS_PROFILE_ID]=profile_id;
	fake_regs[PREVIOUS_PROFILE_LIMIT]=profile_limit;
	return previous_cpu_traces(fake_read);
}

static void buffers(void){
	check(!traces(0,0,1,0,1)&&!fake_reads[PREVIOUS_TRACE_ID]&&!fake_reads[PREVIOUS_TRACE_LIMIT]&&
		!fake_reads[PREVIOUS_PROFILE_ID]&&!fake_reads[PREVIOUS_PROFILE_LIMIT],
		"a CPU without the buffers is asked for its features only");
	check(!traces(TRBE|SPE,0,0x1000,0,0x1000),"buffers that are off write nothing");
	check(traces(TRBE|SPE,0,0x1001,0,0),"a trace buffer that is on is found");
	check(traces(TRBE|SPE,0,0,0,0x1001),"a profiling buffer that is on is found");
	check(traces(SPE,0,0,0,1)&&!fake_reads[PREVIOUS_TRACE_ID],"each buffer is asked for by its own feature");
	check(!traces(TRBE|SPE,OWNED_ABOVE,1,OWNED_ABOVE,1)&&!fake_reads[PREVIOUS_TRACE_LIMIT]&&
		!fake_reads[PREVIOUS_PROFILE_LIMIT],"a buffer of a higher exception level is not touched");
}

static size_t tracing_cpu;
static unsigned asked[ARRAYLEN(cpus_virt_map)];

static uint64_t one_cpu_read(previous_sysreg reg){
	size_t index=cpu_get_current()->index;
	if(reg==PREVIOUS_DEBUG_FEATURES){
		asked[index]++;
		return TRBE;
	}
	return reg==PREVIOUS_TRACE_LIMIT&&index==tracing_cpu;
}

static void every_cpu(void){
	size_t last=0;
	bool all=true;
	tracing_cpu=SIZE_MAX;
	memset(asked,0,sizeof(asked));
	check(!previous_cpus_check(one_cpu_read),"no CPU traces");
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		bool running=cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING;
		if(running)last=i;
		all&=asked[i]==(running?1U:0U);
	}
	check(all,"every running CPU is asked once, on that CPU");
	tracing_cpu=last;
	check(previous_cpus_check(one_cpu_read)!=NULL,"one CPU that traces is enough");
}

static completion late_go,late_gone;

/* A CPU that has both buffers off, and says so only when it is let go. */
static uint64_t late_read(previous_sysreg reg){
	if(reg==PREVIOUS_DEBUG_FEATURES){
		wait_for_completion_uninterruptible(&late_go);
		complete(&late_gone);
	}
	return 0;
}

static void late_cpu(void){
	const char*why;
	completion_init(&late_go,"previous-late-go");
	completion_init(&late_gone,"previous-late-gone");
	why=previous_cpus_check(late_read);
	check(why&&!late_gone.done,"a CPU that does not answer in time is not waited for");
	complete_all(&late_go);
	check(!selftest_wait_completion(&late_gone),"its answer still comes, to nobody");
	check(!previous_cpus_check(late_read),"and it can be asked again");
}

static const struct remote_node{
	const char*name;
	bool enabled;
}remote_nodes[]={
	{"serial@1000",true},{"remoteproc@2000",true},{"remoteproc-dsp@3000",true},{"pronto@4000",true},{"remoteproc@5000",false},
};
static previous_remote remote_state[ARRAY_SIZE(remote_nodes)];
static unsigned remote_asked[ARRAY_SIZE(remote_nodes)];

static previous_remote fake_look(fdt tree,int node){
	const char*name=fdt_get_name(tree,node,NULL);
	for(size_t i=0;i<ARRAY_SIZE(remote_nodes);i++)if(!strcmp(name,remote_nodes[i].name)){
		remote_asked[i]++;
		return remote_state[i];
	}
	return PREVIOUS_REMOTE_NONE;
}

static bool remotes_wait(fdt tree,previous_remote first,previous_remote second,previous_remote third){
	memset(remote_asked,0,sizeof(remote_asked));
	remote_state[0]=PREVIOUS_REMOTE_NONE;
	remote_state[1]=first,remote_state[2]=second,remote_state[3]=third;
	remote_state[4]=PREVIOUS_REMOTE_RUNNING;
	return previous_remotes_check(tree,fake_look)!=NULL;
}

/* The nodes' phandles count from 1, in their order. */
#define SERIAL 1U
#define REMOTE 2U
#define REMOTE_DSP 3U
#define REMOTE_DISABLED 5U
#define ALL PREVIOUS_REMOTE_CONTAINED
#define OFFLINE PREVIOUS_REMOTE_LISTED_OFFLINE
#define ATTACHED PREVIOUS_REMOTE_LISTED_ATTACHED
#define RUNNING PREVIOUS_REMOTE_LISTED_RUNNING

/* Whether REMOTE, which has no driver, is refused with this list; the others are stopped. */
static bool list_refused(fdt tree,const uint32_t*cells,size_t count){
	fdt32_t raw[16];
	int chosen;
	for(size_t i=0;i<count;i++)raw[i]=cpu_to_fdt32(cells[i]);
	if((chosen=fdt_path_offset(tree,"/chosen"))<0||
		fdt_setprop(tree,chosen,PREVIOUS_REMOTES_PROP,raw,(int)(count*sizeof(*raw)))){
		check(false,"write a list of remote processors");
		return false;
	}
	return remotes_wait(tree,PREVIOUS_REMOTE_NONE,PREVIOUS_REMOTE_STOPPED,PREVIOUS_REMOTE_STOPPED);
}
#define REFUSED(...) list_refused(tree,(const uint32_t[]){__VA_ARGS__},ARRAY_SIZE(((const uint32_t[]){__VA_ARGS__})))

static void listed(fdt tree){
	check(!REFUSED(1,1,REMOTE,RUNNING,ALL),"one without a driver passes when listed as contained");
	check(!REFUSED(1,1,REMOTE,ATTACHED,ALL),"so does one the previous system only attached to");
	check(!REFUSED(1,1,REMOTE,OFFLINE,ALL),"and one it did not start");
	for(unsigned bit=0;bit<4;bit++){
		check(REFUSED(1,1,REMOTE,RUNNING,ALL&~BIT(bit)),"each fact must be confirmed");
		check(REFUSED(1,1,REMOTE,OFFLINE,ALL&~BIT(bit)),"offline does not make up for a fact");
	}
	check(REFUSED(1,1,REMOTE,ATTACHED,0),"attached without flags is refused");
	check(REFUSED(1,1,REMOTE,RUNNING,ALL|BIT(4)),"an unknown flag is refused");
	check(REFUSED(1,1,REMOTE,3,ALL),"an unknown state is refused");
	check(REFUSED(1,0),"one that is not listed is refused");
	check(REFUSED(1,1,REMOTE_DSP,RUNNING,ALL),"a list of others does not help");
	check(REFUSED(0,1,REMOTE,RUNNING,ALL),"a list that could not be made is refused");
	check(REFUSED(2,1,REMOTE,RUNNING,ALL),"a version not known here is refused");
	check(REFUSED(1),"a list without a count is refused");
	check(REFUSED(1,2,REMOTE,RUNNING,ALL),"a list shorter than its count is refused");
	check(!REFUSED(1,1,REMOTE,RUNNING,ALL,0,0,0,0,0,0),"room left for more remotes is passed");
	check(REFUSED(1,1,REMOTE,RUNNING,ALL,0,0,0,0,0,1),"room that is not empty is refused");
	check(REFUSED(1,1,REMOTE,RUNNING,ALL,REMOTE_DSP,OFFLINE,0),"an entry beyond the count is refused");
	check(REFUSED(1,1,REMOTE,RUNNING,ALL,0),"room for a part of an entry is refused");
	check(REFUSED(0,0,0,0,0,0,0,0),"room that was never filled is refused");
	check(REFUSED(1,2,REMOTE,OFFLINE,ALL,REMOTE,RUNNING,ALL),"a remote listed twice is refused");
	check(REFUSED(1,2,REMOTE,RUNNING,ALL,99,OFFLINE,ALL),"a remote the tree does not have is refused");
	check(REFUSED(1,2,REMOTE,RUNNING,ALL,SERIAL,RUNNING,0),"a listed one counts whatever its node is called");
	check(REFUSED(1,2,REMOTE,RUNNING,ALL,REMOTE_DISABLED,OFFLINE,ALL),"a listed one is asked even if the tree disables it");
	check(!REFUSED(1,2,REMOTE,RUNNING,ALL,REMOTE_DSP,RUNNING,0),"a remote started again here needs no flags");
	check(!REFUSED(1,1,REMOTE,RUNNING,ALL)&&
		remotes_wait(tree,PREVIOUS_REMOTE_NONE,PREVIOUS_REMOTE_RUNNING,PREVIOUS_REMOTE_STOPPED),
		"a list does not speak for a driver that says running");
}

static void remotes(void){
	static uint64_t storage[256];
	const fdt32_t empty[]={cpu_to_fdt32(PREVIOUS_REMOTES_VERSION),0};
	fdt tree=storage;
	const previous_remote none=PREVIOUS_REMOTE_NONE,stopped=PREVIOUS_REMOTE_STOPPED,running=PREVIOUS_REMOTE_RUNNING;
	int soc,node;
	bool made=!fdt_create_empty_tree(tree,sizeof(storage))&&(soc=fdt_add_subnode(tree,0,"soc"))>=0;
	for(size_t i=0;made&&i<ARRAY_SIZE(remote_nodes);i++){
		made=(soc=fdt_path_offset(tree,"/soc"))>=0&&(node=fdt_add_subnode(tree,soc,remote_nodes[i].name))>=0&&
			!fdt_setprop_string(tree,node,"status",remote_nodes[i].enabled?"okay":"disabled")&&
			!fdt_setprop_u32(tree,node,"phandle",(uint32_t)i+1);
	}
	check(made,"make a tree of remote processors");
	if(!made)return;
	check(remotes_wait(tree,stopped,stopped,stopped),"a system before that has no chosen node is refused");
	made=(node=fdt_add_subnode(tree,0,"chosen"))>=0;
	check(made&&remotes_wait(tree,stopped,stopped,stopped),"and so is one that made no list");
	made=made&&!fdt_setprop(tree,node,PREVIOUS_REMOTES_PROP,empty,sizeof(empty));
	check(made,"write a list without remotes");
	if(!made)return;
	check(!remotes_wait(tree,stopped,stopped,stopped)&&remote_asked[1]&&remote_asked[2]&&remote_asked[3],
		"all of them stopped or started again");
	check(!remote_asked[4],"a disabled one is not asked");
	check(remotes_wait(tree,stopped,running,stopped),"one that may still run is found");
	check(remotes_wait(tree,none,stopped,stopped),"an enabled one without a driver counts as running");
	check(remotes_wait(tree,stopped,stopped,running),"a driver's answer counts whatever the node is called");
	check(!remotes_wait(tree,stopped,stopped,none),"a node that is none is passed");
	listed(tree);
}

static int previous_masters_selftest(void){
	const char*why;
	passed=failed=0;
	buffers();
	every_cpu();
	late_cpu();
	remotes();
	why=previous_masters_running();
	log_info("on this machine: %s",why?:"none");
	log_info("previous masters probe: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(previous_masters,"previous-masters","bus masters a previous system left running",
	previous_masters_selftest,SELFTEST_DEFAULT);
