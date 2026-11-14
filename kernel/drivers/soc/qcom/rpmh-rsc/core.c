/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm RPMh Resource State Coordinator, adapted from Linux rpmh-rsc.c.
 */

#define TAG "qcom-rpmh-rsc"
#include"rpmh-rsc.h"
#include<kernel/core/of.h>

const rpmh_register_layout rpmh_layout_v2={
	.tcs_stride=672,
	.command_stride=20,
	.solver_config=0x04,
	.parent_child_config=0x0c,
	.irq_enable=0x00,
	.irq_status=0x04,
	.irq_clear=0x08,
	.wait_for_completion=0x10,
	.control=0x14,
	.status=0x18,
	.command_enable=0x1c,
	.command_msgid=0x30,
	.command_address=0x34,
	.command_data=0x38,
	.command_status=0x3c,
};

const rpmh_register_layout rpmh_layout_v3={
	.tcs_stride=672,
	.command_stride=24,
	.solver_config=0x04,
	.parent_child_config=0x0c,
	.irq_enable=0x00,
	.irq_status=0x04,
	.irq_clear=0x08,
	.wait_for_completion=0x20,
	.control=0x24,
	.status=0x28,
	.command_enable=0x2c,
	.command_msgid=0x34,
	.command_address=0x38,
	.command_data=0x3c,
	.command_status=0x40,
};

static spinlock rpmh_registry_lock=spinlock_initiator;
static rpmh_rsc*rpmh_controllers;

uint32_t rpmh_read(rpmh_rsc*rsc,size_t offset){
	return mmio_read32(rsc->base+offset);
}

static size_t rpmh_tcs_reg_offset(rpmh_rsc*rsc,unsigned tcs,unsigned reg){
	return rsc->tcs_stride*tcs+reg;
}

static size_t rpmh_tcs_cmd_offset(
	rpmh_rsc*rsc,unsigned tcs,unsigned command,unsigned reg
){
	return rpmh_tcs_reg_offset(rsc,tcs,reg)+
		rsc->registers->command_stride*command;
}

int rpmh_tcs_checked_write(rpmh_rsc*rsc,size_t offset,uint32_t value){
	if(unlikely(!rsc||!rsc->tcs_base))return EINVAL;
	if(unlikely(offset>rsc->tcs_size||sizeof(value)>rsc->tcs_size-offset))return ERANGE;
	mmio_write32(rsc->tcs_base+offset,value);
	return 0;
}

static int rpmh_tcs_checked_read(rpmh_rsc*rsc,size_t offset,uint32_t*value){
	if(unlikely(!rsc||!rsc->tcs_base||!value))return EINVAL;
	if(unlikely(offset>rsc->tcs_size||sizeof(*value)>rsc->tcs_size-offset))return ERANGE;
	*value=mmio_read32(rsc->tcs_base+offset);
	return 0;
}

static int rpmh_tcs_write_sync(rpmh_rsc*rsc,size_t offset,uint32_t value){
	uint32_t readback;
	int r;
	if((r=rpmh_tcs_checked_write(rsc,offset,value))!=0)return r;
	for(unsigned i=0;i<100000U;i++){
		if((r=rpmh_tcs_checked_read(rsc,offset,&readback))!=0)return r;
		if(readback==value)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

device_mem*rpmh_resource_by_name(device*dev,const char*name){
	fdt tree;
	device_mem*resource;
	int index;
	if(!dev||!name||!(tree=of_node_get_fdt(&dev->of))||(index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name))<0)return NULL;
	resource=dev->res;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static bool rpmh_node_within(of_node*node,of_node*ancestor){
	fdt tree=of_node_get_fdt(node);
	int offset;
	if(!tree||tree!=of_node_get_fdt(ancestor))return false;
	for(offset=node->node;offset>=0;offset=of_parent_offset(tree,offset))
		if(offset==ancestor->node)return true;
	return false;
}

static rpmh_rsc*rpmh_find_for_client(device*client){
	of_phandle_args mailbox;
	rpmh_rsc*rsc;
	device*ancestor;
	spinlock_lock(&rpmh_registry_lock);
	for(ancestor=client;ancestor;ancestor=ancestor->parent){
		rpmh_rsc*first=NULL;
		for(rsc=rpmh_controllers;rsc;rsc=rsc->next){
			if(!rsc->registered||rsc->dev!=ancestor)continue;
			/* An RSC with several DRVs serves each client through the drv@N it sits in. */
			if(rpmh_node_within(&client->of,&rsc->drv))break;
			if(!first)first=rsc;
		}
		if(!rsc)rsc=first;
		if(rsc){
			rsc->active_users++;
			goto found;
		}
	}
	spinlock_unlock(&rpmh_registry_lock);
	if(rsc)return rsc;
	fdt tree=of_node_get_fdt(&client->of);
	int index=tree?fdt_stringlist_search(tree,client->of.node,"mbox-names","apps_rsc"):-1;
	if(of_parse_phandle_with_args(&client->of,"mboxes","#mbox-cells",index>=0?index:0,&mailbox)!=0)return NULL;
	spinlock_lock(&rpmh_registry_lock);
	for(rsc=rpmh_controllers;rsc;rsc=rsc->next)if(
		rsc->registered&&rsc->dev->of.node==mailbox.node.node&&
		of_node_get_fdt(&rsc->dev->of)==of_node_get_fdt(&mailbox.node)
	){
		rsc->active_users++;
		break;
	}
	spinlock_unlock(&rpmh_registry_lock);
	return rsc;
found:
	spinlock_unlock(&rpmh_registry_lock);
	return rsc;
}

static void rpmh_put_controller(rpmh_rsc*rsc){
	if(!rsc)return;
	spinlock_lock(&rpmh_registry_lock);
	if(rsc->active_users)rsc->active_users--;
	spinlock_unlock(&rpmh_registry_lock);
}

bool qcom_rpmh_client_dormant(device*client){
	rpmh_rsc*rsc;
	bool dormant;
	int saved=errno;
	if(!client)return false;
	rsc=rpmh_find_for_client(client);
	dormant=rsc&&rsc->owner&&!__atomic_load_n(&rsc->owner->started,__ATOMIC_ACQUIRE);
	rpmh_put_controller(rsc);
	errno=saved;
	return dormant;
}

static rpmh_rsc*rpmh_get_for_client(device*client){
	rpmh_rsc*rsc=rpmh_find_for_client(client);
	int r=EPROBE_DEFER;
	if(!rsc){errno=r;return NULL;}
	if(rsc->owner&&rsc->dev->status!=DEVICE_STARTED)goto fail;
	if((r=rpmh_rsc_start(rsc))!=0)goto fail;
	return rsc;
fail:
	rpmh_put_controller(rsc);
	errno=r;
	return NULL;
}

int qcom_rpmh_trace_bcm(device*client,const char*name,uint32_t address){
	typedef struct sample{unsigned tcs,slot;uint32_t enable,data;}sample;
	sample samples[RPMH_MAX_TCS];
	rpmh_rsc*rsc=rpmh_get_for_client(client);
	size_t count=0;
	int r=0;
	if(!rsc)return errno?:EPROBE_DEFER;
	uintn_t flags=spinlock_lock_irqsave(&rsc->lock);
	for(unsigned tcs=0;tcs<rsc->total_tcs;tcs++){
		uint32_t enable;
		if((r=rpmh_tcs_checked_read(rsc,rpmh_tcs_reg_offset(rsc,tcs,rsc->registers->command_enable),&enable))!=0)break;
		for(unsigned slot=0;slot<RPMH_MAX_COMMANDS;slot++)if(enable&BIT(slot)){
			uint32_t addr,data;
			if((r=rpmh_tcs_checked_read(rsc,rpmh_tcs_cmd_offset(rsc,tcs,slot,rsc->registers->command_address),&addr))!=0)break;
			if(addr!=address)continue;
			if((r=rpmh_tcs_checked_read(rsc,rpmh_tcs_cmd_offset(rsc,tcs,slot,rsc->registers->command_data),&data))!=0)break;
			if(count<ARRAY_SIZE(samples))samples[count++]=(sample){tcs,slot,enable,data};
		}
		if(r)break;
	}
	spinlock_unlock_irqrestore(&rsc->lock,flags);
	if(!r){
		dev_debug(client,"BCM %s address %#x TCS staging snapshot: %zu matches (not live aggregate votes)",name,address,count);
		for(size_t i=0;i<count;i++)dev_debug(client,"BCM %s TCS %u slot %u enable %#x data %#x",
			name,samples[i].tcs,samples[i].slot,samples[i].enable,samples[i].data);
	}
	rpmh_put_controller(rsc);
	return r;
}

int rpmh_register_controller(rpmh_rsc*rsc){
	rpmh_rsc*it;
	if(unlikely(!rsc||!rsc->dev))return EINVAL;
	spinlock_lock(&rpmh_registry_lock);
	for(it=rpmh_controllers;it;it=it->next)
		if(it==rsc||(it->dev==rsc->dev&&it->driver_id==rsc->driver_id))break;
	if(it){
		spinlock_unlock(&rpmh_registry_lock);
		return EEXIST;
	}
	rsc->next=rpmh_controllers;
	rpmh_controllers=rsc;
	rsc->registered=true;
	spinlock_unlock(&rpmh_registry_lock);
	return 0;
}

int rpmh_unregister_controller(rpmh_rsc*rsc){
	rpmh_rsc**at;
	int r=0;
	if(unlikely(!rsc))return EINVAL;
	spinlock_lock(&rpmh_registry_lock);
	for(at=&rpmh_controllers;*at&&*at!=rsc;at=&(*at)->next);
	if(!*at)r=ENOENT;
	else if(rsc->active_users)r=EBUSY;
	else{
		*at=rsc->next;
		rsc->next=NULL;
		rsc->registered=false;
	}
	spinlock_unlock(&rpmh_registry_lock);
	return r;
}

static int rpmh_set_trigger(rpmh_rsc*rsc,unsigned tcs,bool trigger){
	size_t offset=rpmh_tcs_reg_offset(rsc,tcs,rsc->registers->control);
	uint32_t value;
	int r;
	if((r=rpmh_tcs_checked_read(rsc,offset,&value))!=0)return r;
	value&=~RPMH_TCS_AMC_TRIGGER;
	if((r=rpmh_tcs_write_sync(rsc,offset,value))!=0)return r;
	value&=~RPMH_TCS_AMC_ENABLE;
	if((r=rpmh_tcs_write_sync(rsc,offset,value))!=0)return r;
	if(!trigger)return 0;
	if((r=rpmh_tcs_write_sync(rsc,offset,RPMH_TCS_AMC_ENABLE))!=0)return r;
	return rpmh_tcs_checked_write(rsc,offset,RPMH_TCS_AMC_ENABLE|RPMH_TCS_AMC_TRIGGER);
}

static int rpmh_program_commands(
	rpmh_rsc*rsc,unsigned tcs,unsigned first,const qcom_rpmh_command*commands,size_t count,bool request_response
){
	size_t offset;
	uint32_t enabled=0,existing,msgid;
	int r;
	if(unlikely(!commands||!count||count>QCOM_RPMH_MAX_PAYLOAD||first+count>RPMH_MAX_COMMANDS))return EINVAL;
	for(size_t i=0;i<count;i++){
		unsigned command=first+(unsigned)i;
		msgid=RPMH_CMD_MSGID_LEN|RPMH_CMD_MSGID_WRITE;
		if(request_response||commands[i].wait)msgid|=RPMH_CMD_MSGID_RESP_REQ;
		offset=rpmh_tcs_cmd_offset(rsc,tcs,command,rsc->registers->command_msgid);
		if((r=rpmh_tcs_checked_write(rsc,offset,msgid))!=0)return r;
		offset=rpmh_tcs_cmd_offset(rsc,tcs,command,rsc->registers->command_address);
		if((r=rpmh_tcs_checked_write(rsc,offset,commands[i].address))!=0)return r;
		offset=rpmh_tcs_cmd_offset(rsc,tcs,command,rsc->registers->command_data);
		if((r=rpmh_tcs_checked_write(rsc,offset,commands[i].data))!=0)return r;
		enabled|=BIT(command);
	}
	offset=rpmh_tcs_reg_offset(rsc,tcs,rsc->registers->command_enable);
	if((r=rpmh_tcs_checked_read(rsc,offset,&existing)))return r;
	return rpmh_tcs_checked_write(rsc,offset,existing|enabled);
}

static bool rpmh_commands_complete(rpmh_rsc*rsc,unsigned tcs,size_t count){
	size_t offset;
	uint32_t status;
	for(unsigned command=0;command<count;command++){
		offset=rpmh_tcs_cmd_offset(rsc,tcs,command,rsc->registers->command_status);
		if(rpmh_tcs_checked_read(rsc,offset,&status)!=0)return false;
		if(!(status&RPMH_CMD_STATUS_COMPLETE))return false;
	}
	return true;
}

static int rpmh_wait_for_tcs(rpmh_rsc*rsc,unsigned tcs,size_t count){
	uint32_t status;
	bool timed=timer_is_initialized();
	uint64_t started=timed?timer_read_milliseconds():0;
	for(unsigned i=0;i<1000000U;i++){
		if(rpmh_tcs_checked_read(rsc,rsc->registers->irq_status,&status)==0&&(status&BIT(tcs)))return 0;
		if(rpmh_commands_complete(rsc,tcs,count))return 0;
		if(timed&&timer_read_milliseconds()-started>=10U)break;
		cpu_relax();
	}
	if(__atomic_fetch_add(&rsc->timeouts,1,__ATOMIC_RELAXED)<8U)log_warn("TCS %u: no completion for %zu commands",tcs,count);
	return ETIMEDOUT;
}

static int rpmh_check_inflight(rpmh_rsc*rsc,rpmh_tcs_group*group,
	const qcom_rpmh_command*commands,size_t count){
	uint32_t enabled;
	size_t offset;
	int r;

	for(unsigned int i=0;i<group->count;i++){
		unsigned int tcs=group->offset+i;

		if(!(rsc->tcs_in_use&BIT(tcs)))continue;
		offset=rpmh_tcs_reg_offset(rsc,tcs,rsc->registers->command_enable);
		if((r=rpmh_tcs_checked_read(rsc,offset,&enabled))!=0)return r;
		for(unsigned int slot=0;slot<group->commands_per_tcs;slot++){
			uint32_t address;

			if(!(enabled&BIT(slot)))continue;
			offset=rpmh_tcs_cmd_offset(rsc,tcs,slot,rsc->registers->command_address);
			if((r=rpmh_tcs_checked_read(rsc,offset,&address))!=0)return r;
			for(size_t command=0;command<count;command++)
				if(qcom_cmd_db_match_resource_addr(commands[command].address,address))
					return EBUSY;
		}
	}
	return 0;
}

static int rpmh_send_active(
	rpmh_rsc*rsc,const qcom_rpmh_command*commands,size_t count
){
	rpmh_tcs_group*group=&rsc->groups[RPMH_ACTIVE_TCS];
	size_t enable_offset;
	bool borrowed=false;
	unsigned tcs=UINT_MAX;
	int r;
	if(!group->count)group=&rsc->groups[RPMH_WAKE_TCS];
	if(unlikely(!group->count||count>group->commands_per_tcs))return ENOSPC;
	spinlock_lock(&rsc->lock);
	if((r=rpmh_check_inflight(rsc,group,commands,count))!=0){
		spinlock_unlock(&rsc->lock);
		return r;
	}
	for(unsigned i=0;i<group->count;i++){
		unsigned candidate=group->offset+i;
		if(!(rsc->tcs_in_use&BIT(candidate))){
			tcs=candidate;
			break;
		}
	}
	if(tcs==UINT_MAX){
		spinlock_unlock(&rsc->lock);
		return EBUSY;
	}
	rsc->tcs_in_use|=BIT(tcs);
	borrowed=group->type==RPMH_WAKE_TCS;
	if(borrowed)rsc->dirty=true;
	spinlock_unlock(&rsc->lock);
	enable_offset=rpmh_tcs_reg_offset(rsc,tcs,rsc->registers->command_enable);
	r=rpmh_tcs_checked_write(rsc,enable_offset,0);
	if(!r)r=rpmh_program_commands(rsc,tcs,0,commands,count,true);
	if(!r)r=rpmh_set_trigger(rsc,tcs,true);
	if(!r)r=rpmh_wait_for_tcs(rsc,tcs,count);
	(void)rpmh_set_trigger(rsc,tcs,false);
	(void)rpmh_tcs_checked_write(rsc,enable_offset,0);
	(void)rpmh_tcs_checked_write(rsc,rsc->registers->irq_clear,BIT(tcs));
	spinlock_lock(&rsc->lock);
	rsc->tcs_in_use&=~BIT(tcs);
	if(borrowed)rsc->dirty=true;
	spinlock_unlock(&rsc->lock);
	return r;
}

static int rpmh_invalidate_static_locked(rpmh_rsc *rsc)
{
	int r;

	if (rsc->tcs_in_use)
		return EBUSY;
	for (unsigned int state = RPMH_SLEEP_TCS; state <= RPMH_WAKE_TCS; state++) {
		rpmh_tcs_group *group = &rsc->groups[state];

		for (unsigned int index = 0; index < group->count; index++) {
			size_t offset = rpmh_tcs_reg_offset(rsc, group->offset + index,
							rsc->registers->command_enable);

			if ((r = rpmh_tcs_write_sync(rsc, offset, 0)))
				return r;
		}
	}
	for (unsigned int state = RPMH_SLEEP_TCS; state <= RPMH_WAKE_TCS; state++)
		rsc->groups[state].slots = 0;
	for (unsigned int index = 0; index < RPMH_CACHE_ENTRIES; index++)
		rsc->cache[index].slot = UINT8_MAX;
	for (unsigned int index = 0; index < RPMH_BATCH_ENTRIES; index++)
		rsc->batches[index].sent = false;
	return 0;
}

static int rpmh_program_batch_locked(rpmh_rsc *rsc, qcom_rpmh_state state,
				      const qcom_rpmh_command *commands, size_t count)
{
	rpmh_tcs_group *group = &rsc->groups[state];
	unsigned int capacity = group->count * group->commands_per_tcs;
	unsigned int slot, tcs, first;
	uint64_t mask;
	int r;

	if (!count || count > group->commands_per_tcs)
		return ENOSPC;
	for (slot = 0; slot + count <= capacity; slot++) {
		if (slot % group->commands_per_tcs + count > group->commands_per_tcs)
			continue;
		mask = ((1ULL << count) - 1) << slot;
		if (!(group->slots & mask))
			break;
	}
	if (slot + count > capacity)
		return ENOSPC;
	tcs = group->offset + slot / group->commands_per_tcs;
	first = slot % group->commands_per_tcs;
	if ((r = rpmh_program_commands(rsc, tcs, first, commands, count,
				       state == QCOM_RPMH_WAKE_ONLY_STATE)))
		return r;
	group->slots |= mask;
	return 0;
}

static int rpmh_program_static_locked(rpmh_rsc *rsc,
				      qcom_rpmh_state state,
				      const qcom_rpmh_command *commands,
				      size_t count, bool batch)
{
	rpmh_tcs_group*group=&rsc->groups[state];
	rpmh_cache_entry*cached;
	size_t offset;
	uint32_t enabled,msgid;
	unsigned capacity,slot,tcs,command;
	int r=0;
	if(unlikely(state>QCOM_RPMH_WAKE_ONLY_STATE||!group->count||count>QCOM_RPMH_MAX_PAYLOAD))return EINVAL;
	if(batch)return rpmh_program_batch_locked(rsc,state,commands,count);
	capacity=group->count*group->commands_per_tcs;
	for(size_t i=0;i<count;i++){
		bool allocated=false;
		cached=rpmh_cache_find(rsc,state,commands[i].address);
		if(cached&&cached->slot!=UINT8_MAX)slot=cached->slot;
		else{
			for(slot=0;slot<capacity;slot++)if(!(group->slots&BIT(slot)))break;
			if(slot>=capacity||(!cached&&(cached=rpmh_cache_alloc(rsc))==NULL)){
				r=ENOSPC;
				break;
			}
			group->slots|=BIT(slot);
			if(!cached->valid)*cached=(rpmh_cache_entry){
				.address=commands[i].address,
				.state=(uint8_t)state,
			};
			cached->slot=(uint8_t)slot;
			allocated=true;
		}
		tcs=group->offset+slot/group->commands_per_tcs;
		command=slot%group->commands_per_tcs;
		msgid=RPMH_CMD_MSGID_LEN|RPMH_CMD_MSGID_WRITE;
		if(state==QCOM_RPMH_WAKE_ONLY_STATE||commands[i].wait)
			msgid|=RPMH_CMD_MSGID_RESP_REQ;
		offset=rpmh_tcs_cmd_offset(rsc,tcs,command,rsc->registers->command_msgid);
		if((r=rpmh_tcs_checked_write(rsc,offset,msgid))!=0)goto rollback_slot;
		offset=rpmh_tcs_cmd_offset(rsc,tcs,command,rsc->registers->command_address);
		if((r=rpmh_tcs_checked_write(rsc,offset,commands[i].address))!=0)goto rollback_slot;
		offset=rpmh_tcs_cmd_offset(rsc,tcs,command,rsc->registers->command_data);
		if((r=rpmh_tcs_checked_write(rsc,offset,commands[i].data))!=0)goto rollback_slot;
		offset=rpmh_tcs_reg_offset(rsc,tcs,rsc->registers->command_enable);
		if((r=rpmh_tcs_checked_read(rsc,offset,&enabled))!=0)goto rollback_slot;
		if((r=rpmh_tcs_checked_write(rsc,offset,enabled|BIT(command)))!=0)goto rollback_slot;
		cached->data = commands[i].data;
		cached->valid=true;
		continue;
	rollback_slot:
		if(allocated){
			group->slots&=~BIT(slot);
			cached->slot=UINT8_MAX;
		}
		break;
	}
	return r;
}

static int rpmh_program_static(rpmh_rsc *rsc, qcom_rpmh_state state,
			       const qcom_rpmh_command *commands,
			       size_t count, bool batch)
{
	int r;

	spinlock_lock(&rsc->lock);
	r = rpmh_program_static_locked(rsc, state, commands, count, batch);
	spinlock_unlock(&rsc->lock);
	return r;
}

int qcom_rpmh_write(
	device*client,qcom_rpmh_state state,const qcom_rpmh_command*commands,size_t count
){
	rpmh_rsc*rsc;
	int r;
	if(unlikely(!client||!commands||!count||count>QCOM_RPMH_MAX_PAYLOAD||state>QCOM_RPMH_ACTIVE_ONLY_STATE))RET(EINVAL);
	if(!(rsc=rpmh_get_for_client(client)))RET(errno?:EPROBE_DEFER);
	r=state==QCOM_RPMH_ACTIVE_ONLY_STATE?
		rpmh_send_active(rsc,commands,count):
		rpmh_program_static(rsc, state, commands, count, false);
	if (!r && state != QCOM_RPMH_ACTIVE_ONLY_STATE) {
		spinlock_lock(&rsc->lock);
		rsc->dirty = true;
		spinlock_unlock(&rsc->lock);
	}
	rpmh_put_controller(rsc);
	return r;
}

int qcom_rpmh_write_async(
	device*client,qcom_rpmh_state state,const qcom_rpmh_command*commands,size_t count
){
	/* This kernel has no completion-callback workqueue yet. Completing the
	* transfer synchronously provides the same ordering and stronger lifetime
	* guarantees to callers. */
	return qcom_rpmh_write(client,state,commands,count);
}

int qcom_rpmh_write_batch(device *client, qcom_rpmh_state state,
			  const qcom_rpmh_command *commands,
			  const size_t *counts, size_t batches)
{
	rpmh_rsc *rsc;
	rpmh_batch_entry *batch;
	size_t offset = 0, free = 0;
	int r = 0;

	if (unlikely(!client || !commands || !counts || !batches ||
		     state > QCOM_RPMH_ACTIVE_ONLY_STATE))
		RET(EINVAL);
	for (size_t i = 0; i < batches; i++)
		if (!counts[i] || counts[i] > QCOM_RPMH_MAX_PAYLOAD)
			RET(EINVAL);
	rsc = rpmh_get_for_client(client);
	if (!rsc)
		RET(errno?:EPROBE_DEFER);
	if (state == QCOM_RPMH_ACTIVE_ONLY_STATE) {
		for (size_t i = 0; i < batches && !r; i++) {
			r = rpmh_send_active(rsc, commands + offset, counts[i]);
			offset += counts[i];
		}
		goto done;
	}
	spinlock_lock(&rsc->lock);
	for (unsigned int i = 0; i < RPMH_BATCH_ENTRIES; i++)
		if (!rsc->batches[i].valid)
			free++;
	if (free < batches) {
		r = ENOSPC;
		goto unlock;
	}
	for (size_t i = 0; i < batches; i++) {
		batch = rpmh_batch_alloc(rsc);
		if (!batch) {
			r = ENOSPC;
			break;
		}
		batch->state = (uint8_t)state;
		batch->count = (uint8_t)counts[i];
		memcpy(batch->commands, commands + offset,
		       counts[i] * sizeof(*commands));
		batch->valid = true;
		batch->sent = false;
		offset += counts[i];
	}
	if (!r)
		rsc->dirty = true;
unlock:
	spinlock_unlock(&rsc->lock);
done:
	rpmh_put_controller(rsc);
	return r;
}

int qcom_rpmh_flush(device *client)
{
	rpmh_rsc *rsc;
	qcom_rpmh_command command;
	int r = 0;

	if (unlikely(!client))
		RET(EINVAL);
	rsc = rpmh_get_for_client(client);
	if (!rsc)
		RET(errno?:EPROBE_DEFER);
	spinlock_lock(&rsc->lock);
	if (!rsc->dirty)
		goto done;
	if ((r = rpmh_invalidate_static_locked(rsc)))
		goto done;
	for (unsigned int i = 0; i < RPMH_BATCH_ENTRIES && !r; i++) {
		rpmh_batch_entry *batch = &rsc->batches[i];

		if (!batch->valid)
			continue;
		r = rpmh_program_static_locked(rsc,
					       (qcom_rpmh_state)batch->state,
					       batch->commands, batch->count,
					       true);
		if (!r)
			batch->sent = true;
	}
	for (unsigned int i = 0; i < RPMH_CACHE_ENTRIES && !r; i++) {
		rpmh_cache_entry *cached = &rsc->cache[i];

		if (!cached->valid || cached->batch)
			continue;
		command = (qcom_rpmh_command){
			.address = cached->address,
			.data = cached->data,
		};
		r = rpmh_program_static_locked(rsc,
					       (qcom_rpmh_state)cached->state,
					       &command, 1, false);
	}
	if (!r)
		rsc->dirty = false;
done:
	spinlock_unlock(&rsc->lock);
	rpmh_put_controller(rsc);
	return r;
}

int qcom_rpmh_invalidate(device*client){
	rpmh_rsc*rsc;
	int r=0;
	if(unlikely(!client))RET(EINVAL);
	if(!(rsc=rpmh_get_for_client(client)))RET(errno?:EPROBE_DEFER);
	spinlock_lock(&rsc->lock);
	memzero(rsc->batches, sizeof(rsc->batches));
	rsc->dirty = true;
	spinlock_unlock(&rsc->lock);
	rpmh_put_controller(rsc);
	return r;
}

int rpmh_parse_tcs_config(rpmh_rsc*rsc){
	struct{
		uint32_t type;
		uint32_t count;
	}config[RPMH_TCS_TYPE_COUNT];
	uint32_t hardware,max_tcs,ncpt;
	unsigned next=0;
	int types,r;
	if(unlikely(!rsc||!rsc->dev||!rsc->base||!rsc->tcs_base))return EINVAL;
	if(rsc->tcs_size<sizeof(uint32_t))return ERANGE;
	if(rsc->registers->parent_child_config>rsc->size||sizeof(hardware)>rsc->size-rsc->registers->parent_child_config)return ERANGE;
	hardware=rpmh_read(rsc,rsc->registers->parent_child_config);
	max_tcs=(hardware>>(RPMH_DRV_NUM_TCS_SHIFT*rsc->driver_id))&
		RPMH_DRV_NUM_TCS_MASK;
	ncpt=(hardware>>RPMH_DRV_NCPT_SHIFT)&RPMH_DRV_NCPT_MASK;
	if(!max_tcs||max_tcs>RPMH_MAX_TCS||!ncpt||ncpt>RPMH_MAX_COMMANDS)
		return ERANGE;
	/* Downstream adds a fast-path TCS type; its slots are reserved but never used here. */
	types=of_count_u32(&rsc->channel,"qcom,tcs-config");
	if(types!=(int)(RPMH_FAST_PATH_TCS*2U)&&types!=(int)(RPMH_TCS_TYPE_COUNT*2U))return EINVAL;
	types/=2;
	for(unsigned i=0;i<(unsigned)types;i++){
		r=of_read_u32_index(&rsc->channel,"qcom,tcs-config",i*2,&config[i].type);
		if(r)return EINVAL;
		r=of_read_u32_index(&rsc->channel,"qcom,tcs-config",i*2+1,&config[i].count);
		if(r||config[i].type>=RPMH_TCS_TYPE_COUNT||config[i].count>RPMH_MAX_TCS_PER_TYPE)return EINVAL;
	}
	for(unsigned i=0;i<(unsigned)types;i++){
		rpmh_tcs_group*group=&rsc->groups[config[i].type];
		if(group->commands_per_tcs)return EEXIST;
		group->type=(uint8_t)config[i].type;
		group->count=(uint8_t)config[i].count;
		group->commands_per_tcs=(uint8_t)ncpt;
		if(!group->count||group->type==RPMH_CONTROL_TCS)continue;
		if(next+group->count>max_tcs)return ERANGE;
		group->offset=(uint8_t)next;
		next+=group->count;
	}
	rsc->total_tcs=(uint8_t)next;
	if(!rsc->groups[RPMH_ACTIVE_TCS].count&&!rsc->groups[RPMH_WAKE_TCS].count)return ENODEV;
	if(
		rsc->total_tcs&&
		rpmh_tcs_cmd_offset(
			rsc,rsc->total_tcs-1,ncpt-1,
			rsc->registers->command_status
		)>rsc->tcs_size-sizeof(uint32_t)
	)return ERANGE;
	return 0;
}
