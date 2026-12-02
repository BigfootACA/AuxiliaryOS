/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-mitigation-test"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<call.h>
#include<smccc.h>
#include<kernel/core/log.h>
#include<kernel/core/feature.h>
#include<kernel/soc/cpu.h>
#include<kernel/tests/selftest.h>
#include<mitigations.h>

extern cpu_feature*cpu_feature_lookup_by_id(const char*id);

#define TEST_READ_ID(_reg) ({uint64_t _v;asm volatile("mrs %0, "#_reg:"=r"(_v));_v;})

static void mitigation_check(unsigned*passed,unsigned*failed,bool ok,const char*what){
	if(ok)(*passed)++;
	else (*failed)++,log_error("FAIL: %s",what);
}

static uint64_t test_midr(unsigned implementer,unsigned part){
	return ((uint64_t)implementer<<24)|(0xfULL<<16)|((uint64_t)part<<4);
}

static bool policy_matches(const char*id,bool affected,bool mitigated){
	cpu_feature_status expected=!affected?CPU_FEAT_NOT_SUPPORTED:
		mitigated?CPU_FEAT_ENABLED:CPU_FEAT_BROKEN;
	return cpu_feature_get_status_by_id(id)==expected;
}

static int run(void){
	arm64_mitigation_cpu_info cpus[CPU_MAX_COUNT],synthetic[3];
	arm64_mitigation_info aggregate,worst;
	unsigned passed=0,failed=0,online=0,running=0,no_sb_loop=0;
	static const char*const features[]={"spectre-v2","bhb-mitigation","ssbd","kpti"};
	const arm64_mitigation_info*info=arm64_mitigation_get();
	const arm64_mitigation_cpu_info*local=NULL;
	cpu*current=cpu_get_current();
	uint64_t isar1=TEST_READ_ID(id_aa64isar1_el1);
	uint64_t isar2=TEST_READ_ID(S3_0_C0_C6_2);
	bool sb_field=((isar1>>36)&0xfU)!=0;
	bool clearbhb_field=((isar2>>28)&0xfU)!=0;
	bool conduit_known=arm_smccc_1_1_get_conduit()!=arm_call_method_unknown;
	for(size_t i=0;i<ARRAY_SIZE(features);i++){
		cpu_feature*feature=cpu_feature_lookup_by_id(features[i]);
		const cpu_feature_info*feature_info=cpu_feature_get_info(feature);
		if(feature_info&&!strcmp(feature_info->id,features[i])&&
			feature_info->name)passed++;
		else failed++,log_error("FAIL: missing %s policy",features[i]);
	}
	mitigation_check(&passed,&failed,info&&info->initialized,
		"mitigation detection ran");
	log_debug("ARM64 mitigation IDs: ISAR1.SB=%u ISAR2.CLRBHB=%u",
		sb_field,clearbhb_field);
	mitigation_check(&passed,&failed,
		arm64_bhb_loop_count(test_midr(0x41,0xd07))==8,
		"the A57 BHB loop count is 8");
	mitigation_check(&passed,&failed,
		arm64_bhb_loop_count(test_midr(0x41,0xd0b))==24,
		"the A76 BHB loop count is 24");
	mitigation_check(&passed,&failed,
		arm64_bhb_loop_count(test_midr(0x41,0xd4e))==132,
		"the X3 BHB loop count is 132");
	mitigation_check(&passed,&failed,
		arm64_bhb_loop_count(test_midr(0x51,0x804))==24,
		"the Qualcomm Kryo 4xx Gold BHB loop count is 24");
	mitigation_check(&passed,&failed,
		arm64_bhb_loop_count(test_midr(0x51,0x802))==0,
		"an unlisted Qualcomm core has no branch loop count");
	mitigation_check(&passed,&failed,
		arm64_bhb_mitigation_select(false,false,0,false)==ARM64_BHB_NONE,
		"an unknown BHB CPU without firmware is vulnerable");
	mitigation_check(&passed,&failed,
		arm64_bhb_mitigation_select(false,false,24,false)==ARM64_BHB_LOOP,
		"BHB uses the loop only for a listed MIDR");
	mitigation_check(&passed,&failed,
		arm64_bhb_mitigation_select(false,false,0,true)==ARM64_BHB_FIRMWARE,
		"an unlisted BHB CPU falls back to firmware");
	mitigation_check(&passed,&failed,
		arm64_bhb_mitigation_select(false,true,24,true)==ARM64_BHB_CLEARBHB,
		"BHB prefers clear instruction over the loop");
	mitigation_check(&passed,&failed,
		arm64_bhb_mitigation_select(true,true,24,true)==ARM64_BHB_HARDWARE,
		"BHB prefers hardware clearing");
	mitigation_check(&passed,&failed,
		arm64_ssbd_mitigation_select(true,true)==ARM64_SSBD_HARDWARE,
		"SSBD prefers hardware SSBS");
	mitigation_check(&passed,&failed,
		arm64_ssbd_mitigation_select(false,true)==ARM64_SSBD_FIRMWARE,
		"SSBD falls back to firmware");

	synthetic[0]=(arm64_mitigation_cpu_info){
		.detected=true,
		.spectre_v2_mitigated=true,
		.bhb_mitigated=true,
		.ssbd_mitigated=true,
	};
	synthetic[1]=(arm64_mitigation_cpu_info){
		.detected=true,
		.spectre_v2_affected=true,
		.bhb_affected=true,
		.bhb_mitigated=true,
		.bhb_loop_count=8,
		.ssbd_affected=true,
		.kpti_required=true,
	};
	synthetic[1].bhb=ARM64_BHB_LOOP;
	synthetic[2]=(arm64_mitigation_cpu_info){
		.detected=true,
		.spectre_v2_affected=true,
		.spectre_v2_mitigated=true,
		.bhb_affected=true,
		.bhb_mitigated=true,
		.bhb=ARM64_BHB_LOOP,
		.bhb_loop_count=24,
		.ssbd_affected=true,
		.ssbd_mitigated=true,
		.ssbd=ARM64_SSBD_HARDWARE,
	};
	arm64_mitigations_aggregate(synthetic,ARRAY_SIZE(synthetic),&worst);
	mitigation_check(&passed,&failed,worst.cpu_count==3,"aggregate counts every CPU");
	mitigation_check(&passed,&failed,worst.spectre_v2_affected&&
		!worst.spectre_v2_mitigated,"Spectre-v2 takes the worst CPU");
	mitigation_check(&passed,&failed,worst.bhb_loop_count==24,
		"BHB loop count is the maximum across CPUs");
	mitigation_check(&passed,&failed,worst.ssbd_affected&&
		!worst.ssbd_mitigated,"SSBD takes the worst CPU");
	mitigation_check(&passed,&failed,worst.kpti_required,
		"KPTI requirement is sticky across CPUs");
	synthetic[1].bhb_mitigated=false;
	synthetic[1].bhb=ARM64_BHB_NONE;
	arm64_mitigations_aggregate(synthetic,ARRAY_SIZE(synthetic),&worst);
	mitigation_check(&passed,&failed,worst.bhb_affected&&
		!worst.bhb_mitigated&&worst.bhb==ARM64_BHB_NONE,
		"one vulnerable BHB CPU keeps the system vulnerable");

	for(size_t i=0;i<CPU_MAX_COUNT;i++){
		cpu*c=cpus_virt_map[i];
		if(c&&__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)==CPU_RUNNING)
			running++;
	}
	for(size_t i=0;i<CPU_MAX_COUNT;i++){
		arm64_mitigation_cpu_info cpu;
		size_t slot=online;
		if(!arm64_mitigation_cpu_get(i,&cpu))continue;
		cpus[online++]=cpu;
		mitigation_check(&passed,&failed,cpu.detected&&cpu.midr!=0,
			"every online CPU has its own MIDR state");
		mitigation_check(&passed,&failed,
			cpu.firmware_probed==conduit_known,
			"firmware workarounds follow the SMCCC conduit state");
		mitigation_check(&passed,&failed,!cpu.bhb_affected||
			cpu.bhb!=ARM64_BHB_NONE||!cpu.bhb_mitigated,
			"an affected BHB CPU is not reported mitigated without a path");
		mitigation_check(&passed,&failed,cpu.bhb!=ARM64_BHB_LOOP||
			cpu.bhb_loop_count==arm64_bhb_loop_count(cpu.midr),
			"the BHB loop uses the MIDR-specific count");
		mitigation_check(&passed,&failed,cpu.sb==sb_field,
			"SB is decoded from ID_AA64ISAR1");
		mitigation_check(&passed,&failed,cpu.bhb!=ARM64_BHB_CLEARBHB||
			clearbhb_field,
			"CLRBHB is decoded from ID_AA64ISAR2");
		if(current&&current->index==i)local=&cpus[slot];
		if(!cpu.sb&&cpu.bhb==ARM64_BHB_LOOP)no_sb_loop++;
	}
	mitigation_check(&passed,&failed,online==running,
		"every running CPU has a mitigation state");
	arm64_mitigations_aggregate(cpus,online,&aggregate);
	mitigation_check(&passed,&failed,info&&
		aggregate.spectre_v2_affected==info->spectre_v2_affected&&
		aggregate.spectre_v2_mitigated==info->spectre_v2_mitigated&&
		aggregate.bhb_affected==info->bhb_affected&&
		aggregate.bhb_mitigated==info->bhb_mitigated&&
		aggregate.ssbd_affected==info->ssbd_affected&&
		aggregate.ssbd_mitigated==info->ssbd_mitigated&&
		aggregate.kpti_required==info->kpti_required,
		"the system state is the aggregate of every online CPU");
	mitigation_check(&passed,&failed,info&&info->cpu_count==running,
		"the system state counts every running CPU");
	mitigation_check(&passed,&failed,info&&
		policy_matches("spectre-v2",info->spectre_v2_affected,
			info->spectre_v2_mitigated),
		"the Spectre-v2 policy matches the system state");
	mitigation_check(&passed,&failed,info&&
		policy_matches("bhb-mitigation",info->bhb_affected,
			info->bhb_mitigated),
		"the BHB policy matches the system state");
	mitigation_check(&passed,&failed,info&&
		policy_matches("ssbd",info->ssbd_affected,
			info->ssbd_mitigated),
		"the SSBD policy matches the system state");
	mitigation_check(&passed,&failed,info&&
		policy_matches("kpti",info->kpti_required,false),
		"the KPTI policy matches the system state");
	if(local){
		uint64_t spsr=~0ULL;
		arm64_spectre_exit(&spsr);
		arm64_spectre_entry(&spsr);
		if(!local->sb&&local->bhb==ARM64_BHB_LOOP)
			log_debug("ARM64 mitigation no-SB BHB loop exercised on CPU %zu",
				(size_t)(current->index));
		if(local->sb&&local->bhb==ARM64_BHB_LOOP)
			log_info("ARM64 mitigation SB BHB loop exercised on CPU %zu",
				(size_t)(current->index));
		mitigation_check(&passed,&failed,
			!(local->ssbd_affected&&local->ssbd!=ARM64_SSBD_NONE)||
				!(spsr&(1ULL<<12)),
			"the local entry path clears PSTATE.SSBS");
	}else failed++,log_error("FAIL: no state for the current CPU");
	log_info("ARM64 mitigation CPUs: %u/%u online, no-SB loops=%u",
		online,running,no_sb_loop);
	log_info("ARM64 mitigation self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_mitigation,"arm64-mitigation",
	"ARM64 per-CPU Spectre, BHB, SSBD and KPTI policy",run,SELFTEST_DEFAULT);
