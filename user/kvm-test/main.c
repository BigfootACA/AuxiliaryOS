/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<linux/kvm.h>
#include<sys/mman.h>
#include<sys/ioctl.h>
#include<sys/wait.h>
#include<signal.h>
#include<pthread.h>
#include<fcntl.h>
#include<errno.h>
#include<unistd.h>
#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include"kvm-test.h"

#define TEST_HOLE (TEST_RAM+0x20000)
#define TEST_ROM (TEST_RAM+0x30000)

extern char kvm_guest_start[],kvm_guest_end[],kvm_guest_load[],kvm_guest_store[],kvm_guest_spin[];
static unsigned passed,failed;
static volatile sig_atomic_t alarm_seen;

bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		printf("FAIL: KVM %s (errno=%d)\n",description,errno);
		fflush(stdout);
	}
	return success;
}

int set_reg(int cpu,uint64_t id,uint64_t value){
	struct kvm_one_reg reg={.id=id,.addr=(uintptr_t)&value};
	return ioctl(cpu,KVM_SET_ONE_REG,&reg);
}

uint64_t get_reg(int cpu,uint64_t id){
	uint64_t value=UINT64_MAX;
	struct kvm_one_reg reg={.id=id,.addr=(uintptr_t)&value};
	check(ioctl(cpu,KVM_GET_ONE_REG,&reg)==0,"get one register");
	return value;
}

static void entry_at(int cpu,char*entry,uint64_t target,uint64_t value){
	check(!set_reg(cpu,REG64(regs.pc),TEST_RAM+(entry-kvm_guest_start)),"set guest PC");
	check(!set_reg(cpu,REG64(regs.regs[0]),TEST_RAM+TEST_PAGE),"set guest data pointer");
	check(!set_reg(cpu,REG64(regs.regs[1]),target),"set guest access target");
	check(!set_reg(cpu,REG64(regs.regs[2]),value),"set guest store value");
	check(!set_reg(cpu,REG64(regs.regs[9]),TEST_MMIO),"set MMIO device address");
}

bool mmio(int cpu,struct kvm_run*run,uint64_t address,unsigned size,bool write){
	int result;
	do{
		result=ioctl(cpu,KVM_RUN,0);
	}while(result<0&&errno==EINTR&&!run->immediate_exit&&!alarm_seen);
	if(!check(result==0,"run guest to a userspace exit"))return false;
	if(!check(run->exit_reason==KVM_EXIT_MMIO,"real MMIO exit reason")){
		printf("KVM exit %u internal %u ESR 0x%llx\n",run->exit_reason,run->internal.suberror,(unsigned long long)run->internal.data[1]);
		return false;
	}
	return check(run->mmio.phys_addr==address&&run->mmio.len==size&&run->mmio.is_write==write,"MMIO address, size and direction");
}

static uint64_t mmio_data(struct kvm_run*run){
	uint64_t value=0;
	memcpy(&value,run->mmio.data,sizeof(value));
	return value;
}

void finish_pending(int cpu,struct kvm_run*run){
	__atomic_store_n(&run->immediate_exit,1,__ATOMIC_RELEASE);
	check(ioctl(cpu,KVM_RUN,0)<0&&errno==EINTR,"pending MMIO completes before immediate exit");
	check(run->exit_reason==KVM_EXIT_INTR,"immediate exit reports an interrupt");
	__atomic_store_n(&run->immediate_exit,0,__ATOMIC_RELEASE);
}

static void alarm_handler(int signal){
	(void)signal;
	alarm_seen=1;
}

typedef struct signal_request{
	pthread_t target;
	int result;
}signal_request;

static void*interrupt_guest(void*argument){
	signal_request*request=argument;
	usleep(200000);
	request->result=pthread_kill(request->target,SIGALRM);
	return NULL;
}

static void register_tests(int cpu){
	struct kvm_reg_list count={.n=0};
	check(ioctl(cpu,KVM_GET_REG_LIST,&count)<0&&errno==E2BIG&&count.n>=75&&count.n<512,"register-list size negotiation");
	struct kvm_reg_list*list=malloc(sizeof(*list)+count.n*sizeof(uint64_t));
	if(!check(list!=NULL,"allocate register list"))return;
	list->n=count.n;
	check(!ioctl(cpu,KVM_GET_REG_LIST,list),"retrieve register list");
	for(unsigned index=0;index<list->n;index++){
		__u128 value=0;
		struct kvm_one_reg reg={.id=list->reg[index],.addr=(uintptr_t)&value};
		check(!ioctl(cpu,KVM_GET_ONE_REG,&reg),"read every listed register with its ABI size");
	}
	free(list);
	check(!set_reg(cpu,REG64(regs.regs[11]),UINT64_C(0x123456789abcdef0)),"set 64-bit core register");
	check(get_reg(cpu,REG64(regs.regs[11]))==UINT64_C(0x123456789abcdef0),"read 64-bit core register");
	__u128 vector=((__u128)UINT64_C(0x1122334455667788)<<64)|UINT64_C(0x99aabbccddeeff00),read=0;
	struct kvm_one_reg reg={.id=REG128(fp_regs.vregs[8]),.addr=(uintptr_t)&vector};
	check(!ioctl(cpu,KVM_SET_ONE_REG,&reg),"set 128-bit FPSIMD register");
	reg.addr=(uintptr_t)&read;
	check(!ioctl(cpu,KVM_GET_ONE_REG,&reg)&&read==vector,"read 128-bit FPSIMD register");
	reg.id=REG64(regs.regs[0])^KVM_REG_SIZE_U64^KVM_REG_SIZE_U128;
	check(ioctl(cpu,KVM_GET_ONE_REG,&reg)<0&&errno==EINVAL,"reject wrong core-register size");
	reg.id=KVM_REG_ARM64|KVM_REG_SIZE_U64|KVM_REG_ARM64_SYSREG|0xffff;
	check(ioctl(cpu,KVM_GET_ONE_REG,&reg)<0&&errno==ENOENT,"reject an absent system register");
	check(ioctl(cpu,KVM_GET_ONE_REG,(void*)1)<0&&errno==EFAULT,"bad register request pointer is EFAULT");
}

int main(int argc,char**argv){
	if(argc>1&&!strcmp(argv[1],"--help")){
		puts("Usage: kvm-test\n\nRun Linux KVM ABI and guest-execution regression tests.");
		return 0;
	}
	int device=-1,vm=-1,cpu=-1;
	uint8_t*ram=MAP_FAILED;
	struct kvm_run*run=MAP_FAILED;
	device=open("/dev/kvm",O_RDWR|O_CLOEXEC);
	if(!check(device>=0,"open device"))goto done;
	check(ioctl(device,KVM_GET_API_VERSION,0)==12,"Linux API version");
	check(ioctl(device,KVM_GET_API_VERSION,1)<0&&errno==EINVAL,"API version rejects a nonzero argument");
	check(ioctl(device,KVM_GET_VCPU_MMAP_SIZE,0)==TEST_PAGE,"shared run mapping size");
	check(ioctl(device,KVM_CHECK_EXTENSION,UINT64_MAX)==0,"unknown capability stays unsupported");
	if(ioctl(device,KVM_CHECK_EXTENSION,KVM_CAP_USER_MEMORY)==0){
		check(ioctl(device,KVM_CREATE_VM,0)<0&&errno==ENODEV,"VM creation requires a real execution engine");
		printf("KVM_UAPI_BASIC_%s: %u passed, %u failed\nKVM_EXECUTION_SKIP: no owned EL2 in this guest\n",failed?"FAIL":"PASS",passed,failed);
		goto done;
	}
	check(ioctl(device,KVM_CREATE_VM,1UL<<30)<0&&errno==EINVAL,"reject unknown VM type bits");
	vm=ioctl(device,KVM_CREATE_VM,0);
	if(!check(vm>=0,"create actual VM"))goto done;
	check((fcntl(vm,F_GETFD)&FD_CLOEXEC)!=0,"VM file description starts close-on-exec");
	check(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_SYNC_MMU)==1,"MM invalidation capability");
	int max_vcpus=ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_MAX_VCPUS);
	check(max_vcpus>0&&ioctl(vm,KVM_CREATE_VCPU,max_vcpus)<0&&errno==EINVAL,"reject vCPU IDs at the advertised limit");
	struct kvm_vcpu_init init={0};
	check(!ioctl(vm,KVM_ARM_PREFERRED_TARGET,&init)&&init.target==KVM_ARM_TARGET_GENERIC_V8,"preferred generic ARM64 target");
	cpu=ioctl(vm,KVM_CREATE_VCPU,0);
	if(!check(cpu>=0,"create actual vCPU"))goto done;
	check((fcntl(cpu,F_GETFD)&FD_CLOEXEC)!=0,"vCPU file description starts close-on-exec");
	check(ioctl(vm,KVM_CREATE_VCPU,0)<0&&errno==EEXIST,"duplicate vCPU ID is rejected");
	int spare=ioctl(vm,KVM_CREATE_VCPU,1);
	check(spare>=0,"create a second vCPU description");
	if(spare>=0)close(spare);
	check(ioctl(vm,KVM_CREATE_VCPU,1)<0&&errno==EEXIST,"closed vCPU ID remains owned by the VM");
	check(ioctl(cpu,KVM_RUN,0)<0&&errno==ENOEXEC,"run requires ARM VCPU_INIT");
	check(!ioctl(cpu,KVM_ARM_VCPU_INIT,&init),"initialize ARM64 vCPU");
	register_tests(cpu);
	pid_t child=fork();
	check(child>=0,"fork inherited VM descriptions");
	if(child==0){
		errno=0;
		_exit(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_USER_MEMORY)<0&&errno==EIO?0:3);
	}
	if(child>0){
		int status=0;
		check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0,"inherited descriptions reject a different creating MM");
	}
	ram=mmap(NULL,2*TEST_PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(!check(ram!=MAP_FAILED,"allocate ordinary userspace guest RAM"))goto done;
	if(!check(kvm_guest_end-kvm_guest_start<=TEST_PAGE,"raw guest code and vectors fit before the guest data page"))goto done;
	memcpy(ram,kvm_guest_start,kvm_guest_end-kvm_guest_start);
	struct kvm_userspace_memory_region region={.slot=0,.guest_phys_addr=TEST_RAM,.memory_size=2*TEST_PAGE,.userspace_addr=(uintptr_t)ram};
	check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&region),"register normal RAM using the Linux region ABI");
	struct kvm_userspace_memory_region overlap=region;
	overlap.slot=2;
	overlap.guest_phys_addr=TEST_RAM+TEST_PAGE;
	check(ioctl(vm,KVM_SET_USER_MEMORY_REGION,&overlap)<0&&errno==EINVAL,"reject overlapping guest-physical memory slots");
	overlap.guest_phys_addr=UINT64_MAX;
	overlap.memory_size=TEST_PAGE;
	check(ioctl(vm,KVM_SET_USER_MEMORY_REGION,&overlap)<0&&errno==EINVAL,"reject overflowing guest-physical memory ranges");
	overlap.guest_phys_addr=UINT64_C(1)<<63;
	check(ioctl(vm,KVM_SET_USER_MEMORY_REGION,&overlap)<0&&errno==EINVAL,"reject memory beyond the VM IPA width");
	run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,cpu,0);
	if(!check(run!=MAP_FAILED,"map actual shared kvm_run page"))goto done;
	check(!set_reg(cpu,ARM64_SYS_REG(3,0,1,0,2),3U<<20),"enable guest FPSIMD through architectural register state");
	entry_at(cpu,kvm_guest_start,0,0);
	if(!mmio(cpu,run,TEST_MMIO,8,true))goto done;
	check(mmio_data(run)==42,"actual guest arithmetic reaches MMIO");
	uint64_t pc=get_reg(cpu,REG64(regs.pc));
	run->mmio.len=UINT32_MAX;
	run->mmio.is_write=0;
	run->mmio.phys_addr=UINT64_MAX;
	finish_pending(cpu,run);
	check(get_reg(cpu,REG64(regs.pc))==pc+4,"untrusted shared MMIO metadata cannot corrupt pending completion");
	if(!mmio(cpu,run,TEST_MMIO+8,1,false))goto done;
	run->mmio.data[0]=0x80;
	run->mmio.len=UINT32_MAX;
	if(!mmio(cpu,run,TEST_MMIO+16,8,true))goto done;
	check(mmio_data(run)==UINT64_C(0xffffffffffffff80),"signed MMIO read extends to X register width");
	uint64_t*data=(void*)(ram+TEST_PAGE);
	check(data[0]==4&&data[1]==UINT64_C(0xffffffffffffff80),"real guest CurrentEL and memory stores");
	check(data[2]==UINT64_C(0x5a5a5a5a5a5a5a5a),"real guest FPSIMD store");
	if(!mmio(cpu,run,TEST_MMIO+24,1,false))goto done;
	run->mmio.data[0]=0x81;
	if(!mmio(cpu,run,TEST_MMIO+32,8,true))goto done;
	check(mmio_data(run)==UINT64_C(0x00000000ffffff81),"signed MMIO read respects W-register zero extension");
	if(!mmio(cpu,run,TEST_MMIO+40,8,true))goto done;
	check(mmio_data(run)==0x1234&&get_reg(cpu,ARM64_SYS_REG(3,0,13,0,1))==0x1234,"trapped guest system-register writes update the real virtual bank");
	finish_pending(cpu,run);
	struct kvm_userspace_memory_region hole={.slot=1,.guest_phys_addr=TEST_HOLE,.memory_size=TEST_PAGE,.userspace_addr=0};
	check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&hole),"register an unmapped HVA without eagerly pinning it");
	entry_at(cpu,kvm_guest_load,TEST_HOLE,0);
	check(ioctl(cpu,KVM_RUN,0)<0&&errno==EFAULT,"faulting declared RAM with no HVA storage returns EFAULT");
	hole.memory_size=0;
	check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&hole),"remove a memory slot");
	entry_at(cpu,kvm_guest_load,TEST_HOLE,0);
	if(!mmio(cpu,run,TEST_HOLE,8,false))goto done;
	uint64_t response=109;
	memcpy(run->mmio.data,&response,sizeof(response));
	if(!mmio(cpu,run,TEST_MMIO,8,true))goto done;
	check(mmio_data(run)==response,"removed RAM is now a real userspace MMIO device");
	finish_pending(cpu,run);
	struct kvm_userspace_memory_region rom={.slot=1,.flags=KVM_MEM_READONLY,.guest_phys_addr=TEST_ROM,
		.memory_size=TEST_PAGE,.userspace_addr=(uintptr_t)(ram+TEST_PAGE)};
	check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&rom),"register a read-only memory slot");
	entry_at(cpu,kvm_guest_store,TEST_ROM,0xdead);
	if(!mmio(cpu,run,TEST_ROM,8,true))goto done;
	check(mmio_data(run)==0xdead&&data[0]==4,"read-only slot writes exit to userspace and preserve backing");
	finish_pending(cpu,run);
	rom.memory_size=0;
	check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&rom),"delete read-only slot");
	check(!mprotect(ram+TEST_PAGE,TEST_PAGE,PROT_READ),"revoke host write permission");
	entry_at(cpu,kvm_guest_store,TEST_RAM+TEST_PAGE,0xbad);
	check(ioctl(cpu,KVM_RUN,0)<0&&errno==EFAULT,"guest RW slot cannot bypass host read-only memory");
	check(!mprotect(ram+TEST_PAGE,TEST_PAGE,PROT_READ|PROT_WRITE),"restore host RAM permission");
	struct sigaction action={.sa_handler=alarm_handler};
	sigemptyset(&action.sa_mask);
	check(!sigaction(SIGALRM,&action,NULL),"install host interruption handler");
	entry_at(cpu,kvm_guest_spin,0,0);
	signal_request request={.target=pthread_self(),.result=-1};
	pthread_t interrupter;
	if(!check(!pthread_create(&interrupter,NULL,interrupt_guest,&request),"start host signal sender"))goto done;
	check(ioctl(cpu,KVM_RUN,0)<0&&errno==EINTR&&alarm_seen,"host signal interrupts a DAIF-masked infinite guest");
	check(!pthread_join(interrupter,NULL)&&!request.result,"signal sender completes and joins");
	kvm_power_tests(device,ram);
	kvm_interrupt_tests(device,ram);
	kvm_vgic_tests(device);
	kvm_cpu_tests(device);
	close(vm);
	vm=-1;
	data[0]=127;
	entry_at(cpu,kvm_guest_load,TEST_RAM+TEST_PAGE,0);
	if(!mmio(cpu,run,TEST_MMIO,8,true))goto done;
	check(mmio_data(run)==127,"vCPU description keeps the VM alive after VM fd close");
	finish_pending(cpu,run);
	close(cpu);
	cpu=-1;
	run->immediate_exit=0x5a;
	check(run->immediate_exit==0x5a,"shared mapping remains owned after all KVM descriptions close");
	printf("KVM_EXECUTION_%s: %u passed, %u failed\n",failed?"FAIL":"PASS",passed,failed);
done:
	if(cpu>=0)close(cpu);
	if(vm>=0)close(vm);
	if(device>=0)close(device);
	if(run!=MAP_FAILED)munmap(run,TEST_PAGE);
	if(ram!=MAP_FAILED)munmap(ram,2*TEST_PAGE);
	printf("KVM_UAPI_TEST_DONE: %u passed, %u failed\n",passed,failed);
	fflush(stdout);
	return failed?1:0;
}
