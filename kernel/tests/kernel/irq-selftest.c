/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "irq-selftest"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<platform.h>

typedef struct irq_test_state{
	unsigned maps;
	unsigned unmaps;
	uint64_t fail_hwirq;
	uint64_t remap_hwirq;
	uint64_t parent_hwirq;
	uint64_t affinity_mask;
	unsigned affinity_updates;
	bool remap_parent;
	bool pause_affinity;
	bool chip_data_after;
	completion affinity_entered;
	volatile bool dispose_started;
	int dispose_result;
	bool dispose_hook_called;
	int dispose_hook_result;
	unsigned test_irq;
}irq_test_state;

static int irq_test_fail_at(unsigned line){
	log_error("FAIL: check at line %u",line);
	return EIO;
}
#define irq_test_fail() irq_test_fail_at(__LINE__)

static bool irq_test_handler(unsigned irq,void*arg){
	(void)irq;
	(void)arg;
	return true;
}

static int irq_test_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	(void)domain;
	if(spec->param_count!=2)return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)spec->param[1];
	return 0;
}

static int irq_test_map(irq_domain*domain,irq_data*data){
	irq_test_state*state=domain->host_data;
	uint64_t parent_hwirq=data->hwirq;
	unsigned parent_irq;
	state->maps++;
	if(data->hwirq==state->fail_hwirq)return EIO;
	if(domain->parent){
		if(state->remap_parent&&data->hwirq==state->remap_hwirq)
			parent_hwirq=state->parent_hwirq;
		parent_irq=irq_find_mapping(domain->parent,parent_hwirq);
		if(parent_irq==IRQ_SPURIOUS)return EPROBE_DEFER;
		data->parent_data=irq_get_data(parent_irq);
		if(!data->parent_data)return EPROBE_DEFER;
	}
	data->chip=domain->chip;
	data->chip_data=state;
	return 0;
}

static void irq_test_unmap(irq_domain*domain,irq_data*data){
	irq_test_state*state=domain->host_data;
	(void)data;
	state->unmaps++;
}

static int irq_test_set_affinity(irq_data*data,uint64_t cpu_mask){
	irq_test_state*state=data?data->chip_data:NULL;
	if(!state||!cpu_mask)return EINVAL;
	if(state->pause_affinity){
		complete(&state->affinity_entered);
		while(!__atomic_load_n(&state->dispose_started,__ATOMIC_ACQUIRE))
			cpu_relax();
		state->chip_data_after=data->chip_data==state;
	}
	state->affinity_mask=cpu_mask;
	state->affinity_updates++;
	return 0;
}

static void irq_route_dispose_hook(unsigned irq,void*argument){
	irq_test_state*state=argument;
	state->dispose_hook_called=true;
	state->dispose_hook_result=irq_set_affinity(irq,BIT(1));
}

static uint64_t irq_test_running_mask(void);

static int irq_route_dispose_worker(void*argument){
	irq_test_state*state=argument;
	if(selftest_wait_completion(&state->affinity_entered))return EIO;
	__atomic_store_n(&state->dispose_started,true,__ATOMIC_RELEASE);
	state->dispose_result=irq_domain_dispose_mapping(state->test_irq);
	return state->dispose_result;
}

static int irq_route_lifetime_selftest(void){
	irq_test_state state={
		.affinity_entered=completion_initiator("irq-route-affinity-entered")};
	irq_chip chip={.name="irq-route-lifetime",.set_affinity=irq_test_set_affinity};
	irq_domain*domain=NULL;
	task*worker=NULL;
	bool worker_started=false;
	unsigned irq=IRQ_SPURIOUS;
	uint64_t previous_route=irq_route_current();
	uint64_t running=irq_test_running_mask();
	int worker_code=-1,result=0;
	if(!(running&BIT(1)))return 0;
	domain=irq_domain_create("irq-route-lifetime",&state,0,8,&chip,NULL,
		&state,NULL,0);
	if(!domain)return errno?:ENOMEM;
	if(irq_domain_create_mapping(domain,0,IRQ_TYPE_LEVEL_HIGH,&irq)){
		result=irq_test_fail();
		goto out;
	}
	state.test_irq=irq;
	state.pause_affinity=true;
	irq_domain_set_dispose_test_hook(irq_route_dispose_hook,&state);
	worker=task_create_kernel_ex("irq-route-dispose",irq_route_dispose_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!worker){
		result=irq_test_fail();
		goto out;
	}
	if(task_start(worker)){
		task_free(worker);
		worker=NULL;
		result=irq_test_fail();
		goto out;
	}
	worker_started=true;
	(void)irq_route_all(BIT(1));
	if(selftest_task_join(worker,&worker_code)||worker_code||
		state.dispose_result||!state.chip_data_after||
		!state.dispose_hook_called||state.dispose_hook_result!=ENXIO)
		result=irq_test_fail();
	worker=NULL;
out:
	state.pause_affinity=false;
	irq_domain_set_dispose_test_hook(NULL,NULL);
	__atomic_store_n(&state.dispose_started,true,__ATOMIC_RELEASE);
	if(worker&&!worker_started){
		complete(&state.affinity_entered);
		worker_started=true;
	}
	if(worker&&worker_started)selftest_task_join(worker,&worker_code);
	if(previous_route)(void)irq_route_all(previous_route);
	else (void)irq_route_restore(running);
	if(irq!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(irq);
	if(domain&&irq_domain_remove(domain)&&!result)result=irq_test_fail();
	return result;
}

static uint64_t irq_test_running_mask(void){
	uint64_t mask=0;
	for(unsigned i=0;i<64;i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)
			mask|=BIT(i);
	return mask;
}

static int irq_route_selftest(void){
	irq_test_state state={0};
	irq_chip chip={.name="irq-route-selftest",.set_affinity=irq_test_set_affinity};
	irq_domain*domain=NULL;
	unsigned irq=IRQ_SPURIOUS;
	uint64_t previous_route=irq_route_current();
	uint64_t restore_mask=irq_test_running_mask();
	uint64_t route=BIT(1);
	bool routed=false;
	bool registered=false;
	int r=0;

	if(!(restore_mask&BIT(0))||!(restore_mask&BIT(1))||
		!(restore_mask&BIT(2)))return 0;
	domain=irq_domain_create("irq-route-selftest",&state,0,8,&chip,NULL,&state,NULL,0);
	if(!domain)return errno?:ENOMEM;
	if(irq_domain_create_mapping(domain,1,IRQ_TYPE_LEVEL_HIGH,&irq)||
		state.affinity_mask||state.affinity_updates||
		irq_set_affinity(irq,BIT(2))||state.affinity_mask!=BIT(2)){
		r=irq_test_fail();
		goto out;
	}
	(void)irq_route_all(route);
	routed=true;
	if(state.affinity_mask!=route){
		r=irq_test_fail();
		goto out;
	}
	if(irq_register(irq,irq_test_handler,NULL,"irq-route")||
		state.affinity_mask!=route)r=irq_test_fail();
	else registered=true;
	if(!r&&(irq_set_affinity(irq,BIT(0))||state.affinity_mask!=route))r=irq_test_fail();
	if(!r&&(!irq_route_restore(restore_mask)||state.affinity_mask!=BIT(0))){
		r=irq_test_fail();
	}
	if(!r)r=irq_route_lifetime_selftest();
out:
	if(routed){
		if(previous_route)(void)irq_route_all(previous_route);
		else (void)irq_route_restore(restore_mask);
	}
	if(registered)(void)irq_unregister(irq);
	if(irq!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(irq);
	if(domain){
		int remove=irq_domain_remove(domain);
		if(!r)r=remove;
	}
	if(!r)log_info("IRQ route self test passed: mask=%#llx",
		(unsigned long long)route);
	return r;
}

static bool irq_test_find_stat(unsigned irq,irq_stat*stat){
	unsigned cursor=irq;
	return irq_stat_next(&cursor,stat)&&stat->irq==irq;
}

static int irq_count_selftest(void){
	static irq_stat before,after;
	irq_chip chip={.name="irq-count-selftest"};
	unsigned irq=IRQ_SPURIOUS,here=0,handled=0;
	bool registered=false;
	int r=0;
	irq_domain*domain=irq_domain_create("irq-count-selftest",&chip,0,8,&chip,NULL,NULL,NULL,0);
	if(!domain)return errno?:ENOMEM;
	if(irq_domain_create_mapping(domain,1,IRQ_TYPE_LEVEL_HIGH,&irq)||
		irq_register(irq,irq_test_handler,NULL,"irq-count")){
		r=irq_test_fail();
		goto out;
	}
	registered=true;
	/* A line that is not enabled is counted but never handled. */
	irq_enable(irq);
	if(!irq_test_find_stat(irq,&before))r=irq_test_fail();
	uintn_t flags=irq_save();
	here=(unsigned)cpu_get_current()->index;
	for(unsigned i=0;i<3;i++)if(irq_dispatch_domain(domain,1,0))handled++;
	irq_restore(flags);
	if(handled!=3){
		log_error("irq %u handled %u of 3 interrupts",irq,handled);
		r=irq_test_fail();
	}
	if(!irq_test_find_stat(irq,&after)||after.count!=before.count+3)r=irq_test_fail();
	/* Each interrupt counts for the CPU that took it and for no other. */
	for(unsigned cpu=0;cpu<IRQ_STAT_CPU_COUNT;cpu++){
		uint64_t counted=after.cpu_count[cpu]-before.cpu_count[cpu];
		if(counted==(cpu==here?3:0))continue;
		log_error("irq %u on cpu %u counted %"FMT_U64" for cpu %u",irq,here,counted,cpu);
		r=irq_test_fail();
	}
out:
	if(registered)(void)irq_unregister(irq);
	if(irq!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(irq);
	int remove=irq_domain_remove(domain);
	return r?:remove;
}

static void irq_test_dump_timer(void){
	irq_stat stat;
	unsigned cursor=0;
	while(irq_stat_next(&cursor,&stat))
		if(stat.name&&!strcmp(stat.name,"arch_sys_timer")){
			log_debug(
				"irq %u/hw %"FMT_U64" %s: %"FMT_U64" interrupts (%s)",
				stat.irq,stat.hwirq,stat.name,stat.count,
				stat.enabled?"enabled":"disabled"
			);
			return;
		}
}

static int irq_selftest(void){
	static const irq_domain_ops ops={
		.translate=irq_test_translate,
		.map=irq_test_map,
		.unmap=irq_test_unmap,
	};
	irq_test_state state={0};
	irq_test_state child_state={0};
	irq_chip chip={.name="irq-selftest"};
	irq_chip child_chip={.name="irq-child-selftest"};
	irq_fwspec spec={
		.fdt=&state,
		.node=0x7169,
		.param_count=2,
		.param={77,IRQ_TYPE_EDGE_RISING},
	};
	irq_domain*domain,*child=NULL;
	irq_type type=IRQ_TYPE_NONE;
	unsigned first=IRQ_SPURIOUS,again=IRQ_SPURIOUS;
	unsigned root_240=IRQ_SPURIOUS,root_241=IRQ_SPURIOUS;
	unsigned child_240=IRQ_SPURIOUS;
	int r;

	if(!(domain=irq_domain_create("irq-selftest",spec.fdt,spec.node,256,&chip,&ops,&state,NULL,0)))return errno?:ENOMEM;
	if(irq_register(IRQ_SPURIOUS,irq_test_handler,NULL,"spurious")!=EINVAL){
		r=irq_test_fail();
		goto fail;
	}
	if((r=irq_domain_resolve(&spec,&first,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_EDGE_RISING||state.maps!=1||irq_find_mapping(domain,77)!=first){
		r=irq_test_fail();
		goto fail_mapping;
	}
	if((r=irq_domain_resolve(&spec,&again,NULL))!=0||again!=first||state.maps!=1){
		r=r?:EIO;
		goto fail_mapping;
	}
	state.fail_hwirq=99;
	if(irq_domain_create_mapping(domain,99,IRQ_TYPE_LEVEL_HIGH,&again)!=EIO||irq_find_mapping(domain,99)!=IRQ_SPURIOUS||domain->map_count!=1){
		r=irq_test_fail();
		goto fail_mapping;
	}
	state.fail_hwirq=101;
	if(
		irq_domain_create_mappings(domain,100,3)!=EIO||irq_find_mapping(domain,100)!=IRQ_SPURIOUS||
		irq_find_mapping(domain,101)!=IRQ_SPURIOUS||domain->map_count!=1
	){
		r=irq_test_fail();
		goto fail_mapping;
	}
	state.fail_hwirq=UINT64_MAX;
	if(!(
		child=irq_domain_create(
			"irq-child-selftest",spec.fdt,spec.node+1,256,
			&child_chip,&ops,&child_state,domain,0
		)
	)){
		r=errno?:ENOMEM;
		goto fail_mapping;
	}
	if(irq_domain_remove(domain)!=EBUSY){
		r=irq_test_fail();
		goto fail_child;
	}
	if((r=irq_domain_create_mapping(
		child,77,IRQ_TYPE_EDGE_RISING,&again))!=0)goto fail_child;
	if(again==first||irq_find_mapping_hierarchy(domain,77)!=again||!irq_get_data(again)||irq_get_data(again)->parent_data!=irq_get_data(first)){
		r=irq_test_fail();
		goto fail_child_mapping;
	}
	if(
		(r=irq_domain_create_mapping(domain,240,IRQ_TYPE_LEVEL_HIGH,&root_240))!=0||
		(r=irq_domain_create_mapping(domain,241,IRQ_TYPE_LEVEL_HIGH,&root_241))!=0
	)goto fail_conflict;
	child_state.remap_parent=true;
	child_state.remap_hwirq=240;
	child_state.parent_hwirq=241;
	if((r=irq_domain_create_mapping(child,240,IRQ_TYPE_LEVEL_HIGH,&child_240))!=0)goto fail_conflict;
	if(
		irq_find_mapping_hierarchy(domain,240)!=root_240||irq_find_mapping_hierarchy(domain,241)!=child_240||!irq_get_data(child_240)||
		irq_get_data(child_240)->parent_data!=irq_get_data(root_241)
	){
		r=irq_test_fail();
		goto fail_conflict;
	}
	if((r=irq_domain_dispose_mapping(child_240))!=0)goto fail_conflict;
	child_240=IRQ_SPURIOUS;
	if((r=irq_domain_dispose_mapping(root_241))!=0)goto fail_conflict;
	root_241=IRQ_SPURIOUS;
	if((r=irq_domain_dispose_mapping(root_240))!=0)goto fail_conflict;
	root_240=IRQ_SPURIOUS;
	child_state.remap_parent=false;
	if(irq_domain_dispose_mapping(first)!=EBUSY){
		r=irq_test_fail();
		goto fail_child_mapping;
	}
	if((r=irq_domain_dispose_mapping(again))!=0)goto fail_child;
	if((r=irq_domain_remove(child))!=0)goto fail_mapping;
	child=NULL;
	if((r=irq_domain_dispose_mapping(first))!=0)goto fail;
	if(state.unmaps!=6||irq_find_mapping(domain,77)!=IRQ_SPURIOUS){
		r=irq_test_fail();
		goto fail;
	}
	if((r=irq_domain_remove(domain))!=0)return r;
	if((r=irq_route_selftest())!=0)return r;
	if((r=irq_count_selftest())!=0)return r;
	irq_test_dump_timer();
	return 0;

fail_conflict:
	if(child_240!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(child_240);
	if(root_241!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(root_241);
	if(root_240!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(root_240);
fail_child_mapping:
	(void)irq_domain_dispose_mapping(again);
fail_child:
	(void)irq_domain_remove(child);
fail_mapping:
	(void)irq_domain_dispose_mapping(first);
fail:
	(void)irq_domain_remove(domain);
	return r;
}

REGISTER_DRIVER_SELFTEST(irq,"irq","IRQ domain self test",irq_selftest,SELFTEST_DEFAULT);
