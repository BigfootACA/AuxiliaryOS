/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vgic-test"
#include<arch/arm64/virt-gic.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

#define DIST UINT64_C(0x08000000)
#define REDIST UINT64_C(0x080a0000)
#define CPU_BASE UINT64_C(0x08010000)
#define SYS(_crm,_op2) ARM_VGIC_SYSREG(3,0,12,_crm,_op2)

static unsigned passed,failed;
typedef struct outputs{
	bool irq[4];
	bool fiq[4];
}outputs;

static void check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
}

static int output(void*owner,unsigned id,bool irq,bool fiq){
	outputs*state=owner;
	if(id>=4)return EINVAL;
	state->irq[id]=irq;
	state->fiq[id]=fiq;
	return 0;
}

static uint64_t bus(arm_vgic*gic,unsigned cpu,uint64_t address,uint64_t value,unsigned width,bool write){
	check(!arm_vgic_mmio(gic,cpu,address,width,&value,write),"architectural register access succeeds");
	return value;
}

static uint64_t sys(arm_vgic*gic,unsigned cpu,uint16_t reg,uint64_t value,bool write){
	check(!arm_vgic_sysreg(gic,cpu,reg,&value,write,false),"CPU system register access succeeds");
	return value;
}

static void v3_enable(arm_vgic*gic,unsigned id,unsigned ordinal){
	uint64_t base=REDIST+ordinal*0x20000;
	bus(gic,id,base+0x14,0,4,true);
	bus(gic,id,base+0x10080,(1U<<5)|(1U<<27)|(1U<<30),4,true);
	bus(gic,id,base+0x10100,UINT32_MAX,4,true);
	sys(gic,id,ARM_VGIC_SYSREG(3,0,4,6,0),255,true);
	sys(gic,id,SYS(12,7),1,true);
}

static void v3_tests(void){
	outputs state={0};
	arm_vgic*gic=arm_vgic_create(ARM_VGIC_V3,40,output,&state);
	if(!gic){
		check(false,"create independent virtual GICv3");
		return;
	}
	check(arm_vgic_initialize(gic)==ENODEV,"initialization requires a vCPU");
	check(!arm_vgic_attach_cpu(gic,0,0x80000000)&&!arm_vgic_attach_cpu(gic,3,0x80000103),"attach arbitrary CPU affinities");
	check(arm_vgic_attach_cpu(gic,2,0x80000103)==EEXIST,"duplicate affinities cannot create ambiguous redistributors");
	check(arm_vgic_initialize(gic)==ENXIO,"initialization requires complete mappings");
	uint64_t address=DIST;
	check(!arm_vgic_region(gic,ARM_VGIC_DIST_REGION,&address,true),"configure GICv3 distributor");
	check(arm_vgic_region(gic,ARM_VGIC_DIST_REGION,&address,true)==EEXIST,"mapping addresses are configured once");
	address=REDIST;
	check(!arm_vgic_region(gic,ARM_VGIC_REDIST_REGION,&address,true),"configure contiguous redistributors");
	unsigned count=96;
	check(!arm_vgic_nr_irqs(gic,&count,true)&&arm_vgic_nr_irqs(gic,&count,true)==EBUSY,"IRQ count configuration is one-time");
	check(!arm_vgic_initialize(gic),"initialize complete GICv3");
	check(arm_vgic_attach_cpu(gic,1,1)==EBUSY,"CPU topology is immutable after initialization");
	v3_enable(gic,0,0);
	v3_enable(gic,3,1);
	bus(gic,0,DIST,0x53,4,true);
	bus(gic,0,DIST+0x84,UINT32_MAX,4,true);
	bus(gic,0,DIST+0x104,UINT32_MAX,4,true);
	bus(gic,0,DIST+0x428,0x80808080,4,true);
	check((bus(gic,0,REDIST+0x20008,0,8,false)>>32)==0x103,"redistributor affinity reflects MPIDR");
	check(bus(gic,0,REDIST+0x20008,0,8,false)&16,"last redistributor is marked");
	check(!arm_vgic_set_level(gic,0,40,true)&&state.irq[0],"SPI level asserts its routed CPU");
	check(bus(gic,0,DIST+0x204,0,4,false)&(1U<<8),"guest pending view includes the physical input level");
	uint32_t latch=UINT32_MAX;
	check(!arm_vgic_register(gic,0,ARM_VGIC_DISTRIBUTOR,0x204,&latch,false)&&!(latch&(1U<<8)),"migration pending view excludes an unlatched level");
	check(sys(gic,0,SYS(12,0),0,false)==40&&!state.irq[0],"IAR acknowledges and suppresses active SPI delivery");
	check(bus(gic,0,DIST+0x304,0,4,false)&(1U<<8),"acknowledged IRQ has active state");
	sys(gic,0,SYS(12,1),40,true);
	check(state.irq[0],"level-high IRQ becomes deliverable again after EOI");
	check(!arm_vgic_set_level(gic,0,40,false)&&!state.irq[0],"lowering the input clears an unlatched pending level");
	bus(gic,0,DIST+0xc08,2U<<18,4,true);
	arm_vgic_set_level(gic,0,41,true);
	arm_vgic_set_level(gic,0,41,false);
	check(state.irq[0]&&sys(gic,0,SYS(12,0),0,false)==41,"edge pending state survives deassertion");
	sys(gic,0,SYS(12,4),2,true);
	sys(gic,0,SYS(12,1),41,true);
	check(!state.irq[0]&&(bus(gic,0,DIST+0x304,0,4,false)&(1U<<9)),"EOImode1 drops priority without deactivating");
	sys(gic,0,SYS(11,1),41,true);
	check(!(bus(gic,0,DIST+0x304,0,4,false)&(1U<<9)),"DIR performs the separate deactivation");
	bus(gic,0,DIST+0x6140,0x103,8,true);
	arm_vgic_set_level(gic,0,40,true);
	check(!state.irq[0]&&state.irq[3],"IROUTER changes the destination affinity");
	check(sys(gic,3,SYS(12,0),0,false)==40,"routed CPU acknowledges its SPI");
	arm_vgic_set_level(gic,0,40,false);
	sys(gic,3,SYS(12,1),40,true);
	sys(gic,0,SYS(11,5),(UINT64_C(5)<<24)|(UINT64_C(1)<<16)|(1U<<3),true);
	check(state.irq[3]&&sys(gic,3,SYS(12,0),0,false)==5,"SGI1R targets the matching affinity");
	sys(gic,3,SYS(12,1),5,true);
	sys(gic,0,SYS(12,6),1,true);
	sys(gic,3,SYS(11,7),(UINT64_C(6)<<24)|1,true);
	check(state.fiq[0]&&sys(gic,0,SYS(8,0),0,false)==6,"Group0 SGI uses the FIQ presentation");
	sys(gic,0,SYS(8,1),6,true);
	uint32_t level=1U<<8;
	check(!arm_vgic_line_info(gic,0,32,&level,true),"restore raw SPI line levels independently");
	latch=1U<<8;
	arm_vgic_register(gic,0,ARM_VGIC_DISTRIBUTOR,0x204,&latch,true);
	level=0;
	arm_vgic_line_info(gic,0,32,&level,true);
	check(state.irq[3],"restored latch stays pending after the input is lowered");
	latch=0;
	arm_vgic_register(gic,0,ARM_VGIC_DISTRIBUTOR,0x204,&latch,true);
	check(!state.irq[3],"migration can clear the pending latch exactly");
	arm_vgic_destroy(gic);
}

static void v2_tests(void){
	outputs state={0};
	arm_vgic*gic=arm_vgic_create(ARM_VGIC_V2,32,output,&state);
	if(!gic){
		check(false,"create independent virtual GICv2");
		return;
	}
	check(!arm_vgic_attach_cpu(gic,0,0x80000000)&&!arm_vgic_attach_cpu(gic,1,0x80000001),"attach GICv2 CPU interfaces");
	check(arm_vgic_attach_cpu(gic,8,8)==EINVAL,"GICv2 routing is limited to eight interfaces");
	uint64_t address=DIST;
	arm_vgic_region(gic,ARM_VGIC_DIST_REGION,&address,true);
	address=CPU_BASE;
	arm_vgic_region(gic,ARM_VGIC_CPU_REGION,&address,true);
	check(!arm_vgic_initialize(gic),"initialize GICv2");
	check((bus(gic,0,CPU_BASE+0xfc,0,4,false)&0xff0fff)==0x02043b,"Linux recognizes the GICv2 CPU interface architecture");
	uint32_t identity=0;
	check(!arm_vgic_register(gic,0,ARM_VGIC_CPU_INTERFACE,0xfc,&identity,false)&&identity==0x04b2043b,"KVM migration retains its CPU product encoding");
	bus(gic,0,DIST,1,4,true);
	for(unsigned cpu=0;cpu<2;cpu++){
		bus(gic,cpu,CPU_BASE,1,4,true);
		bus(gic,cpu,CPU_BASE+4,255,4,true);
	}
	uint32_t pmr=0;
	check(!arm_vgic_register(gic,0,ARM_VGIC_CPU_INTERFACE,4,&pmr,false)&&pmr==31,"GICv2 migration PMR uses the historical low-five-bit format");
	bus(gic,0,DIST+0x104,2,4,true);
	bus(gic,0,DIST+0x821,2,1,true);
	arm_vgic_set_level(gic,0,33,true);
	check(!state.irq[0]&&state.irq[1],"GICv2 target byte selects CPU1");
	check(bus(gic,1,CPU_BASE+12,0,4,false)==33,"GICv2 IAR acknowledges the routed SPI");
	arm_vgic_set_level(gic,0,33,false);
	bus(gic,1,CPU_BASE+16,33,4,true);
	bus(gic,1,DIST+0xf00,(1U<<16)|5,4,true);
	check(state.irq[0]&&bus(gic,0,CPU_BASE+12,0,4,false)==(5U|(1U<<10)),"GICv2 SGI acknowledge preserves sender identity");
	bus(gic,0,CPU_BASE+16,5U|(1U<<10),4,true);
	check(!state.irq[0],"GICv2 SGI EOI deactivates the matching source");
	arm_vgic_destroy(gic);
}

static int vgic_selftest(void){
	passed=failed=0;
	v3_tests();
	v2_tests();
	log_info("Virtual GIC self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_vgic,"virt-vgic","virtual interrupt controller architecture",vgic_selftest,0);
