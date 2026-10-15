/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"kvm-test.h"
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<unistd.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define TEST_ALIAS UINT64_C(0x30000000)
#define TEST_READONLY (TEST_RAM+0x30000)
#define CPU_CACHE_ID(_selector) (KVM_REG_ARM64|KVM_REG_SIZE_U32|KVM_REG_ARM_DEMUX|(_selector))

typedef enum cpu_test_register{
	CPU_MIDR=ARM64_SYS_REG(3,0,0,0,0),
	CPU_PFR0=ARM64_SYS_REG(3,0,0,4,0),
	CPU_ISAR0=ARM64_SYS_REG(3,0,0,6,0),
	CPU_SCTLR=ARM64_SYS_REG(3,0,1,0,0),
	CPU_TTBR0=ARM64_SYS_REG(3,0,2,0,0),
	CPU_TCR=ARM64_SYS_REG(3,0,2,0,2),
	CPU_MAIR=ARM64_SYS_REG(3,0,10,2,0),
	CPU_PAR=ARM64_SYS_REG(3,0,7,4,0),
	CPU_MDSCR=ARM64_SYS_REG(2,0,0,2,2),
	CPU_OSLSR=ARM64_SYS_REG(2,0,1,1,4),
}cpu_test_register;

extern char kvm_cpu_guest_start[],kvm_cpu_guest_end[],kvm_cpu_guest_ids[],kvm_cpu_guest_mmu[];
extern char kvm_cpu_guest_modify[],kvm_cpu_guest_modified[],kvm_cpu_guest_patch123[],kvm_cpu_guest_patch45[];

static const uint64_t observed_ids[]={
	CPU_MIDR,ARM64_SYS_REG(3,0,0,0,6),ARM64_SYS_REG(3,3,0,0,1),ARM64_SYS_REG(3,3,0,0,7),
	ARM64_SYS_REG(3,1,0,0,1),CPU_PFR0,ARM64_SYS_REG(3,0,0,4,1),ARM64_SYS_REG(3,0,0,5,0),
	CPU_ISAR0,ARM64_SYS_REG(3,0,0,6,1),ARM64_SYS_REG(3,0,0,7,0),
};

static void entry(int cpu,char*code){
	check(!set_reg(cpu,REG64(regs.pc),TEST_RAM+(code-kvm_cpu_guest_start)),"set CPU model fixture entry");
	check(!set_reg(cpu,REG64(regs.regs[9]),TEST_MMIO),"set CPU model result endpoint");
}

static void identity(int vm,int cpu,struct kvm_run*run,uint8_t*ram){
	uint64_t original=get_reg(cpu,CPU_ISAR0),identity=get_reg(cpu,CPU_MIDR);
	check(set_reg(cpu,CPU_ISAR0,original|(UINT64_C(15)<<4))<0&&errno==E2BIG,"one-reg cannot advertise unavailable instructions");
	check(set_reg(cpu,CPU_ISAR0,(original&~(UINT64_C(15)<<20))|(UINT64_C(1)<<20))<0&&errno==EINVAL,"one-reg rejects reserved Atomic encoding");
	check(!set_reg(cpu,CPU_ISAR0,0),"reduce optional instruction features before first run");
	check(!set_reg(cpu,CPU_MIDR,identity),"restore actual invariant CPU identity");
	check(set_reg(cpu,CPU_MIDR,identity^1)<0&&errno==EINVAL,"reject forged invariant CPU identity");
	struct kvm_reg_list count={0};
	if(!check(ioctl(cpu,KVM_GET_REG_LIST,&count)<0&&errno==E2BIG,"query CPU model register enumeration"))return;
	struct kvm_reg_list*list=malloc(sizeof(*list)+count.n*8);
	if(!check(list!=NULL,"allocate CPU model register enumeration"))return;
	list->n=count.n;
	if(!check(!ioctl(cpu,KVM_GET_REG_LIST,list),"enumerate real cache selectors"))goto done;
	unsigned tested=0;
	for(unsigned index=0;index<list->n;index++){
		uint64_t id=list->reg[index];
		if((id&KVM_REG_ARM_COPROC_MASK)!=KVM_REG_ARM_DEMUX)continue;
		uint64_t guarded=UINT64_C(0xdeadbeef00000000);
		struct kvm_one_reg request={.id=id,.addr=(uintptr_t)&guarded};
		if(!check(!ioctl(cpu,KVM_GET_ONE_REG,&request),"read32-bit demux cache register"))continue;
		check((guarded>>32)==0xdeadbeef,"cache GET_ONE_REG writes exactly four bytes");
		uint32_t geometry=(uint32_t)guarded;
		if(!tested){
			guarded=geometry^8;
			check(!ioctl(cpu,KVM_SET_ONE_REG,&request),"restore per-VM cache geometry before running");
			geometry=(uint32_t)guarded;
		}
		entry(cpu,kvm_cpu_guest_ids);
		check(!set_reg(cpu,REG64(regs.regs[0]),TEST_RAM+6*TEST_PAGE),"set CPU ID output buffer");
		check(!set_reg(cpu,REG64(regs.regs[3]),id&KVM_REG_ARM_DEMUX_VAL_MASK),"select the enumerated guest cache");
		if(!mmio(cpu,run,TEST_MMIO,8,true))goto done;
		uint64_t*observed=(void*)(ram+6*TEST_PAGE);
		for(unsigned field=0;field<sizeof(observed_ids)/sizeof(*observed_ids);field++)
			check(observed[field]==get_reg(cpu,observed_ids[field]),"actual EL1 ID reads agree with KVM one-reg");
		check(observed[11]==geometry,"actual EL1 CCSIDR honors its cache demux override");
		check(observed[12]==0x1000&&get_reg(cpu,CPU_MDSCR)==0x1000,"actual EL1 debug controls use owned vCPU state");
		check(observed[13]==10&&observed[14]==8&&get_reg(cpu,CPU_OSLSR)==8,"guest OS lock/unlock updates virtual OSLSR");
		check(!observed[15],"OS double-lock is RAZ/WI as on Linux KVM");
		check(!observed[6]&&!observed[7],"actual EL1 does not see unsupported optional state");
		finish_pending(cpu,run);
		tested++;
	}
	check(tested>0,"cache discovery exposes at least one real cache");
	check(!set_reg(cpu,CPU_MIDR,identity),"same-value invariant restore remains legal after execution");
	check(set_reg(cpu,CPU_PFR0,get_reg(cpu,CPU_PFR0)^(UINT64_C(1)<<24))<0&&errno==EBUSY,"CPU model changes are blocked after execution");
	check(set_reg(cpu,CPU_ISAR0,original?:16)<0&&errno==EBUSY,"feature changes cannot race later guest execution");
	uint32_t invalid=0;
	struct kvm_one_reg absent={.id=CPU_CACHE_ID(255),.addr=(uintptr_t)&invalid};
	check(ioctl(cpu,KVM_GET_ONE_REG,&absent)<0&&errno==ENOENT,"reject an unallocated cache selector");
	int other=ioctl(vm,KVM_CREATE_VCPU,1);
	if(check(other>=0,"create second CPU sharing the VM model")){
		struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8};
		check(!ioctl(other,KVM_ARM_VCPU_INIT,&init),"initialize second CPU model observer");
		check(!get_reg(other,CPU_ISAR0),"VM CPU model is shared across its vCPUs");
		check(!get_reg(other,CPU_MDSCR),"debug control state is private to each vCPU");
		check(set_reg(other,CPU_ISAR0,original?:16)<0&&errno==EBUSY,"a never-run vCPU cannot change an already-run VM model");
		close(other);
	}
done:
	free(list);
}

static uint64_t endpoint(struct kvm_run*run,bool big_endian){
	uint64_t value=0;
	memcpy(&value,run->mmio.data,sizeof(value));
	return big_endian?__builtin_bswap64(value):value;
}

static bool instruction_result(int cpu,struct kvm_run*run,char*code,uint64_t expected){
	entry(cpu,code);
	if(!mmio(cpu,run,TEST_MMIO,8,true))return false;
	check(endpoint(run,false)==expected,"guest executes the currently published instruction");
	finish_pending(cpu,run);
	return true;
}

static void instruction_sync(int cpu,struct kvm_run*run,uint8_t*ram){
	const uint64_t uncached=UINT64_C(0x30d00800),cached=uncached|(UINT64_C(1)<<12);
	check(!set_reg(cpu,CPU_SCTLR,uncached),"disable guest I-cache for in-guest code modification");
	if(!instruction_result(cpu,run,kvm_cpu_guest_modify,99))return;
	uint8_t*target=ram+(kvm_cpu_guest_modified-kvm_cpu_guest_start);
	memcpy(target,kvm_cpu_guest_patch123,4);
	if(!instruction_result(cpu,run,kvm_cpu_guest_modified,123))return;
	check(!set_reg(cpu,CPU_SCTLR,cached),"enable I-cache after uncached code writes");
	if(!instruction_result(cpu,run,kvm_cpu_guest_modified,123))return;
	check(!set_reg(cpu,CPU_SCTLR,uncached),"disable an already used I-cache");
	memcpy(target,kvm_cpu_guest_patch45,4);
	if(!instruction_result(cpu,run,kvm_cpu_guest_modified,45))return;
	check(!set_reg(cpu,CPU_SCTLR,cached),"reenable I-cache after replacing its previous instruction");
	if(!instruction_result(cpu,run,kvm_cpu_guest_modified,45))return;
	check(!set_reg(cpu,CPU_SCTLR,uncached),"restore uncached state before S1 regression");
}

static void translated_access(int vm,int cpu,struct kvm_run*run,uint8_t*ram,bool big_endian){
	uint64_t*root=(void*)(ram+TEST_PAGE),*middle=(void*)(ram+2*TEST_PAGE);
	uint64_t*identity=(void*)(ram+3*TEST_PAGE),*device=(void*)(ram+4*TEST_PAGE),*alias=(void*)(ram+5*TEST_PAGE);
	memset(root,0,5*TEST_PAGE);
	root[0]=(TEST_RAM+2*TEST_PAGE)|3;
	middle[128]=(TEST_RAM+3*TEST_PAGE)|3;
	middle[320]=(TEST_RAM+4*TEST_PAGE)|3;
	middle[384]=(TEST_RAM+5*TEST_PAGE)|3;
	for(unsigned index=0;index<16;index++)identity[index]=(TEST_RAM+index*TEST_PAGE)|0x703;
	device[0]=TEST_MMIO|0x707;
	alias[0]=TEST_READONLY|0x703;
	*(uint64_t*)(ram+14*TEST_PAGE)=big_endian?__builtin_bswap64(0x5678):0x5678;
	*(uint64_t*)(ram+15*TEST_PAGE)=big_endian?__builtin_bswap64(0x1234):0x1234;
	if(big_endian)for(unsigned index=0;index<5*TEST_PAGE/8;index++)root[index]=__builtin_bswap64(root[index]);
	struct kvm_userspace_memory_region readonly={
		.slot=1,
		.flags=KVM_MEM_READONLY,
		.guest_phys_addr=TEST_READONLY,
		.memory_size=TEST_PAGE,
		.userspace_addr=(uintptr_t)(ram+15*TEST_PAGE),
	};
	if(!check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&readonly),"create readonly GPA separate from its virtual alias"))return;
	entry(cpu,kvm_cpu_guest_mmu);
	check(!set_reg(cpu,REG64(regs.regs[0]),TEST_ALIAS),"set virtual alias target");
	check(!set_reg(cpu,REG64(regs.regs[1]),TEST_RAM+5*TEST_PAGE),"set live S1 leaf pointer");
	check(!set_reg(cpu,REG64(regs.regs[2]),(TEST_RAM+14*TEST_PAGE)|0x703),"set replacement S1 descriptor");
	check(!set_reg(cpu,REG64(regs.regs[4]),0xdead),"set denied store operand");
	check(!set_reg(cpu,CPU_PAR,0x12345000),"seed guest PAR before permission resolution");
	check(!set_reg(cpu,CPU_MAIR,0x4ff),"set guest normal and device attributes");
	check(!set_reg(cpu,CPU_TTBR0,TEST_RAM+TEST_PAGE),"set actual guest page table root");
	uint64_t tcr=32|(UINT64_C(1)<<23)|(UINT64_C(2)<<32)|0x3500;
	check(!set_reg(cpu,CPU_TCR,tcr),"enable32-bit low VA with4K inner-shareable WBWA walks");
	uint64_t sctlr=UINT64_C(0x30d01805)|(big_endian?UINT64_C(1)<<25:0);
	check(!set_reg(cpu,CPU_SCTLR,sctlr),"enable real guest MMU and caches");
	if(!mmio(cpu,run,TEST_MMIO,8,true))return;
	finish_pending(cpu,run);
	if(!mmio(cpu,run,TEST_READONLY,8,true))return;
	check(endpoint(run,big_endian)==0xdead,"MMU-on permission exit resolves the real readonly GPA");
	uint64_t backing=*(uint64_t*)(ram+15*TEST_PAGE);
	check((big_endian?__builtin_bswap64(backing):backing)==0x1234,"readonly GPA backing survives denied EL1 store");
	if(!mmio(cpu,run,TEST_MMIO+8,8,true))return;
	check(endpoint(run,big_endian)==0x1234,"readonly virtual alias remains readable");
	if(!mmio(cpu,run,TEST_MMIO+16,8,true))return;
	check(endpoint(run,big_endian)==0x12345000,"fault IPA resolution preserves actual guest PAR");
	if(!mmio(cpu,run,TEST_MMIO+24,8,true))return;
	check(endpoint(run,big_endian)==0x5678,"trapped EL1 TLBI invalidates the old S1 mapping");
	if(!mmio(cpu,run,TEST_MMIO+32,8,true))return;
	check(endpoint(run,big_endian)==0x12345000,"maintenance does not alter guest PAR");
	finish_pending(cpu,run);
}

void kvm_cpu_tests(int device){
	uint64_t baseline=0;
	for(unsigned endian=0;endian<2;endian++){
		int vm=-1,cpu=-1;
		uint8_t*ram=MAP_FAILED;
		struct kvm_run*run=MAP_FAILED;
		vm=ioctl(device,KVM_CREATE_VM,0);
		if(!check(vm>=0,"create isolated CPU/MMU test VM"))goto done;
		cpu=ioctl(vm,KVM_CREATE_VCPU,0);
		if(!check(cpu>=0,"create CPU/MMU test vCPU"))goto done;
		struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8};
		if(!check(!ioctl(cpu,KVM_ARM_VCPU_INIT,&init),"initialize CPU/MMU test vCPU"))goto done;
		ram=mmap(NULL,16*TEST_PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(!check(ram!=MAP_FAILED,"allocate CPU code, S1 tables and data"))goto done;
		if(!check(kvm_cpu_guest_end-kvm_cpu_guest_start<=TEST_PAGE,"CPU fixture fits its identity-mapped page"))goto done;
		memcpy(ram,kvm_cpu_guest_start,kvm_cpu_guest_end-kvm_cpu_guest_start);
		struct kvm_userspace_memory_region region={
			.guest_phys_addr=TEST_RAM,
			.memory_size=16*TEST_PAGE,
			.userspace_addr=(uintptr_t)ram,
		};
		if(!check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&region),"publish CPU/MMU test RAM"))goto done;
		run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,cpu,0);
		if(!check(run!=MAP_FAILED,"map CPU/MMU test run page"))goto done;
		uint64_t features=get_reg(cpu,CPU_ISAR0);
		if(endian)check(features==baseline,"feature reductions do not leak to another VM");
		else baseline=features;
		if(!endian){
			identity(vm,cpu,run,ram);
			instruction_sync(cpu,run,ram);
		}
		translated_access(vm,cpu,run,ram,!!endian);
done:
		if(run!=MAP_FAILED)munmap(run,TEST_PAGE);
		if(cpu>=0)close(cpu);
		if(vm>=0)close(vm);
		if(ram!=MAP_FAILED)munmap(ram,16*TEST_PAGE);
	}
}
