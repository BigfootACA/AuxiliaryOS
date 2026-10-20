/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vm-objects.h"
#include<errno.h>

static bool valid_engine(const virt_engine*engine){
	if(!engine||!engine->name||!engine->ops||engine->kind==VIRT_ENGINE_AUTO)return false;
	const virt_engine_ops*ops=engine->ops;
	return ops->probe&&ops->create_vm&&ops->destroy_vm&&ops->replace_memory&&ops->create_vcpu&&ops->destroy_vcpu&&
		ops->get_state&&ops->set_state&&ops->run&&ops->stop;
}

const virt_engine*virt_engine_select(virt_engine_kind kind,unsigned ipa_bits,virt_engine_info*info){
	if(!info)EPRET(EINVAL);
	const virt_engine*selected=NULL;
	int error=ENOTSUP;
	FOREACH_INITDATA(INITDATA_VIRT_ENGINE,item){
		const virt_engine*engine=item.data->value;
		if(!valid_engine(engine)||(kind!=VIRT_ENGINE_AUTO&&kind!=engine->kind))continue;
		virt_engine_info candidate={0};
		int result=engine->ops->probe(&candidate);
		if(result){
			if(result!=ENOTSUP&&result!=ENODEV)error=result;
			continue;
		}
		if((candidate.features&VIRT_ENGINE_INVALIDATE_MEMORY)&&!engine->ops->invalidate_memory){
			error=EPROTO;
			continue;
		}
		if((candidate.features&VIRT_ENGINE_UNCHANGED_TRANSLATION_WRITES)&&!engine->ops->run_flags){
			error=EPROTO;
			continue;
		}
		if(
			(candidate.features&(VIRT_ENGINE_ARM64_NV_CONTEXT|VIRT_ENGINE_ARM64_NV_LOWER_CONTROLS))&&
			(!engine->ops->run_flags||!engine->ops->get_state_group||!engine->ops->set_state_group)
		){
			error=EPROTO;
			continue;
		}
		unsigned required=VIRT_ENGINE_BOUNDED_RUN|VIRT_ENGINE_REPLACE_MEMORY;
		if(!candidate.max_vcpus||!candidate.state_size||!candidate.max_budget_us||(candidate.features&required)!=required){
			error=EPROTO;
			continue;
		}
		if(ipa_bits&&(ipa_bits<candidate.min_ipa_bits||ipa_bits>candidate.max_ipa_bits))continue;
		if(selected&&selected->priority>=engine->priority)continue;
		candidate.name=engine->name;
		candidate.kind=engine->kind;
		selected=engine;
		*info=candidate;
	}
	if(!selected)EPRET(error);
	return selected;
}

int virt_engine_query(virt_engine_kind kind,virt_engine_info*info){
	if(!info)return EINVAL;
	return virt_engine_select(kind,0,info)?0:(errno?:ENOTSUP);
}
