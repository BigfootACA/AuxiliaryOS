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

typedef struct irq_test_state{
	unsigned maps;
	unsigned unmaps;
	uint64_t fail_hwirq;
	uint64_t remap_hwirq;
	uint64_t parent_hwirq;
	bool remap_parent;
}irq_test_state;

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
		r=EIO;
		goto fail;
	}
	if((r=irq_domain_resolve(&spec,&first,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_EDGE_RISING||state.maps!=1||irq_find_mapping(domain,77)!=first){
		r=EIO;
		goto fail_mapping;
	}
	if((r=irq_domain_resolve(&spec,&again,NULL))!=0||again!=first||state.maps!=1){
		r=r?:EIO;
		goto fail_mapping;
	}
	state.fail_hwirq=99;
	if(irq_domain_create_mapping(domain,99,IRQ_TYPE_LEVEL_HIGH,&again)!=EIO||irq_find_mapping(domain,99)!=IRQ_SPURIOUS||domain->map_count!=1){
		r=EIO;
		goto fail_mapping;
	}
	state.fail_hwirq=101;
	if(
		irq_domain_create_mappings(domain,100,3)!=EIO||irq_find_mapping(domain,100)!=IRQ_SPURIOUS||
		irq_find_mapping(domain,101)!=IRQ_SPURIOUS||domain->map_count!=1
	){
		r=EIO;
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
		r=EIO;
		goto fail_child;
	}
	if((r=irq_domain_create_mapping(
		child,77,IRQ_TYPE_EDGE_RISING,&again))!=0)goto fail_child;
	if(again==first||irq_find_mapping_hierarchy(domain,77)!=again||!irq_get_data(again)||irq_get_data(again)->parent_data!=irq_get_data(first)){
		r=EIO;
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
		r=EIO;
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
		r=EIO;
		goto fail_child_mapping;
	}
	if((r=irq_domain_dispose_mapping(again))!=0)goto fail_child;
	if((r=irq_domain_remove(child))!=0)goto fail_mapping;
	child=NULL;
	if((r=irq_domain_dispose_mapping(first))!=0)goto fail;
	if(state.unmaps!=6||irq_find_mapping(domain,77)!=IRQ_SPURIOUS){
		r=EIO;
		goto fail;
	}
	if((r=irq_domain_remove(domain))!=0)return r;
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
