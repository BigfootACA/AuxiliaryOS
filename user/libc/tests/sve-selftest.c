/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<sys/types.h>
#include<stdio.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<unistd.h>
#include<signal.h>
#include<pthread.h>
#include<sys/auxv.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<asm/hwcap.h>

extern long sve_state_test(const void*input,void*output,long call,long pid);
extern void sve_state_clobber(void);
extern void sve_predicates_read(void*state);

static unsigned passed,failed;
static volatile sig_atomic_t handled;

static void check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;printf("FAIL: %s\n",name);}
}

static void handler(int sig){
	(void)sig;
	sve_state_clobber();
	handled++;
}

static void*worker(void*arg){
	uint8_t input[546],output[546];
	unsigned seed=(uintptr_t)arg;
	for(unsigned i=0;i<sizeof(input);i++)input[i]=(i*37+seed)%256;
	input[544]=0xff,input[545]=0;
	memset(output,0,sizeof(output));
	sve_state_test(input,output,124,0);
	return (void*)(uintptr_t)(memcmp(input,output,sizeof(input))!=0);
}

int main(int argc,char**argv){
	uint8_t input[546],output[546];
	pthread_t thread;
	void*result=NULL;
	unsigned long cap=getauxval(AT_HWCAP);
	if(argc==2&&!strcmp(argv[1],"--exec")){
		uint8_t predicates[34];
		sve_predicates_read(predicates);
		for(unsigned i=0;i<sizeof(predicates);i++)if(predicates[i])return 1;
		return 0;
	}
	printf("sve-selftest: hwcap=%#lx hwcap2=%#lx\n",cap,getauxval(AT_HWCAP2));
	if(!(cap&HWCAP_SVE)){
		check(prctl(PR_SVE_GET_VL,0,0,0,0)<0,"SVE absent rejects vector length query");
		goto done;
	}
	check(prctl(PR_SVE_GET_VL,0,0,0,0)==16,"fixed vector length is 128 bits");
	check(prctl(PR_SVE_SET_VL,64,0,0,0)==16,"vector length request clamps to supported length");
	for(unsigned i=0;i<sizeof(input);i++)input[i]=(i*73+11)%256;
	input[544]=0xff,input[545]=0x0f;
	memset(output,0,sizeof(output));
	sve_state_test(input,output,172,0);
	check(!memcmp(input,output,sizeof(input)),"Z/P/FFR survive first trap and syscalls");
	memset(output,0,sizeof(output));
	long pid=sve_state_test(input,output,220,0);
	if(!pid)_exit(memcmp(input,output,sizeof(input))!=0);
	int status=0;
	bool same=!memcmp(input,output,sizeof(input));
	long waited=waitpid(pid,&status,0);
	if(!same||waited!=pid||status)
		printf("sve-selftest: fork pid=%ld wait=%ld status=%#x pixels=%u\n",pid,waited,status,same);
	check(pid>0&&same&&waited==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"fork copies vector state and preserves the parent");
	int r=pthread_create(&thread,NULL,worker,(void*)97);
	check(!r,"create competing vector task");
	result=worker((void*)13);
	check(!result,"parent vector state survives yields and timer preemption");
	if(!r)check(!pthread_join(thread,&result)&&!result,"peer vector state remains isolated");
	signal(SIGUSR1,handler);
	memset(output,0,sizeof(output));
	sve_state_test(input,output,129,getpid());
	check(handled==32&&!memcmp(input,output,sizeof(input)),"signal clobbers Z/P/FFR and sigreturn restores them");
	pid=fork();
	if(!pid){
		char*args[]={"sve-selftest","--exec",NULL};
		execve("/usr/bin/sve-selftest",args,NULL);
		_exit(127);
	}
	status=0;
	check(pid>0&&waitpid(pid,&status,0)==pid&&status==0,"exec resets predicate and FFR state before the new image");
done:
	printf("sve-selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
