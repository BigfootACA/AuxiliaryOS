/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"kvm-test.h"
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<pthread.h>
#include<fcntl.h>
#include<unistd.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

#define VDIST UINT64_C(0x08000000)
#define VCPU UINT64_C(0x08010000)
#define VREDIST UINT64_C(0x080a0000)
#define MPIDR_REG ARM64_SYS_REG(3,0,0,0,5)
#define GIC_SYS(_crm,_op2) ((3U<<14)|(12U<<7)|((_crm)<<3)|(_op2))

extern char vgic_guest_start[],vgic_guest_end[],vgic_guest_wait[],vgic_guest_sgi[],vgic_guest_timer[];

static int attr(int fd,uint64_t action,unsigned group,uint64_t index,void*value){
	struct kvm_device_attr request={.group=group,.attr=index,.addr=(uintptr_t)value};
	return ioctl(fd,action,&request);
}

static uint32_t read_dist(int fd,unsigned offset){
	uint32_t value=0;
	check(!attr(fd,KVM_GET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_DIST_REGS,offset,&value),"read VGIC distributor attribute");
	return value;
}

static void write_dist(int fd,unsigned offset,uint32_t value){
	check(!attr(fd,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_DIST_REGS,offset,&value),"write VGIC distributor attribute");
}

static uint64_t result_value(struct kvm_run*run){
	uint64_t value;
	memcpy(&value,run->mmio.data,sizeof(value));
	return value;
}

static bool exit_at(int cpu,struct kvm_run*run,unsigned offset){
	int result=ioctl(cpu,KVM_RUN,0);
	if(!check(!result&&run->exit_reason==KVM_EXIT_MMIO,"VGIC handles guest GIC accesses inside the kernel"))return false;
	return check(run->mmio.phys_addr==TEST_MMIO+offset&&run->mmio.is_write&&run->mmio.len==8,"VGIC fixture reaches its result device");
}

static void point(int cpu,char*code){
	check(!set_reg(cpu,REG64(regs.pc),TEST_RAM+(code-vgic_guest_start)),"set VGIC guest entry");
	check(!set_reg(cpu,REG64(regs.pstate),0x3c5),"start VGIC guest with masked exceptions");
}

static bool configure(int cpu,struct kvm_run*run,unsigned model,unsigned ordinal,uint64_t mpidr){
	point(cpu,vgic_guest_start);
	check(!set_reg(cpu,REG64(sp_el1),TEST_RAM+2*TEST_PAGE),"set VGIC guest exception stack");
	check(!set_reg(cpu,REG64(regs.regs[0]),model),"set virtual GIC model");
	check(!set_reg(cpu,REG64(regs.regs[1]),VDIST),"set distributor GPA");
	check(!set_reg(cpu,REG64(regs.regs[2]),model==3?VREDIST+ordinal*0x20000:VCPU),"set CPU or redistributor GPA");
	check(!set_reg(cpu,REG64(regs.regs[4]),TEST_MMIO),"set VGIC fixture endpoint");
	check(!set_reg(cpu,REG64(regs.regs[6]),0),"disable timer workload during GIC configuration");
	if(!exit_at(cpu,run,0))return false;
	check(result_value(run)==0xfeed,"actual EL1 driver configures distributor and CPU interface");
	finish_pending(cpu,run);
	if(!exit_at(cpu,run,0x18))return false;
	check(result_value(run)==mpidr,"actual guest MPIDR matches its configured virtual affinity");
	finish_pending(cpu,run);
	return true;
}

typedef enum source_kind{
	SOURCE_SPI,
	SOURCE_SGI,
}source_kind;

typedef struct vgic_sender{
	int vm;
	int device;
	int cpu;
	source_kind kind;
	int result;
	int busy_result;
	int busy_error;
}vgic_sender;

static int spi_level(int vm,bool asserted){
	struct kvm_irq_level request={.irq=(KVM_ARM_IRQ_TYPE_SPI<<24)|(77U<<16)|40,.level=asserted};
	return ioctl(vm,KVM_IRQ_LINE,&request);
}

static void*send_interrupt(void*argument){
	vgic_sender*sender=argument;
	usleep(30000);
	uint32_t control;
	sender->busy_result=attr(sender->device,KVM_GET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_DIST_REGS,0,&control);
	sender->busy_error=errno;
	if(sender->kind==SOURCE_SPI)sender->result=spi_level(sender->vm,true);
	else sender->result=ioctl(sender->cpu,KVM_RUN,0);
	return NULL;
}

static void receive_interrupt(int receiver,struct kvm_run*run,vgic_sender*request,unsigned expected){
	point(receiver,vgic_guest_wait);
	pthread_t thread;
	if(!check(!pthread_create(&thread,NULL,send_interrupt,request),"start concurrent VGIC source"))return;
	bool received=exit_at(receiver,run,8);
	check(!pthread_join(thread,NULL)&&!request->result,"source completes while another vCPU is blocked in KVM_RUN");
	check(request->busy_result<0&&request->busy_error==EBUSY,"migration attributes reject an active KVM_RUN");
	if(!received)return;
	check(result_value(run)==expected,"real guest IAR acknowledges the routed interrupt and source");
	if(request->kind==SOURCE_SPI){
		check(read_dist(request->device,0x304)&(1U<<8),"guest acknowledge sets architectural active state");
		check(!spi_level(request->vm,false),"deassert the routed SPI input");
	}
	finish_pending(receiver,run);
	if(exit_at(receiver,run,0x10))check(result_value(run)==0xcafe,"guest EOIR/DIR and ERET resume the interrupted code");
	finish_pending(receiver,run);
	if(request->kind==SOURCE_SPI)check(!(read_dist(request->device,0x304)&(1U<<8)),"EOIR and DIR clear active state");
}

static int create_controller(int vm,unsigned type){
	struct kvm_create_device request={.type=type};
	if(!check(!ioctl(vm,KVM_CREATE_DEVICE,&request),"create a real KVM VGIC device"))return -1;
	check(fcntl(request.fd,F_GETFD)&FD_CLOEXEC,"VGIC file description starts close-on-exec");
	return request.fd;
}

static void model_tests(int device,unsigned model){
	int vm=-1,gic=-1,cpus[2]={-1,-1};
	struct kvm_run*runs[2]={MAP_FAILED,MAP_FAILED};
	void*ram=MAP_FAILED;
	vm=ioctl(device,KVM_CREATE_VM,0);
	if(!check(vm>=0,"create independent VGIC VM"))return;
	unsigned type=model==3?KVM_DEV_TYPE_ARM_VGIC_V3:KVM_DEV_TYPE_ARM_VGIC_V2;
	struct kvm_create_device probe={.type=type,.fd=UINT32_MAX,.flags=KVM_CREATE_DEVICE_TEST};
	int supported=ioctl(vm,KVM_CREATE_DEVICE,&probe);
	if(model==3&&supported<0&&errno==ENODEV){
		puts("KVM_VGIC_V3_SKIP: CPU system-register traps are absent on this profile");
		goto done;
	}
	if(!check(!supported&&probe.fd==UINT32_MAX,"device test probes support without allocating a descriptor"))goto done;
	check(ioctl(vm,KVM_CREATE_DEVICE,(void*)1)<0&&errno==EFAULT,"bad create-device pointer is EFAULT");
	probe.flags=2;
	check(ioctl(vm,KVM_CREATE_DEVICE,&probe)<0&&errno==EINVAL,"reject unknown device creation flags");
	ram=mmap(NULL,2*TEST_PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(!check(ram!=MAP_FAILED&&vgic_guest_end-vgic_guest_start<=TEST_PAGE,"allocate complete driver/vector fixture RAM"))goto done;
	memcpy(ram,vgic_guest_start,vgic_guest_end-vgic_guest_start);
	struct kvm_userspace_memory_region memory={.slot=0,.guest_phys_addr=TEST_RAM,.memory_size=2*TEST_PAGE,.userspace_addr=(uintptr_t)ram};
	if(!check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&memory),"register VGIC driver RAM"))goto done;
	if(model==2&&(gic=create_controller(vm,type))<0)goto done;
	for(unsigned id=0;id<2;id++){
		cpus[id]=ioctl(vm,KVM_CREATE_VCPU,id);
		if(!check(cpus[id]>=0,"create VGIC vCPU"))goto done;
		struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8};
		if(!check(!ioctl(cpus[id],KVM_ARM_VCPU_INIT,&init),"initialize VGIC vCPU"))goto done;
		runs[id]=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,cpus[id],0);
		if(!check(runs[id]!=MAP_FAILED,"map VGIC vCPU run page"))goto done;
	}
	if(model==3&&(gic=create_controller(vm,type))<0)goto done;
	check(ioctl(gic,KVM_GET_DEVICE_ATTR,(void*)1)<0&&errno==EFAULT,"bad device-attribute pointer is EFAULT");
	struct kvm_device_attr bad={.flags=1,.group=KVM_DEV_ARM_VGIC_GRP_NR_IRQS};
	check(ioctl(gic,KVM_GET_DEVICE_ATTR,&bad)<0&&errno==EINVAL,"reject unknown device-attribute flags");
	bad.flags=0;
	bad.group=99;
	check(ioctl(gic,KVM_HAS_DEVICE_ATTR,&bad)<0&&errno==ENXIO,"unsupported device groups stay unsupported");
	pid_t child=fork();
	check(child>=0,"fork an inherited VGIC descriptor");
	if(!child){
		uint32_t value=0;
		_exit(attr(gic,KVM_GET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_NR_IRQS,0,&value)<0&&errno==EIO?0:3);
	}
	if(child>0){
		int status=0;
		check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),"device descriptors enforce their creating MM");
	}
	probe.flags=0;
	check(ioctl(vm,KVM_CREATE_DEVICE,&probe)<0&&errno==EEXIST,"a VM cannot contain a second interrupt controller");
	check(ioctl(vm,KVM_CREATE_IRQCHIP,0)<0&&errno==EEXIST,"legacy creation also rejects a second controller");
	uint64_t peer_mpidr=model==3?UINT64_C(0x80000103):UINT64_C(0x80000001);
	check(set_reg(cpus[1],MPIDR_REG,0x80000000)<0&&errno==EINVAL,"reject duplicate MPIDR affinities");
	check(!set_reg(cpus[1],MPIDR_REG,peer_mpidr)&&get_reg(cpus[1],MPIDR_REG)==peer_mpidr,"configure MPIDR through Linux one-reg");
	uint32_t count=0;
	check(!attr(gic,KVM_GET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_NR_IRQS,0,&count)&&count==64,"default VGIC IRQ count");
	count=96;
	check(!attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_NR_IRQS,0,&count),"configure VGIC IRQ capacity");
	check(attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_NR_IRQS,0,&count)<0&&errno==EBUSY,"IRQ capacity is configured once");
	unsigned dist_type=model==3?KVM_VGIC_V3_ADDR_TYPE_DIST:KVM_VGIC_V2_ADDR_TYPE_DIST;
	uint64_t base=TEST_RAM;
	check(attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_ADDR,dist_type,&base)<0&&errno==EINVAL,"device windows cannot overlap RAM slots");
	base=VDIST+1;
	check(attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_ADDR,dist_type,&base)<0&&errno==EINVAL,"device base alignment is enforced");
	base=UINT64_C(1)<<40;
	check(attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_ADDR,dist_type,&base)<0&&errno==E2BIG,"device addresses respect VM IPA width");
	base=VDIST;
	check(!attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_ADDR,dist_type,&base),"configure distributor address");
	base=model==3?(UINT64_C(2)<<52)|VREDIST:VCPU;
	unsigned other_type=model==3?KVM_VGIC_V3_ADDR_TYPE_REDIST_REGION:KVM_VGIC_V2_ADDR_TYPE_CPU;
	check(!attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_ADDR,other_type,&base),"configure CPU interface or redistributor region");
	uint32_t timer_irq=28;
	check(!attr(cpus[0],KVM_SET_DEVICE_ATTR,KVM_ARM_VCPU_TIMER_CTRL,KVM_ARM_VCPU_TIMER_IRQ_VTIMER,&timer_irq),"configure a non-default virtual timer PPI");
	check(
		!attr(cpus[1],KVM_GET_DEVICE_ATTR,KVM_ARM_VCPU_TIMER_CTRL,KVM_ARM_VCPU_TIMER_IRQ_VTIMER,&timer_irq)&&timer_irq==28,
		"timer IRQ selection is shared across vCPUs"
	);
	check(!attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_CTRL,KVM_DEV_ARM_VGIC_CTRL_INIT,NULL),"initialize fully configured controller");
	check(ioctl(vm,KVM_CREATE_VCPU,2)<0&&errno==EBUSY,"controller initialization freezes CPU topology");
	check(set_reg(cpus[1],MPIDR_REG,peer_mpidr)<0&&errno==EBUSY,"initialized redistributor affinities are immutable");
	struct kvm_irq_level cpu_input={.irq=KVM_ARM_IRQ_CPU_IRQ,.level=1};
	check(ioctl(vm,KVM_IRQ_LINE,&cpu_input)<0&&errno==ENXIO,"kernel VGIC rejects direct CPU-line injection");
	cpu_input.irq=(KVM_ARM_IRQ_TYPE_PPI<<24)|28;
	check(ioctl(vm,KVM_IRQ_LINE,&cpu_input)<0&&errno==EINVAL,"userspace cannot override the in-kernel timer input");
	cpu_input.irq=(KVM_ARM_IRQ_TYPE_PPI<<24)|29;
	check(!ioctl(vm,KVM_IRQ_LINE,&cpu_input),"userspace can inject an ordinary PPI");
	cpu_input.level=0;
	check(!ioctl(vm,KVM_IRQ_LINE,&cpu_input),"ordinary PPI deassertion succeeds");
	if(!configure(cpus[0],runs[0],model,0,UINT64_C(0x80000000))||!configure(cpus[1],runs[1],model,1,peer_mpidr))goto done;
	if(model==3){
		uint64_t control=0;
		check(!attr(gic,KVM_GET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_CPU_SYSREGS,GIC_SYS(12,4),&control),"read virtual CPU control state");
		control|=2;
		check(!attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_CPU_SYSREGS,GIC_SYS(12,4),&control),"select split priority drop and deactivation");
	}else{
		uint32_t control=0x201;
		check(!attr(gic,KVM_SET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_CPU_REGS,0,&control),"select GICv2 EOImode1");
	}
	vgic_sender sender={.vm=vm,.device=gic,.kind=SOURCE_SPI};
	receive_interrupt(cpus[0],runs[0],&sender,40);
	if(model==3){
		write_dist(gic,0x6140,0x103);
		write_dist(gic,0x6144,0);
	}else write_dist(gic,0x828,2);
	receive_interrupt(cpus[1],runs[1],&sender,40);
	point(cpus[0],vgic_guest_sgi);
	uint64_t sgi=model==3?(UINT64_C(5)<<24)|(UINT64_C(1)<<16)|(1U<<3):(1U<<17)|5;
	check(!set_reg(cpus[0],REG64(regs.regs[7]),sgi),"set a guest SGI target list");
	sender.kind=SOURCE_SGI;
	sender.cpu=cpus[0];
	receive_interrupt(cpus[1],runs[1],&sender,5);
	check(runs[0]->exit_reason==KVM_EXIT_MMIO&&runs[0]->mmio.phys_addr==TEST_MMIO+0x20,"source vCPU completes real SGI generation");
	finish_pending(cpus[0],runs[0]);
	for(unsigned timer=1;timer<=2;timer++){
		point(cpus[0],vgic_guest_timer);
		check(!set_reg(cpus[0],REG64(regs.regs[22]),timer),"select architected guest timer");
		if(exit_at(cpus[0],runs[0],8))check(result_value(runs[0])==(timer==1?28:30),"timer output is routed to its kernel VGIC PPI");
		finish_pending(cpus[0],runs[0]);
		if(exit_at(cpus[0],runs[0],0x10))check(result_value(runs[0])==0xcafe,"timer IRQ acknowledges, clears and returns without VMM forwarding");
		finish_pending(cpus[0],runs[0]);
	}
	close(vm);
	vm=-1;
	for(unsigned id=0;id<2;id++)close(cpus[id]),cpus[id]=-1;
	base=0;
	check(!attr(gic,KVM_GET_DEVICE_ATTR,KVM_DEV_ARM_VGIC_GRP_ADDR,dist_type,&base)&&base==VDIST,"device FD retains the VM after VM and vCPU FDs close");
done:
	for(unsigned id=0;id<2;id++){
		if(runs[id]!=MAP_FAILED)munmap(runs[id],TEST_PAGE);
		if(cpus[id]>=0)close(cpus[id]);
	}
	if(gic>=0)close(gic);
	if(vm>=0)close(vm);
	if(ram!=MAP_FAILED)munmap(ram,2*TEST_PAGE);
}

void kvm_vgic_tests(int device){
	check(ioctl(device,KVM_CHECK_EXTENSION,KVM_CAP_DEVICE_CTRL)==1,"advertise implemented device-control API");
	model_tests(device,2);
	model_tests(device,3);
}
