/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/hyp.h>
#include<arch/arm64/hyp-space.h>
#include<arch/arm64/platform.h>
#include<kernel/core/irq.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>

extern char hyp_stacks[];
extern int hyp_vhe_scoped(const hyp_call_data*data,void*stack,uint64_t physical);

#ifdef CONFIG_SELFTEST
extern uint64_t fdt_phy_address;

static bool early_equal(const volatile char*text,const char*expected,unsigned size){
	for(unsigned i=0;i<size;i++)if(text[i]!=expected[i])return false;
	return true;
}

bool arm64_vhe_test_disabled(void){
	const void*fdt=(void*)fdt_phy_address;
	if(!fdt||fdt_check_header(fdt))return false;
	int offset=0,next,depth=-1;
	bool chosen=false;
	for(;;offset=next){
		unsigned tag=fdt_next_tag(fdt,offset,&next);
		if(next<0||next<=offset)return false;
		if(tag==FDT_BEGIN_NODE){
			depth++;
			const char*name=fdt_offset_ptr(fdt,offset+4,7);
			if(depth==1)chosen=name&&early_equal(name,"chosen",7);
		}else if(tag==FDT_END_NODE){
			if(depth--==1)chosen=false;
		}else if(tag==FDT_END)return false;
		else if(tag==FDT_PROP&&chosen&&depth==1){
			const struct fdt_property*prop=fdt_offset_ptr(fdt,offset,sizeof(*prop));
			if(!prop)return false;
			unsigned name=fdt32_to_cpu(prop->nameoff),size=fdt32_to_cpu(prop->len);
			unsigned strings=fdt_size_dt_strings(fdt);
			if(name>strings||strings-name<9)continue;
			const char*names=(const char*)fdt+fdt_off_dt_strings(fdt)+name;
			if(!early_equal(names,"bootargs",9))continue;
			const volatile char*args=prop->data;
			for(unsigned i=0;i+22<=size;i++){
				if(i&&args[i-1]!=' ')continue;
				if(!early_equal(args+i,"virt_test_engine=nvhe",21))continue;
				if(!args[i+21]||args[i+21]==' ')return true;
			}
			return false;
		}
	}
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
			data->res.arg1=(HYP_FEATURES&((1U<<11)-1)&~HYP_FEATURE_JUMP)|HYP_FEATURE_FIXUPS;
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
			if(!c||c->index>=PAGE_SIZE/8){data->res.error=ENOTSUP;break;}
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
