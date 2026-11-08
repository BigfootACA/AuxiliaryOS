/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <kernel/task/task.h>
#include <kernel/soc/cpu.h>
#include "armv7-pmu.h"

#if defined(__clang__)
#define ARMV7_CP10_INSN(_insn) \
	".arch armv6\n\t" _insn "\n\t.cpu cortex-a7\n\t.fpu vfpv4"
#else
#define ARMV7_CP10_INSN(_insn) _insn
#endif

#define KRAIT_PMRESR0_GROUP0     0xcc
#define KRAIT_PMRESR1_GROUP0     0xd0
#define KRAIT_PMRESR2_GROUP0     0xd4
#define KRAIT_VPMRESR0_GROUP0    0xd8
#define SCORPION_LPM0_GROUP0     0x4c
#define SCORPION_LPM1_GROUP0     0x50
#define SCORPION_LPM2_GROUP0     0x54
#define SCORPION_L2LPM_GROUP0    0x58
#define SCORPION_VLPM_GROUP0     0x5c
#define ARMV7_VENDOR_REGION(_c)  (((_c)>>12)&0xf)
#define ARMV7_VENDOR_GROUP(_c)   ((_c)&0xf)
#define ARMV7_VENDOR_CODE(_c)    (((_c)>>4)&0xff)
#define ARMV7_PMRESR_ENABLE      BIT(31)
#define ARMV7_FPEXC_ENABLE       BIT(30)

static uint32_t armv7_vendor_groups[PAGE_SIZE/sizeof(cpu*)];

bool armv7_vendor_special(uint32_t config){
	return (config&ARMV7_VENDOR_TYPE_MASK)!=0;
}

static bool armv7_vendor_vfp(uint32_t config){
	return (config&ARMV7_VENDOR_VFP_EVENT)!=0;
}

static uint32_t armv7_krait_selector(unsigned region){
	static const uint32_t selectors[]={KRAIT_PMRESR0_GROUP0,KRAIT_PMRESR1_GROUP0,KRAIT_PMRESR2_GROUP0};
	return selectors[region];
}

static uint32_t armv7_scorpion_selector(unsigned region){
	static const uint32_t selectors[]={SCORPION_LPM0_GROUP0,SCORPION_LPM1_GROUP0,SCORPION_LPM2_GROUP0,SCORPION_L2LPM_GROUP0};
	return selectors[region];
}

static unsigned armv7_vendor_group_bit(uint32_t config){
	unsigned group=ARMV7_VENDOR_GROUP(config);
	unsigned selector;
	if(armv7_model==ARMV7_PMU_KRAIT){
		selector=armv7_vendor_vfp(config)?KRAIT_VPMRESR0_GROUP0:armv7_krait_selector(ARMV7_VENDOR_REGION(config));
		return selector-KRAIT_PMRESR0_GROUP0+group;
	}
	selector=armv7_vendor_vfp(config)?SCORPION_VLPM_GROUP0:armv7_scorpion_selector(ARMV7_VENDOR_REGION(config));
	return selector-SCORPION_LPM0_GROUP0+group;
}

int armv7_vendor_validate(uint32_t config){
	unsigned region,group,code;
	if(!armv7_vendor_special(config))return 0;
	region=ARMV7_VENDOR_REGION(config);
	group=ARMV7_VENDOR_GROUP(config);
	code=ARMV7_VENDOR_CODE(config);
	if(group>3)return EINVAL;
	if(armv7_model==ARMV7_PMU_KRAIT){
		if(region>2)return EINVAL;
		if(armv7_vendor_vfp(config)&&(code&0xe0))return EINVAL;
		return 0;
	}
	if(armv7_model==ARMV7_PMU_SCORPION||armv7_model==ARMV7_PMU_SCORPION_MP)return region>3?EINVAL:0;
	return EINVAL;
}

int armv7_vendor_reserve(uint32_t config,unsigned cpu_index){
	unsigned bit;
	int r;
	if(!armv7_vendor_special(config))return 0;
	if((r=armv7_vendor_validate(config))!=0)return r;
	if(cpu_index>=ARRAYLEN(armv7_vendor_groups))return ENODEV;
	bit=armv7_vendor_group_bit(config);
	if(armv7_vendor_groups[cpu_index]&BIT(bit))return EBUSY;
	armv7_vendor_groups[cpu_index]|=BIT(bit);
	return 0;
}

void armv7_vendor_release(uint32_t config,unsigned cpu_index){
	if(!armv7_vendor_special(config)||cpu_index>=ARRAYLEN(armv7_vendor_groups))return;
	armv7_vendor_groups[cpu_index]&=~BIT(armv7_vendor_group_bit(config));
}

static uint32_t armv7_read_cpacr(void){
	uint32_t value;
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 2":"=r"(value));
	return value;
}

static void armv7_write_cpacr(uint32_t value){
	__asm__ volatile("mcr p15, 0, %0, c1, c0, 2\nisb"::"r"(value):"memory");
}

static uint32_t armv7_read_fpexc(void){
	uint32_t value;
	__asm__ volatile(ARMV7_CP10_INSN("mrc p10, 7, %0, c8, c0, 0"):"=r"(value));
	return value;
}

static void armv7_write_fpexc(uint32_t value){
	__asm__ volatile(ARMV7_CP10_INSN("mcr p10, 7, %0, c8, c0, 0") "\n\tisb"::"r"(value):"memory");
}

static void armv7_venum_prepare(uint32_t*cpacr,uint32_t*fpexc){
	*cpacr=armv7_read_cpacr();
	armv7_write_cpacr(*cpacr|(3U<<20)|(3U<<22));
	*fpexc=armv7_read_fpexc();
	armv7_write_fpexc(*fpexc|ARMV7_FPEXC_ENABLE);
}

static void armv7_venum_restore(uint32_t cpacr,uint32_t fpexc){
	armv7_write_fpexc(fpexc);
	armv7_write_cpacr(cpacr);
}

static uint32_t armv7_read_venum(void){
	uint32_t value;
	__asm__ volatile(ARMV7_CP10_INSN("mrc p10, 7, %0, c11, c0, 0"):"=r"(value));
	return value;
}

static void armv7_write_venum(uint32_t value){
	__asm__ volatile(ARMV7_CP10_INSN("mcr p10, 7, %0, c11, c0, 0")::"r"(value):"memory");
}

static uint32_t armv7_read_krait(unsigned region){
	uint32_t value=0;
	switch(region){
		case 0:__asm__ volatile("mrc p15, 1, %0, c9, c15, 0":"=r"(value));break;
		case 1:__asm__ volatile("mrc p15, 1, %0, c9, c15, 1":"=r"(value));break;
		case 2:__asm__ volatile("mrc p15, 1, %0, c9, c15, 2":"=r"(value));break;
		default:break;
	}
	return value;
}

static void armv7_write_krait(unsigned region,uint32_t value){
	switch(region){
		case 0:__asm__ volatile("mcr p15, 1, %0, c9, c15, 0"::"r"(value):"memory");break;
		case 1:__asm__ volatile("mcr p15, 1, %0, c9, c15, 1"::"r"(value):"memory");break;
		case 2:__asm__ volatile("mcr p15, 1, %0, c9, c15, 2"::"r"(value):"memory");break;
		default:break;
	}
}

static uint32_t armv7_read_scorpion(unsigned region){
	uint32_t value=0;
	switch(region){
		case 0:__asm__ volatile("mrc p15, 0, %0, c15, c0, 0":"=r"(value));break;
		case 1:__asm__ volatile("mrc p15, 1, %0, c15, c0, 0":"=r"(value));break;
		case 2:__asm__ volatile("mrc p15, 2, %0, c15, c0, 0":"=r"(value));break;
		case 3:__asm__ volatile("mrc p15, 3, %0, c15, c2, 0":"=r"(value));break;
		default:break;
	}
	return value;
}

static void armv7_write_scorpion(unsigned region,uint32_t value){
	switch(region){
		case 0:__asm__ volatile("mcr p15, 0, %0, c15, c0, 0"::"r"(value):"memory");break;
		case 1:__asm__ volatile("mcr p15, 1, %0, c15, c0, 0"::"r"(value):"memory");break;
		case 2:__asm__ volatile("mcr p15, 2, %0, c15, c0, 0"::"r"(value):"memory");break;
		case 3:__asm__ volatile("mcr p15, 3, %0, c15, c2, 0"::"r"(value):"memory");break;
		default:break;
	}
}

static uint32_t armv7_clear_group(uint32_t value,unsigned group){
	value&=~(0xffU<<(group*8));
	if(value&~ARMV7_PMRESR_ENABLE)return value|ARMV7_PMRESR_ENABLE;
	return 0;
}

void armv7_vendor_configure(unsigned index,uint32_t config){
	uint32_t value,mask,cpacr=0,fpexc=0;
	unsigned region=ARMV7_VENDOR_REGION(config);
	unsigned group=ARMV7_VENDOR_GROUP(config);
	unsigned shift=group*8;
	bool vfp=armv7_vendor_vfp(config);
	if(!armv7_vendor_special(config))return;
	if(armv7_model==ARMV7_PMU_KRAIT)value=vfp?KRAIT_VPMRESR0_GROUP0:armv7_krait_selector(region);
	else value=vfp?SCORPION_VLPM_GROUP0:armv7_scorpion_selector(region);
	armv7_write_type(index,value+group+(config&(ARMV7_EXCLUDE_USER|ARMV7_EXCLUDE_PL1)));
	if(armv7_model!=ARMV7_PMU_KRAIT)__asm__ volatile("mcr p15, 0, %0, c9, c15, 0"::"r"(0):"memory");
	mask=0xffU<<shift;
	if(vfp){
		armv7_venum_prepare(&cpacr,&fpexc);
		value=armv7_read_venum();
	}else value=armv7_model==ARMV7_PMU_KRAIT?armv7_read_krait(region):armv7_read_scorpion(region);
	value=(value&~mask)|(ARMV7_VENDOR_CODE(config)<<shift)|ARMV7_PMRESR_ENABLE;
	if(vfp){
		armv7_write_venum(value);
		armv7_venum_restore(cpacr,fpexc);
	}else if(armv7_model==ARMV7_PMU_KRAIT)armv7_write_krait(region,value);
	else armv7_write_scorpion(region,value);
}

void armv7_vendor_clear(uint32_t config){
	uint32_t value,cpacr=0,fpexc=0;
	unsigned region=ARMV7_VENDOR_REGION(config);
	unsigned group=ARMV7_VENDOR_GROUP(config);
	bool vfp=armv7_vendor_vfp(config);
	if(!armv7_vendor_special(config))return;
	if(vfp){
		armv7_venum_prepare(&cpacr,&fpexc);
		value=armv7_read_venum();
	}else value=armv7_model==ARMV7_PMU_KRAIT?armv7_read_krait(region):armv7_read_scorpion(region);
	value=armv7_clear_group(value,group);
	if(vfp){
		armv7_write_venum(value);
		armv7_venum_restore(cpacr,fpexc);
	}else if(armv7_model==ARMV7_PMU_KRAIT)armv7_write_krait(region,value);
	else armv7_write_scorpion(region,value);
}

void armv7_vendor_reset_hardware(void){
	uint32_t cpacr,fpexc;
	unsigned i;
	if(!armv7_vendor_model())return;
	if(armv7_model==ARMV7_PMU_KRAIT)for(i=0;i<3;i++)armv7_write_krait(i,0);
	else for(i=0;i<4;i++)armv7_write_scorpion(i,0);
	armv7_venum_prepare(&cpacr,&fpexc);
	armv7_write_venum(0);
	armv7_venum_restore(cpacr,fpexc);
	for(i=0;i<armv7_current_counters();i++){
		armv7_select_counter(i);
		__asm__ volatile("mcr p15, 0, %0, c9, c15, 0"::"r"(0):"memory");
	}
}

void armv7_vendor_reset_reservations(void){
	memzero(armv7_vendor_groups,sizeof(armv7_vendor_groups));
}
