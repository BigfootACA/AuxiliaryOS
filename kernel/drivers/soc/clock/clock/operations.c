#include"clock-core.h"
#include<kernel/task/task-api.h>

static bool hw_unprepare(clk_hw*hw,clk*clock);
static bool hw_disable(clk_hw*hw,clk*clock);

static void hw_state_changed_locked(clk_hw*hw){
	hw->state_generation++;
}

static void hw_transition_begin_locked(clk_hw*hw,task*owner,bool enable){
	hw->transition_pending=true;
	hw->transition_enable=enable;
	hw->transition_disable_pending=false;
	hw->transition_unprepare_pending=false;
	hw->transition_owner=owner;
	hw_state_changed_locked(hw);
}

static void hw_transition_end_locked(clk_hw*hw){
	hw->transition_pending=false;
	hw->transition_enable=false;
	hw->transition_disable_pending=false;
	hw->transition_unprepare_pending=false;
	hw->transition_owner=NULL;
	hw_state_changed_locked(hw);
}

static bool hw_transition_warn_locked(bool*warned){
	if(*warned)return false;
	*warned=true;
	return true;
}

/* A provider may sleep or reenter the clock API during a first/last transition. */
static int hw_transition_wait(clk_hw*hw){
	task*current=task_current();
	for(;;){
		task*owner;
		bool pending;
		spinlock_lock(&clock_lock);
		pending=hw->transition_pending;
		owner=hw->transition_owner;
		spinlock_unlock(&clock_lock);
		if(!pending)return 0;
		if(!current||owner==current||!sched_can_block())return EBUSY;
		task_yield_if_safe();
	}
}

int clk_set_defaults_node(device*dev,of_node*node,bool clk_supplier){
	clk_parent_assignment*parents=NULL;
	clk_rate_assignment*rates=NULL;
	size_t parent_count=0,rate_count=0;
	bool skip=false;
	int r;
	if(unlikely(!dev||!node))RET(EINVAL);
	r=clk_collect_parent_assignments(
		dev,
		node,
		clk_supplier,
		&parents,
		&parent_count,
		&skip
	);
	if(r)return r;
	if(!skip){
		r=clk_collect_rate_assignments(
			dev,
			node,
			clk_supplier,
			&rates,
			&rate_count,
			&skip
		);
	}
	if(r){
		clk_release_parent_assignments(parents,parent_count);
		return r;
	}
	if(skip){
		clk_release_parent_assignments(parents,parent_count);
		clk_release_rate_assignments(rates,rate_count);
		return 0;
	}
	for(size_t i=0;i<parent_count;i++){
		r=clk_set_parent(parents[i].clock,parents[i].parent->hw);
		if(r)dev_warn(dev,"failed to set assigned clock %u parent: %s",parents[i].index,strerror(r));
	}
	for(size_t i=0;i<rate_count;i++){
		r=clk_set_rate(rates[i].clock,rates[i].rate);
		if(r)dev_warn(dev,"failed to set assigned clock %u rate: %s",rates[i].index,strerror(r));
	}
	clk_release_parent_assignments(parents,parent_count);
	clk_release_rate_assignments(rates,rate_count);
	return 0;
}

int clk_set_defaults(device*dev,bool clk_supplier){
	if(unlikely(!dev))RET(EINVAL);
	return clk_set_defaults_node(dev,&dev->of,clk_supplier);
}

static int hw_prepare(clk_hw*hw,clk*clock){
	int r=0;
	clk_hw*parent;
	task*current;
	bool first;
	if(unlikely(!hw))return EINVAL;
	current=task_current();
	for(;;){
		if((r=hw_transition_wait(hw))!=0)return r;
		spinlock_lock(&clock_lock);
		if(hw->transition_pending){
			spinlock_unlock(&clock_lock);
			continue;
		}
		first=hw->prepare_count++==0;
		if(clock)clock->prepare_count++;
		if(first)hw_transition_begin_locked(hw,current,false);
		else hw_state_changed_locked(hw);
		spinlock_unlock(&clock_lock);
		break;
	}
	if(!first){
		clk_bus_changed(hw);
		return 0;
	}
	parent=hw_parent(hw);
	if (hw->num_parents && !parent && clk_hw_boot_protected(hw)) {
		r = EPROBE_DEFER;
		goto out;
	}
	if(parent&&(r=hw_prepare(parent,NULL))!=0)goto out;
	if(hw->ops&&hw->ops->prepare&&(r=hw->ops->prepare(hw))!=0){
		if(parent)hw_unprepare(parent,NULL);
		goto out;
	}
	out:
	spinlock_lock(&clock_lock);
	if(r&&hw->prepare_count)hw->prepare_count--;
	if(r&&clock&&clock->prepare_count)clock->prepare_count--;
	hw_transition_end_locked(hw);
	spinlock_unlock(&clock_lock);
	if(!r)clk_bus_changed(hw);
	return r;
}

static bool hw_unprepare(clk_hw*hw,clk*clock){
	clk_hw*parent;
	task*current;
	bool can_block,warn;
	if(!hw)return true;
	current=task_current();
	for(;;){
		can_block=sched_can_block();
		spinlock_lock(&clock_lock);
		if(clock&&!clock->prepare_count){
			spinlock_unlock(&clock_lock);
			return true;
		}
		if(!hw->prepare_count){
			if(clock&&clock->prepare_count)clock->prepare_count--;
			spinlock_unlock(&clock_lock);
			return true;
		}
		if(hw->transition_pending){
			if(!can_block&&hw->transition_enable&&hw->transition_owner!=current){
				if(hw->prepare_count>1){
					hw->prepare_count--;
					if(clock)clock->prepare_count--;
					hw_state_changed_locked(hw);
					spinlock_unlock(&clock_lock);
					clk_bus_changed(hw);
					return true;
				}
				if(hw->prepare_count==1&&hw->transition_disable_pending){
					hw->transition_unprepare_pending=true;
					if(clock)clock->prepare_count--;
					spinlock_unlock(&clock_lock);
					return true;
				}
			}
			if(hw->transition_owner==current){
				warn=hw_transition_warn_locked(&hw->transition_unprepare_warned);
				spinlock_unlock(&clock_lock);
				if(warn)log_warn("clock %s unprepare refused during transition",hw->name?:"<unnamed>");
				return false;
			}
			if(!can_block){
				warn=hw_transition_warn_locked(&hw->transition_unprepare_warned);
				spinlock_unlock(&clock_lock);
				if(warn)log_warn("clock %s unprepare refused during transition",hw->name?:"<unnamed>");
				return false;
			}
			spinlock_unlock(&clock_lock);
			task_yield_if_safe();
			continue;
		}
		if(hw->prepare_count>1){
			hw->prepare_count--;
			if(clock)clock->prepare_count--;
			hw_state_changed_locked(hw);
			spinlock_unlock(&clock_lock);
			clk_bus_changed(hw);
			return true;
		}
		hw_transition_begin_locked(hw,current,false);
		if(clock)clock->prepare_count--;
		spinlock_unlock(&clock_lock);
		break;
	}
	if (!clk_hw_boot_protected(hw) && hw->ops && hw->ops->unprepare)
		hw->ops->unprepare(hw);
	parent=hw_parent(hw);
	if(parent)(void)hw_unprepare(parent,NULL);
	spinlock_lock(&clock_lock);
	if(hw->prepare_count)hw->prepare_count--;
	hw_transition_end_locked(hw);
	spinlock_unlock(&clock_lock);
	clk_bus_changed(hw);
	return true;
}

int clk_prepare(clk*clock){
	int r;

	if (!clock || !clock->hw)
		return SETERR(EINVAL);
	r = clk_boot_handoff_ready(clock->hw);
	if (r)
		return r;
	return hw_prepare(clock->hw,clock);
}
void clk_unprepare(clk*clock){
	if (!clock)
		return;
	(void)hw_unprepare(clock->hw,clock);
}

static int hw_enable(clk_hw*hw,clk*clock){
	int r=0;
	clk_hw*parent;
	task*current;
	bool first,parent_enabled=false,disable=false,unprepare=false;
	if(unlikely(!hw))return EINVAL;
	current=task_current();
	for(;;){
		if((r=hw_transition_wait(hw))!=0)return r;
		spinlock_lock(&clock_lock);
		if(hw->transition_pending){
			spinlock_unlock(&clock_lock);
			continue;
		}
		first=hw->enable_count++==0;
		if(clock)clock->enable_count++;
		if(first){
			hw_transition_begin_locked(hw,current,true);
		}else hw_state_changed_locked(hw);
		spinlock_unlock(&clock_lock);
		break;
	}
	if(!first){
		clk_bus_changed(hw);
		return 0;
	}
	parent=hw_parent(hw);
	if (hw->num_parents && !parent && clk_hw_boot_protected(hw)) {
		r = EPROBE_DEFER;
		goto out;
	}
	if(parent&&(r=hw_enable(parent,NULL))!=0)goto out;
	parent_enabled=parent!=NULL;
	if(hw->ops&&hw->ops->enable&&(r=hw->ops->enable(hw))!=0){
		if(parent_enabled){
			hw_disable(parent,NULL);
			parent_enabled=false;
		}
		goto out;
	}
	out:
	/* Drain a last-reference release before waking transition waiters. */
	spinlock_lock(&clock_lock);
	if(r&&hw->enable_count)hw->enable_count--;
	if(r&&clock&&clock->enable_count)clock->enable_count--;
	disable=!r&&hw->transition_disable_pending;
	unprepare=hw->transition_unprepare_pending;
	if(disable&&hw->enable_count)hw->enable_count--;
	if(unprepare&&hw->prepare_count)hw->prepare_count--;
	hw->transition_disable_pending=false;
	hw->transition_unprepare_pending=false;
	if(disable||unprepare)hw->transition_enable=false;
	else hw_transition_end_locked(hw);
	if(disable||unprepare)hw_state_changed_locked(hw);
	spinlock_unlock(&clock_lock);
	if(disable){
		if(!clk_hw_boot_protected(hw)&&hw->ops&&hw->ops->disable)
			hw->ops->disable(hw);
		if(parent_enabled){
			hw_disable(parent,NULL);
			parent_enabled=false;
		}
	}
	if(unprepare){
		if(!clk_hw_boot_protected(hw)&&hw->ops&&hw->ops->unprepare)
			hw->ops->unprepare(hw);
		if(parent)hw_unprepare(parent,NULL);
	}
	if(disable||unprepare){
		spinlock_lock(&clock_lock);
		hw_transition_end_locked(hw);
		spinlock_unlock(&clock_lock);
	}
	r=!r&&disable?ECANCELED:r;
	if(!r||r==ECANCELED)clk_bus_changed(hw);
	return r;
}

static bool hw_disable(clk_hw*hw,clk*clock){
	clk_hw*parent;
	task*current;
	bool can_block,warn;
	if(!hw)return true;
	current=task_current();
	for(;;){
		can_block=sched_can_block();
		spinlock_lock(&clock_lock);
		if(clock&&!clock->enable_count){
			spinlock_unlock(&clock_lock);
			return true;
		}
		if(!hw->enable_count){
			if(clock&&clock->enable_count)clock->enable_count--;
			spinlock_unlock(&clock_lock);
			return true;
		}
		if(hw->transition_pending){
			if(!can_block&&hw->transition_enable&&
			   hw->enable_count==1&&hw->transition_owner!=current){
				hw->transition_disable_pending=true;
				if(clock)clock->enable_count--;
				spinlock_unlock(&clock_lock);
				return true;
			}
			if(hw->transition_owner==current){
				warn=hw_transition_warn_locked(&hw->transition_disable_warned);
				spinlock_unlock(&clock_lock);
				if(warn)log_warn("clock %s disable refused during transition",hw->name?:"<unnamed>");
				return false;
			}
			if(!can_block){
				warn=hw_transition_warn_locked(&hw->transition_disable_warned);
				spinlock_unlock(&clock_lock);
				if(warn)log_warn("clock %s disable refused during transition",hw->name?:"<unnamed>");
				return false;
			}
			spinlock_unlock(&clock_lock);
			task_yield_if_safe();
			continue;
		}
		if(hw->enable_count>1){
			hw->enable_count--;
			if(clock)clock->enable_count--;
			hw_state_changed_locked(hw);
			spinlock_unlock(&clock_lock);
			clk_bus_changed(hw);
			return true;
		}
		hw_transition_begin_locked(hw,current,false);
		if(clock)clock->enable_count--;
		spinlock_unlock(&clock_lock);
		break;
	}
	if (!clk_hw_boot_protected(hw) && hw->ops && hw->ops->disable)
		hw->ops->disable(hw);
	parent=hw_parent(hw);
	if(parent)(void)hw_disable(parent,NULL);
	spinlock_lock(&clock_lock);
	if(hw->enable_count)hw->enable_count--;
	hw_transition_end_locked(hw);
	spinlock_unlock(&clock_lock);
	clk_bus_changed(hw);
	return true;
}

int clk_enable(clk*clock){
	int r;

	if (!clock || !clock->hw)
		return SETERR(EINVAL);
	r = clk_boot_handoff_ready(clock->hw);
	if (r)
		return r;
	r = hw_enable(clock->hw,clock);
	if(!r||r==ECANCELED){
		spinlock_lock(&clock_lock);
		clock->enable_failed=false;
		spinlock_unlock(&clock_lock);
	}else if(r!=EBUSY){
		spinlock_lock(&clock_lock);
		clock->enable_failed=true;
		spinlock_unlock(&clock_lock);
	}
	return r;
}
void clk_disable(clk*clock){
	if (!clock)
		return;
	if(!hw_disable(clock->hw,clock))return;
	spinlock_lock(&clock_lock);
	clock->enable_failed=false;
	spinlock_unlock(&clock_lock);
}
int clk_prepare_enable(clk*clock){
	int r;
	if((r=clk_prepare(clock))!=0)return r;
	if((r=clk_enable(clock))!=0)clk_unprepare(clock);
	return r;
}
void clk_disable_unprepare(clk*clock){
	if(!clock||!hw_disable(clock->hw,clock))return;
	spinlock_lock(&clock_lock);
	clock->enable_failed=false;
	spinlock_unlock(&clock_lock);
	(void)hw_unprepare(clock->hw,clock);
}

static int hw_disable_checked_transition(clk_hw*hw){
	unsigned count;
	task*current;
	int r=0;
	if(!hw)return 0;
	current=task_current();
	for(;;){
		if((r=hw_transition_wait(hw))!=0)return r;
		spinlock_lock(&clock_lock);
		if(hw->transition_pending){
			spinlock_unlock(&clock_lock);
			continue;
		}
		count=hw->enable_count;
		if(count>1){
			hw->enable_count--;
			hw_state_changed_locked(hw);
			spinlock_unlock(&clock_lock);
			clk_bus_changed(hw);
			return 0;
		}
		hw_transition_begin_locked(hw,current,false);
		spinlock_unlock(&clock_lock);
		break;
	}
	if(!count){
		bool quiet=true;
		if(!hw->ops||!hw->ops->disable_checked||!hw->ops->is_quiesced)goto out;
		r=hw->ops->is_quiesced(hw,&quiet);
		if(r||quiet)goto out;
		r=hw->ops->disable_checked(hw);
		goto out;
	}
	if(!clk_hw_boot_protected(hw)&&hw->ops){
		if(hw->ops->disable_checked){
			if((r=hw->ops->disable_checked(hw))!=0)goto out;
		}else if(hw->ops->disable)hw->ops->disable(hw);
	}
	r=hw_disable_checked_transition(hw_parent(hw));
out:
	spinlock_lock(&clock_lock);
	if(!r&&count==1&&hw->enable_count)hw->enable_count--;
	hw_transition_end_locked(hw);
	spinlock_unlock(&clock_lock);
	if(!r&&count)clk_bus_changed(hw);
	return r;
}

static int hw_failed_enable_cleanup_checked(clk_hw*hw){
	bool quiet=true;
	task*current;
	int r=0;
	if(!hw)return 0;
	current=task_current();
	for(;;){
		if((r=hw_transition_wait(hw))!=0)return r;
		spinlock_lock(&clock_lock);
		if(hw->transition_pending){
			spinlock_unlock(&clock_lock);
			continue;
		}
		if(hw->enable_count){
			spinlock_unlock(&clock_lock);
			return 0;
		}
		hw_transition_begin_locked(hw,current,false);
		spinlock_unlock(&clock_lock);
		break;
	}
	if(!hw->ops||!hw->ops->disable_checked||!hw->ops->is_quiesced)goto out;
	r=hw->ops->is_quiesced(hw,&quiet);
	if(r||quiet)goto out;
	r=hw->ops->disable_checked(hw);
out:
	spinlock_lock(&clock_lock);
	hw_transition_end_locked(hw);
	spinlock_unlock(&clock_lock);
	return r;
}

int clk_disable_unprepare_checked(clk*clock){
	int r;
	bool owned,failed,prepared;
	if(!clock||!clock->hw)return EINVAL;
	spinlock_lock(&clock_lock);
	owned=clock->enable_count!=0;
	failed=clock->enable_failed;
	prepared=clock->prepare_count!=0;
	spinlock_unlock(&clock_lock);
	if(failed&&!owned){
		r=hw_failed_enable_cleanup_checked(clock->hw);
		if(r)return r;
		spinlock_lock(&clock_lock);
		clock->enable_failed=false;
		spinlock_unlock(&clock_lock);
		if(prepared)clk_unprepare(clock);
		return 0;
	}
	if(!owned)return 0;
	r=hw_disable_checked_transition(clock->hw);
	if(r)return r;
	spinlock_lock(&clock_lock);
	if(clock->enable_count)clock->enable_count--;
	clock->enable_failed=false;
	spinlock_unlock(&clock_lock);
	if(prepared)clk_unprepare(clock);
	return 0;
}
int clk_is_enabled(clk*clock){
	if(unlikely(!clock||!clock->hw))RET(EINVAL);
	if(clock->hw->ops&&clock->hw->ops->is_enabled)return clock->hw->ops->is_enabled(clock->hw);
	return clock->hw->enable_count!=0;
}

int clk_is_quiesced(clk *clock, bool *quiesced)
{
	clk_hw *hw;
	bool held, result = false;
	int r;

	if (quiesced)
		*quiesced = false;
	if (!clock || !clock->hw || !quiesced)
		return EINVAL;
	hw = clock->hw;
	spinlock_lock(&clock_lock);
	held = hw->enable_count || hw->prepare_count || clk_hw_boot_protected(hw);
	spinlock_unlock(&clock_lock);
	if (held)
		return 0;
	if (hw->ops && hw->ops->is_quiesced) {
		r = hw->ops->is_quiesced(hw, &result);
		if (r)
			return r > 0 ? r : EIO;
		*quiesced = result;
		return 0;
	}
	if (!hw->ops || !hw->ops->is_enabled)
		return ENOTSUP;
	r = hw->ops->is_enabled(hw);
	if (r != 0 && r != 1)
		return r > 1 ? r : EIO;
	*quiesced = r == 0;
	return 0;
}

static uint64_t hw_get_rate(clk_hw*hw){
	uint64_t parent_rate=0;
	clk_hw*parent;
	if(!hw)return 0;
	parent=hw_parent(hw);
	if (hw->num_parents && !parent && clk_hw_boot_protected(hw)) {
		SETERR(EPROBE_DEFER);
		return 0;
	}
	if(parent)parent_rate=hw_get_rate(parent);
	if (parent && !parent_rate && clk_hw_boot_protected(hw))
		return 0;
	if(hw->ops&&hw->ops->recalc_rate)
		return hw->ops->recalc_rate(hw,parent_rate);
	return parent_rate;
}

uint64_t clk_hw_get_rate(clk_hw*hw){
	return hw_get_rate(hw);
}

uint64_t clk_get_rate(clk*clock){
	if(unlikely(!clock||!clock->hw)){
		SETERR(EINVAL);
		return 0;
	}
	return hw_get_rate(clock->hw);
}

int64_t clk_round_rate(clk*clock,uint64_t rate){
	uint64_t parent_rate;
	if(unlikely(!clock||!clock->hw))return -SETERR(EINVAL);
	parent_rate=hw_get_rate(hw_parent(clock->hw));
	if(clock->hw->ops&&clock->hw->ops->round_rate)return clock->hw->ops->round_rate(clock->hw,rate,&parent_rate);
	return (int64_t)clk_get_rate(clock);
}

/* Like Linux, do not touch running hardware that already has the rate. */
static bool hw_rate_unchanged(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	uint64_t target = rate;

	if (hw->ops && hw->ops->round_rate) {
		int64_t rounded = hw->ops->round_rate(hw, rate, &parent_rate);

		if (rounded > 0)
			target = (uint64_t)rounded;
	}
	return target && hw_get_rate(hw) == target;
}

static int hw_set_rate(clk_hw*hw,uint64_t rate){
	int r;
	uint64_t parent_rate,wanted=rate,before;
	clk_hw*parent;
	if(unlikely(!hw))return EINVAL;
	before=hw_get_rate(hw);
	parent=hw_parent(hw);
	parent_rate=hw_get_rate(parent);
	if (hw_rate_unchanged(hw, rate, parent_rate))
		return 0;
	if (clk_hw_boot_protected(hw))
		return EBUSY;
	if(hw->ops&&hw->ops->round_rate){
		uint64_t target=parent_rate;
		int64_t rounded=hw->ops->round_rate(hw,rate,&target);
		if(rounded<0)return (int)-rounded;
		rate=(uint64_t)rounded;
		if(hw->flags&CLK_SET_RATE_PARENT)wanted=target;
	}
	spinlock_lock(&clock_lock);
	hw_state_changed_locked(hw);
	spinlock_unlock(&clock_lock);
	if(hw->flags&CLK_SET_RATE_PARENT){
		if(parent&&(r=hw_set_rate(parent,wanted))!=0)goto out;
		parent_rate=hw_get_rate(parent);
	}
	if(!hw->ops||!hw->ops->set_rate){
		if((hw->flags&CLK_SET_RATE_PARENT)&&parent){
			r=0;
			goto out;
		}
		r=hw_get_rate(hw)==rate?0:ENOTSUP;
		goto out;
	}
	r=hw->ops->set_rate(hw,rate,parent_rate);
out:
	spinlock_lock(&clock_lock);
	hw_state_changed_locked(hw);
	spinlock_unlock(&clock_lock);
	if(!r&&hw_get_rate(hw)!=before)clk_bus_changed(hw);
	return r;
}

int clk_set_rate(clk*clock,uint64_t rate){
	if(unlikely(!clock||!clock->hw))RET(EINVAL);
	return hw_set_rate(clock->hw,rate);
}

int clk_get_phase(clk*clock){
	if(unlikely(!clock||!clock->hw))RET(EINVAL);
	if(!clock->hw->ops||!clock->hw->ops->get_phase)RET(ENOTSUP);
	return clock->hw->ops->get_phase(clock->hw);
}

int clk_set_phase(clk*clock,int degrees){
	if(unlikely(!clock||!clock->hw||degrees<0||degrees>=360))RET(EINVAL);
	if (clk_hw_boot_protected(clock->hw))
		return EBUSY;
	if(!clock->hw->ops||!clock->hw->ops->set_phase)RET(ENOTSUP);
	return clock->hw->ops->set_phase(clock->hw,degrees);
}

clk_hw*clk_get_parent(clk*clock){
	if(unlikely(!clock||!clock->hw)){
		SETERR(EINVAL);
		return NULL;
	}
	return hw_parent(clock->hw);
}

static int hw_parent_cycle(clk_hw*hw,clk_hw*parent){
	clk_hw*slow=parent,*fast=parent;
	while(slow){
		if(slow==hw||fast==hw)return ELOOP;
		slow=hw_parent(slow);
		if(fast)fast=hw_parent(fast);
		if(fast==hw)return ELOOP;
		if(fast)fast=hw_parent(fast);
		if(slow&&slow==fast)return ELOOP;
	}
	return 0;
}

int clk_set_parent(clk*clock,clk_hw*parent){
	int r;
	int unresolved = 0;
	unsigned i;
	task*current;
	clk_hw*hw,*old;
	bool prepared,enabled;
	if(unlikely(!clock||!(hw=clock->hw)||!parent))RET(EINVAL);
	if (clk_hw_boot_protected(hw))
		return EBUSY;
	if(!hw->ops||!hw->ops->set_parent)RET(ENOTSUP);
	if (!hw->parents)
		RET(EINVAL);
	for (i = 0; i < hw->num_parents; i++) {
		if (!hw->parents[i] && hw->ops->resolve_parent) {
			clk_hw *resolved = NULL;

			r = hw->ops->resolve_parent(hw, i, &resolved);
			if (!r)
				hw->parents[i] = resolved;
			else if (r == EPROBE_DEFER)
				unresolved = r;
		}
		if (hw->parents[i] == parent)
			break;
	}
	if (i == hw->num_parents)
		return unresolved ? unresolved : EINVAL;
	if((r=hw_parent_cycle(hw,parent))!=0)return r;
	current=task_current();
	spinlock_lock(&clock_lock);
	if(hw->transition_pending){
		spinlock_unlock(&clock_lock);
		return EBUSY;
	}
	hw_transition_begin_locked(hw,current,false);
	prepared=hw->prepare_count!=0;
	enabled=hw->enable_count!=0;
	spinlock_unlock(&clock_lock);
	old=hw_parent(hw);
	if(old==parent){
		r=0;
		goto out;
	}
	if(prepared&&(r=hw_prepare(parent,NULL))!=0)goto out;
	if(enabled&&(r=hw_enable(parent,NULL))!=0){
		if(prepared)hw_unprepare(parent,NULL);
		goto out;
	}
	if((r=hw->ops->set_parent(hw,i))!=0){
		if(enabled)hw_disable(parent,NULL);
		if(prepared)hw_unprepare(parent,NULL);
		goto out;
	}
	if(enabled&&old)hw_disable(old,NULL);
	if(prepared&&old)hw_unprepare(old,NULL);
	clk_bus_changed(hw);
	r=0;
out:
	spinlock_lock(&clock_lock);
	hw_transition_end_locked(hw);
	spinlock_unlock(&clock_lock);
	return r;
}

void*clk_get_private(clk*clock){
	return clock&&clock->hw?clock->hw->private:NULL;
}

static clock_driver*legacy_driver(device*dev){
	if(!dev||!dev->driver){
		SETERR(EINVAL);
		return NULL;
	}
	if(dev->status!=DEVICE_STARTED){
		SETERR(ESRCH);
		return NULL;
	}
	if(dev->driver->type!=DRIVER_CLOCK){
		SETERR(EBADF);
		return NULL;
	}
	return (clock_driver*)dev->driver;
}

int clock_call_enable_locked(device*dev,uint64_t id){
	clock_driver*driver=legacy_driver(dev);
	if(!driver)return errno;
	if(driver->enable)return driver->enable(dev,id);
	RET(ENOTSUP);
}

int clock_call_enable(device*dev,uint64_t id){
	return clock_call_enable_locked(dev,id);
}

int clock_call_disable_locked(device*dev,uint64_t id){
	clock_driver*driver=legacy_driver(dev);
	if(!driver)return errno;
	if(driver->disable)return driver->disable(dev,id);
	RET(ENOTSUP);
}

int clock_call_disable(device*dev,uint64_t id){
	return clock_call_disable_locked(dev,id);
}

int clock_call_get_rate_locked(device*dev,uint64_t id,uint64_t*out){
	clock_driver*driver=legacy_driver(dev);
	if(out)*out=0;
	if(!driver)return errno;
	if(driver->get_rate)return driver->get_rate(dev,id,out);
	RET(ENOTSUP);
}

int clock_call_get_rate(device*dev,uint64_t id,uint64_t*out){
	return clock_call_get_rate_locked(dev,id,out);
}

int clock_call_set_rate_locked(device*dev,uint64_t id,uint64_t input){
	clock_driver*driver=legacy_driver(dev);
	if(!driver)return errno;
	if(driver->set_rate)return driver->set_rate(dev,id,input);
	RET(ENOTSUP);
}

int clock_call_set_rate(device*dev,uint64_t id,uint64_t input){
	return clock_call_set_rate_locked(dev,id,input);
}
