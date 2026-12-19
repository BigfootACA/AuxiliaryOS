/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/hyp.h>
#include<arch/arm64/hyp-space.h>
#include<arch/arm64/platform.h>
#include<boot-fdt.h>
#include<kernel/core/irq.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<errno.h>
#include<string.h>

extern char hyp_stacks[];
extern int hyp_vhe_scoped(const hyp_call_data*data,void*stack,uint64_t physical);

#ifdef CONFIG_SELFTEST
extern uint64_t fdt_phy_size;

#define FDT_MAGIC 0xd00dfeedU
#define FDT_BEGIN_NODE 1U
#define FDT_END_NODE 2U
#define FDT_PROP 3U
#define FDT_NOP 4U
#define FDT_END 9U
#define FDT_HEADER_V16 36U
#define FDT_HEADER_V17 40U

static bool early_equal(const volatile char*text,const char*expected,unsigned size){
	for(unsigned i=0;i<size;i++)if(text[i]!=expected[i])return false;
	return true;
}

static uint32_t early_be32(const volatile uint8_t*data){
	return (uint32_t)data[0]<<24|(uint32_t)data[1]<<16|
		(uint32_t)data[2]<<8|data[3];
}

static bool early_fits(uint64_t start,uint64_t limit,uint64_t size){
	return start<=limit&&size<=limit-start;
}

static bool early_nul_length(const volatile char*text,uint32_t limit,uint32_t*length){
	for(uint32_t i=0;i<limit;i++)if(!text[i]){
		*length=i;
		return true;
	}
	return false;
}

static bool early_disables_vhe(const volatile char*args,uint32_t size){
	for(uint32_t i=0;i+22<=size;i++){
		if(i&&args[i-1]!=' ')continue;
		if(!early_equal(args+i,"virt_test_engine=nvhe",21))continue;
		if(!args[i+21]||args[i+21]==' ')return true;
	}
	return false;
}

bool arm64_vhe_fdt_disabled(const volatile uint8_t*fdt,uint64_t trusted_size){
	uint64_t base,limit,struct_start,struct_end,strings_start,strings_end;
	uint32_t total,offset,strings,string_size,struct_size,version;
	uint32_t compat,header_size,mem_rsvmap;
	int depth=-1;
	bool chosen=false,disabled=false,ended=false,saw_root=false;

	/* This runs before the MMU, so no relocated function pointers. */
	if(!fdt||!trusted_size||((uintptr_t)fdt&7)||trusted_size<FDT_HEADER_V16)return true;
	base=(uintptr_t)fdt;
	if(!early_fits(base,UINTPTR_MAX,trusted_size))return true;
	limit=base+trusted_size;
	if(early_be32(fdt)!=FDT_MAGIC)return true;
	total=early_be32(fdt+4);
	if(total<FDT_HEADER_V16||total>trusted_size||total>BOOT_FDT_MAX_SIZE)return true;
	offset=early_be32(fdt+8);
	strings=early_be32(fdt+12);
	mem_rsvmap=early_be32(fdt+16);
	version=early_be32(fdt+20);
	compat=early_be32(fdt+24);
	string_size=early_be32(fdt+32);
	header_size=version>=17?FDT_HEADER_V17:FDT_HEADER_V16;
	if(total<header_size||version<16||compat>17||compat>version)return true;
	if(mem_rsvmap<header_size||mem_rsvmap>total||total-mem_rsvmap<16)return true;
	if(version>=17)struct_size=early_be32(fdt+36);
	else if(strings>=offset)struct_size=strings-offset;
	else return true;
	if(offset<header_size||offset>total||struct_size<4||(struct_size&3)||
		struct_size>total-offset||strings<header_size||strings>total||
		string_size>total-strings)return true;
	struct_start=base+offset;
	struct_end=struct_start+struct_size;
	strings_start=base+strings;
	strings_end=strings_start+string_size;
	if(struct_end>limit||strings_end>limit)return true;
	if(struct_end>strings_start&&strings_end>struct_start)return true;
	while(struct_start<struct_end){
		uint64_t at=struct_start;
		uint32_t tag,size,padding;

		if(struct_end-at<4)return true;
		tag=early_be32((const void*)(uintptr_t)at);
		struct_start+=4;
		if(tag==FDT_NOP)continue;
		if(tag==FDT_BEGIN_NODE){
			const volatile char*name;
			uint32_t remaining=struct_end-struct_start;

			if(!remaining)return true;
			name=(const void*)(uintptr_t)struct_start;
			if(!early_nul_length(name,remaining,&size))return true;
			size++;
			padding=(4-(size&3))&3;
			if(size>remaining||padding>remaining-size)return true;
			struct_start+=size+padding;
			if(depth==-1){
				if(saw_root)return true;
				saw_root=true;
			}
			depth++;
			if(depth==1)chosen=size==7&&early_equal(name,"chosen",7);
		}else if(tag==FDT_END_NODE){
			if(depth<0)return true;
			if(depth--==1)chosen=false;
		}else if(tag==FDT_PROP){
			const volatile char*name,*args;
			uint32_t nameoff,name_length,args_length;
			uint32_t remaining=struct_end-struct_start;

			if(depth<0||remaining<8)return true;
			size=early_be32((const void*)(uintptr_t)struct_start);
			nameoff=early_be32((const void*)(uintptr_t)(struct_start+4));
			struct_start+=8;
			remaining-=8;
			if(nameoff>=string_size)return true;
			name=(const void*)(uintptr_t)(strings_start+nameoff);
			if(!early_nul_length(name,string_size-nameoff,&name_length))return true;
			name_length++;
			padding=(4-(size&3))&3;
			if(size>remaining||padding>remaining-size)return true;
			if(chosen&&depth==1&&name_length==9&&early_equal(name,"bootargs",9)){
				args=(const void*)(uintptr_t)struct_start;
				if(!early_nul_length(args,size,&args_length))return true;
				if(early_disables_vhe(args,args_length+1))disabled=true;
			}
			struct_start+=size+padding;
		}else if(tag==FDT_END){
			if(depth!=-1||!saw_root||struct_start!=struct_end)return true;
			ended=true;
			break;
		}else{
			return true;
		}
	}
	return !ended||!saw_root||disabled;
}

bool arm64_vhe_test_disabled(void){
	return arm64_vhe_fdt_disabled((const void*)fdt_phy_address,fdt_phy_size);
}
#endif

hyp_call_data*arm64_vhe_hyp_call(hyp_call_data*data){
	if(!arm64_host_is_vhe()||!hyp_cpu_is_available())EPRET(ENOTSUP);
	uintn_t flags=irq_save();
	memzero(&data->res,sizeof(data->res));
	switch(data->req.id){
		case HYP_CALL_NOP:break;
		case HYP_CALL_INFO:{
			uint64_t hcr,sctlr,pfr;
			__asm__ volatile("mrs %0,hcr_el2; mrs %1,sctlr_el2; mrs %2,id_aa64pfr0_el1"
				:"=r"(hcr),"=r"(sctlr),"=r"(pfr));
			data->res.arg0=HYP_ABI_VERSION;
			data->res.arg1=(HYP_FEATURES&((1U<<11)-1)&~HYP_FEATURE_JUMP)|HYP_FEATURE_FIXUPS|HYP_FEATURE_NATIVE_POU;
			if((pfr>>24)&15){
				uint64_t sre;
				__asm__ volatile("mrs %0,ICC_SRE_EL2":"=r"(sre));
				if(sre&1)data->res.arg1|=HYP_FEATURE_GIC_TRAPS;
			}
			data->res.arg2=hcr;
			data->res.arg3=sctlr;
			break;
		}
		case HYP_CALL_TIMER_ACK:
			__asm__ volatile("msr cnthp_ctl_el2,xzr; isb":::"memory");
			break;
		case HYP_CALL_TLBI_ALL:{
			uint64_t hcr;
			__asm__ volatile("mrs %0,hcr_el2":"=r"(hcr));
			uint64_t guest_hcr=hcr&~(UINT64_C(1)<<27);
			__asm__ volatile(
				"msr hcr_el2,%0; isb; dsb ishst; tlbi alle2is; tlbi vmalls12e1is;"
				"dsb ish; isb; msr hcr_el2,%1; isb"
				::"r"(guest_hcr),"r"(hcr):"memory");
			break;
		}
		case HYP_CALL_TLBI_VMID:{
			uint64_t id=data->req.arg[0],root,hcr;
			if(!id||id>255){data->res.error=EINVAL;break;}
			__asm__ volatile("mrs %0,vttbr_el2; mrs %1,hcr_el2":"=r"(root),"=r"(hcr));
			uint64_t guest_hcr=hcr&~(UINT64_C(1)<<27),vmid=id<<48;
			__asm__ volatile(
				"msr hcr_el2,%0; isb; msr vttbr_el2,%1; isb; dsb ishst;"
				"tlbi vmalls12e1is; dsb ish; isb; msr vttbr_el2,%2; msr hcr_el2,%3; isb"
				::"r"(guest_hcr),"r"(vmid),"r"(root),"r"(hcr):"memory");
			break;
		}
		case HYP_CALL_SCOPED:{
			cpu*c=cpu_get_current();
			if (!c || c->index >= CPU_MAX_COUNT) {
				data->res.error = ENOTSUP;
				break;
			}
			void*stack=hyp_stacks+(c->index+1)*PAGE_SIZE;
			uint64_t physical=mm_virt_to_phys((uintn_t)stack-1)+1;
			data->res.error=hyp_vhe_scoped(data,stack,physical);
			break;
		}
		case HYP_CALL_STAGE2_AT:{
			irq_restore(flags);
			arm64_hyp_space*space=arm64_hyp_space_create(NULL);
			if(!space)data->res.error=errno?:ENOMEM;
			else{
				int result=arm64_hyp_space_call(space,data);
				if(result)data->res.error=result;
				arm64_hyp_space_unref(space);
			}
			return data;
		}
		case HYP_CALL_GUARDED_READ:
		case HYP_CALL_VCPU_RUN:
			data->res.error=EPERM;
			break;
		default:
			data->res.error=data->req.id<HYP_CALL_LAST?ENOTSUP:ENOSYS;
			break;
	}
	irq_restore(flags);
	return data;
}
