/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/sync.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/soc/cpu.h>

#if defined(__aarch64__)
#include"../../uefi/domain/attachment.h"
#include"../../uefi/execution/arm64/el1-private.h"
#endif

static int efi_cpu0_lend_selftest(void){
	task*self=task_current();
	int previous=-1,error;
	bool exclusive=false,moved=false;
	if(!self||self->is_idle)return ENOTSUP;
	if(!cpus_virt_map[0]||!cpus_virt_map[1]||
		cpus_virt_map[0]->status!=CPU_RUNNING||
		cpus_virt_map[1]->status!=CPU_RUNNING)return 0;
	if((error=task_get_cpu_binding(self,&previous)))return error;
	if((error=task_bind_cpu(self,0)))return error;
	while(cpu_get_current()!=cpus_virt_map[0])task_yield();
	if((error=task_bind_cpu(self,-1)))goto restore;
	if((error=sched_cpu_set_exclusive(0,true)))goto restore;
	exclusive=true;
	/* The old fast path kept an unbound task on an exclusive CPU when no
	 * ready work was local.  A native EFI call must leave that CPU to the
	 * bound firmware owner instead. */
	task_yield();
	moved=cpu_get_current()!=cpus_virt_map[0];
	error=moved?0:EIO;
	if(!moved)log_error("FAIL: an unbound task remained on exclusive CPU0");
restore:
	if(exclusive)(void)sched_cpu_set_exclusive(0,false);
	(void)task_bind_cpu(self,previous);
	return error;
}

REGISTER_SELFTEST(
	efi_cpu0_lend,"efi-cpu0-lend","sched_selftest",
	"CPU0 lending moves unbound work to a secondary CPU",efi_cpu0_lend_selftest,
	SELFTEST_DEFAULT
);

#if defined(__aarch64__)
typedef struct efi_native_transition_race_state{
	efi_domain*release;
	efi_domain*prepare;
	completion transition_entered;
	completion prepare_started;
	completion prepare_attempted;
	bool release_allowed;
	bool release_locked;
	bool interleaved;
	unsigned hook_count;
	int prepare_error;
}efi_native_transition_race_state;

static int efi_native_release_worker(void*argument){
	efi_native_transition_race_state*race=argument;
	efi_domain_attachments_clear(race->release);
	return 0;
}

static int efi_native_prepare_worker(void*argument){
	efi_native_transition_race_state*race=argument;
	complete(&race->prepare_started);
	race->prepare_error=efi_native_prepare(race->prepare);
	return race->prepare_error;
}

static void efi_native_transition_hook(bool away,bool locked,void*argument){
	efi_native_transition_race_state*race=argument;
	unsigned count=__atomic_add_fetch(&race->hook_count,1,__ATOMIC_ACQ_REL);
	if(!locked){
		if(count==3)complete(&race->prepare_attempted);
		return;
	}
	if(count==2&&!away){
		__atomic_store_n(&race->release_locked,true,__ATOMIC_RELEASE);
		complete(&race->transition_entered);
		while(!__atomic_load_n(&race->release_allowed,__ATOMIC_ACQUIRE))
			cpu_relax();
		__atomic_store_n(&race->release_locked,false,__ATOMIC_RELEASE);
	}else if(count==4&&away&&
		__atomic_load_n(&race->release_locked,__ATOMIC_ACQUIRE)){
		race->interleaved=true;
	}
}

typedef struct efi_native_route_state{
	uint64_t mask;
}efi_native_route_state;

static int efi_native_route_set_affinity(irq_data*data,uint64_t mask){
	efi_native_route_state*state=data?data->chip_data:NULL;
	if(!state||!mask)return EINVAL;
	state->mask=mask;
	return 0;
}

static uint64_t efi_native_secondary_mask(void){
	uint64_t mask=0;
	for(unsigned i=1;i<64;i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)
			mask|=UINT64_C(1)<<i;
	return mask;
}

static unsigned efi_native_running_count(void){
	unsigned count=0;
	for(unsigned i=0;i<64;i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)count++;
	return count;
}

static int efi_native_affinity_restore_test(efi_domain**active){
	efi_native_route_state state={0};
	irq_chip chip={.name="efi-native-post-release",
		.set_affinity=efi_native_route_set_affinity};
	irq_domain*domain;
	unsigned irq=IRQ_SPURIOUS;
	int result=0;
	if(!active||!*active)return EINVAL;
	domain=irq_domain_create("efi-native-post-release",&state,0,8,&chip,
		NULL,&state,NULL,0);
	if(!domain)return errno?:ENOMEM;
	if(irq_domain_create_mapping(domain,0,IRQ_TYPE_LEVEL_HIGH,&irq)||
		!state.mask||irq_set_affinity(irq,BIT(0))||state.mask==BIT(0))
		result=EIO;
	{
		int cleanup=efi_domain_destroy(*active);
		efi_domain_unref(*active);
		*active=NULL;
		if(!result&&cleanup)result=cleanup;
	}
	if(!result&&state.mask!=BIT(0))result=EIO;
	if(irq!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(irq);
	if(irq_domain_remove(domain)&&!result)result=EIO;
	return result;
}

static int efi_native_transition_race(void){
	efi_domain*active=NULL;
	int result=0;
	if(efi_native_running_count()<3)return 0;
	active=efi_domain_create(6,EFI_EXECUTION_NATIVE);
	if(!active)return errno==ENOTSUP?ENOTSUP:(errno?:ENOMEM);
	result=efi_native_prepare(active);
	if(result)goto done;
	for(unsigned iteration=0;iteration<32;iteration++){
		efi_domain*next=efi_domain_create(6,EFI_EXECUTION_NATIVE);
		efi_native_transition_race_state race={
			.release=active,.prepare=next,
			.transition_entered=completion_initiator("efi-native-transition-entered"),
			.prepare_started=completion_initiator("efi-native-prepare-started"),
			.prepare_attempted=completion_initiator("efi-native-prepare-attempted"),
		};
		task*release=NULL,*prepare=NULL;
		int release_code=-1,prepare_code=-1;
		bool release_started=false,prepare_started=false,hook_installed=false;
		if(!next){result=errno?:ENOMEM;break;}
		efi_native_set_transition_test_hook(efi_native_transition_hook,&race);
		hook_installed=true;
		release=task_create_kernel_ex("efi-native-release",efi_native_release_worker,
			&race,TASK_PRIORITY_DEFAULT,false);
		if(!release||task_start(release))goto race_fail;
		release_started=true;
		if(wait_for_completion_timeout(&race.transition_entered,
			selftest_wait_budget()))goto race_fail;
		prepare=task_create_kernel_ex("efi-native-prepare",efi_native_prepare_worker,
			&race,TASK_PRIORITY_DEFAULT,false);
		if(!prepare||task_start(prepare))goto race_fail;
		prepare_started=true;
		if(wait_for_completion_timeout(&race.prepare_started,
			selftest_wait_budget()))goto race_fail;
		if(wait_for_completion_timeout(&race.prepare_attempted,
			selftest_wait_budget()))goto race_fail;
		__atomic_store_n(&race.release_allowed,true,__ATOMIC_RELEASE);
		if(selftest_task_join(release,&release_code)||release_code){
			result=EIO;
			(void)selftest_task_join(prepare,&prepare_code);
			efi_native_set_transition_test_hook(NULL,NULL);
			(void)efi_domain_destroy(next);
			efi_domain_unref(next);
			break;
		}
		if(selftest_task_join(prepare,&prepare_code)||prepare_code||race.prepare_error){
			result=race.prepare_error?:EIO;
			efi_native_set_transition_test_hook(NULL,NULL);
			(void)efi_domain_destroy(next);
			efi_domain_unref(next);
			break;
		}
		efi_native_set_transition_test_hook(NULL,NULL);
		hook_installed=false;
		if(race.interleaved){
			result=EIO;
			(void)efi_domain_destroy(next);
			efi_domain_unref(next);
			break;
		}
		/* A live second domain must keep every newly-affined shared IRQ away. */
		{
			efi_native_route_state state={0};
			irq_chip chip={.name="efi-native-route",.set_affinity=efi_native_route_set_affinity};
			irq_domain*domain=irq_domain_create(
				"efi-native-route",&state,0,8,&chip,NULL,&state,NULL,0
			);
			unsigned irq=IRQ_SPURIOUS;
			uint64_t expected=efi_native_secondary_mask();
			if(!domain||!expected||irq_domain_create_mapping(
				domain,iteration%8,IRQ_TYPE_LEVEL_HIGH,&irq
			)||state.mask!=expected)result=EIO;
			if(irq!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(irq);
			if(domain)(void)irq_domain_remove(domain);
		}
		if(result){
			(void)efi_domain_destroy(next);
			efi_domain_unref(next);
			break;
		}
		(void)efi_domain_destroy(active);
		efi_domain_unref(active);
		active=next;
		continue;
	race_fail:
		__atomic_store_n(&race.release_allowed,true,__ATOMIC_RELEASE);
		if(release_started)selftest_task_join(release,&release_code);
		else if(release)task_free(release);
		if(prepare_started)selftest_task_join(prepare,&prepare_code);
		else if(prepare)task_free(prepare);
		if(hook_installed)efi_native_set_transition_test_hook(NULL,NULL);
		(void)efi_domain_destroy(next);
		efi_domain_unref(next);
		result=EIO;
		break;
	}
done:
	efi_native_set_transition_test_hook(NULL,NULL);
	if(!result&&active)result=efi_native_affinity_restore_test(&active);
	if(active){
		int cleanup=efi_domain_destroy(active);
		efi_domain_unref(active);
		active=NULL;
		if(!result&&cleanup)result=cleanup;
	}
	return result;
}
#else
static int efi_native_transition_race(void){
	return ENOTSUP;
}
#endif

REGISTER_DRIVER_SELFTEST(
	efi_native_transition,"efi-native-transition",
	"native EFI prepare/release keeps shared IRQs off CPU0",
	efi_native_transition_race,SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP
);
