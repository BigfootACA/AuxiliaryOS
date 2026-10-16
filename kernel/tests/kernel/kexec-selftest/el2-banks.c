/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"
#include"../../../kexec/arm64/handoff-private.h"
#include<reference/sctlr.h>

static bool unchanged(const kexec_arm64_handoff*handoff,const kexec_arm64_mmu*lower,const kexec_arm64_el2_registers*upper){
	return !memcmp(&handoff->mmu,lower,sizeof(*lower))&&!memcmp(&handoff->el2,upper,sizeof(*upper));
}

void kexec_test_el2_banks(void){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create real resources for explicit register-bank publication"))return;
	kexec_test_backend backend={0};
	kexec_target target=*kexec_plan_target(fixture.plan);
	target.level=KEXEC_LEVEL_EL2;
	kexec_plan*plan=kexec_plan_create(&target);
	if(!kexec_check(plan!=NULL,"create an independent EL2 continuation plan"))goto done;
	int error=kexec_plan_preserve(plan,fixture.memory,0,mm_pinned_size(fixture.memory),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE);
	if(error){
		kexec_check(false,"retain the explicit EL2 test plan's actual code and stack");
		(void)kexec_plan_destroy(plan);
		goto done;
	}
	(void)kexec_plan_destroy(fixture.plan);
	fixture.plan=plan;
	kexec_arm64_handoff handoff={.plan=plan,.memory=fixture.memory};
	kexec_arm64_mmu lower={
		.sctlr=KEXEC_ARM64_SCTLR_MMU_OFF,
		.ttbr0=target.pc,
		.ttbr1=target.pc+PAGE_SIZE,
		.tcr=16|(UINT64_C(1)<<23)|(UINT64_C(5)<<32),
		.mair=UINT64_C(0xff),
		.vbar=target.pc,
		.apply=true,
	};
	kexec_arm64_el2_registers upper={
		.hcr=KEXEC_ARM64_HCR_RW,
		.sctlr=KEXEC_ARM64_SCTLR_EL2_MMU_OFF,
		.tcr=KEXEC_ARM64_TCR_EL2_RES1|16,
		.mair=UINT64_C(0x44),
		.vbar=target.pc+PAGE_SIZE,
	};
	kexec_check(kexec_arm64_set_banks(&handoff,&lower,&upper)==EBUSY,"explicit register publication requires a prepared plan");
	if(!kexec_check(!kexec_plan_prepare(plan,&kexec_test_ops,&backend),"prepare the explicit EL2 transaction without stopping hardware"))goto done;
	uint64_t before=arm_read_sctlr_el1().value;
	kexec_check(
		!kexec_arm64_set_banks(&handoff,&lower,&upper)&&handoff.mmu.mair!=handoff.el2.mair&&
		handoff.mmu.vbar!=handoff.el2.vbar&&handoff.mmu.ttbr0!=handoff.el2.ttbr0&&arm_read_sctlr_el1().value==before,
		"publish independent EL1 and EL2 banks without writing host control registers"
	);
	upper.vbar=0;
	kexec_check(
		!kexec_arm64_set_banks(&handoff,&lower,&upper)&&!handoff.el2.vbar,
		"an explicit zero EL2 vector is a real snapshot value rather than an implicit fallback"
	);
	kexec_arm64_mmu saved_lower;
	kexec_arm64_el2_registers saved_upper;
	upper.hcr|=KEXEC_ARM64_HCR_TGE;
	kexec_check(
		!kexec_arm64_set_banks(&handoff,&lower,&upper)&&handoff.el2.hcr==upper.hcr,
		"ordinary EL2 retains general-exception routing without requiring VHE aliases"
	);
	upper.hcr&=~KEXEC_ARM64_HCR_TGE;
	(void)kexec_arm64_set_banks(&handoff,&lower,&upper);
	memcpy(&saved_lower,&handoff.mmu,sizeof(saved_lower));
	memcpy(&saved_upper,&handoff.el2,sizeof(saved_upper));
	upper.hcr|=UINT64_C(1); /* Stage2 VM is not part of a physical handoff. */
	kexec_check(
		kexec_arm64_set_banks(&handoff,&lower,&upper)==ENOTSUP&&unchanged(&handoff,&saved_lower,&saved_upper),
		"unsupported Stage2 routing cannot overwrite either accepted register bank"
	);
	upper=saved_upper;
	upper.hcr|=KEXEC_ARM64_HCR_E2H;
	kexec_check(
		kexec_arm64_set_banks(&handoff,&lower,&upper)==ENOTSUP&&unchanged(&handoff,&saved_lower,&saved_upper),
		"reject an incomplete VHE routing regime before publishing aliases"
	);
	upper=saved_upper;
	upper.ttbr1=target.pc;
	kexec_check(
		kexec_arm64_set_banks(&handoff,&lower,&upper)==EINVAL&&unchanged(&handoff,&saved_lower,&saved_upper),
		"ordinary EL2 cannot acquire a fictitious TTBR1 while retaining the accepted bank"
	);
	upper=saved_upper;
	upper.vbar++;
	kexec_check(
		kexec_arm64_set_banks(&handoff,&lower,&upper)==EINVAL&&unchanged(&handoff,&saved_lower,&saved_upper),
		"reject misaligned EL2 vectors without changing the retained snapshots"
	);
	upper=saved_upper;
	upper.sctlr|=UINT64_C(1)<<25;
	kexec_check(
		kexec_arm64_set_banks(&handoff,&lower,&upper)==ENOTSUP&&unchanged(&handoff,&saved_lower,&saved_upper),
		"reject a big-endian EL2 bank even when its MMU is initially disabled"
	);
	upper=saved_upper;
	lower.apply=false;
	kexec_check(
		kexec_arm64_set_banks(&handoff,&lower,&upper)==EINVAL&&unchanged(&handoff,&saved_lower,&saved_upper),
		"an explicit EL2 snapshot requires an intentional complete lower bank"
	);
	lower=saved_lower;
	lower.sctlr|=UINT64_C(1)<<25;
	kexec_check(
		kexec_arm64_set_banks(&handoff,&lower,&upper)==ENOTSUP&&unchanged(&handoff,&saved_lower,&saved_upper),
		"a rejected lower bank cannot partially publish the upper snapshot"
	);
done:
	kexec_fixture_destroy(&fixture);
}
