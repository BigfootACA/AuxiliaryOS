/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Clock framework self-test
 *
 */

#define TAG "clock-selftest"
#include<defines.h>
#include<platform.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

extern spinlock clock_lock;

typedef struct clock_test_rate{
	clk_hw hw;
	uint64_t rate;
}clock_test_rate;

static uint64_t clock_test_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	clock_test_rate*rate=hw?hw->private:NULL;
	(void)parent_rate;
	return rate?rate->rate:0;
}

static int clock_test_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	clock_test_rate*state=hw?hw->private:NULL;
	(void)parent_rate;
	if(unlikely(!state))return EINVAL;
	state->rate=rate;
	return 0;
}

static uint64_t clock_test_parent_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}

static int64_t clock_test_round_rate(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	(void)hw;(void)parent_rate;
	return (int64_t)((rate+999999U)/1000000U*1000000U);
}

static const clk_ops clock_test_rate_ops={
	.recalc_rate=clock_test_recalc_rate,.set_rate=clock_test_set_rate,.round_rate=clock_test_round_rate,
};
static const clk_ops clock_test_parent_ops={.recalc_rate=clock_test_parent_rate};

typedef struct clock_test_shared{
	clk_hw hw;
	unsigned disables;
}clock_test_shared;

typedef struct clock_test_enable_failure{
	clk_hw hw;
	unsigned attempts;
	unsigned disables;
	int disable_error;
	bool enabled;
}clock_test_enable_failure;

static int clock_test_enable_failure_enable(clk_hw*hw){
	clock_test_enable_failure*state=hw->private;
	if(!state->attempts++)return EIO;
	state->enabled=true;
	return 0;
}

static int clock_test_enable_failure_quiesced(clk_hw*hw,bool*quiesced){
	(void)hw;
	*quiesced=false;
	return 0;
}

static int clock_test_enable_failure_disable(clk_hw*hw){
	clock_test_enable_failure*state=hw->private;
	state->disables++;
	if(state->disable_error)return state->disable_error;
	state->enabled=false;
	return 0;
}

static const clk_ops clock_test_enable_failure_ops={
	.enable=clock_test_enable_failure_enable,
	.is_quiesced=clock_test_enable_failure_quiesced,
	.disable_checked=clock_test_enable_failure_disable,
};

static int clock_test_shared_quiesced(clk_hw*hw,bool*quiesced){
	(void)hw;
	*quiesced=false;
	return 0;
}

static int clock_test_shared_disable_checked(clk_hw*hw){
	clock_test_shared*state=hw->private;
	state->disables++;
	return 0;
}

static const clk_ops clock_test_shared_ops={
	.is_quiesced=clock_test_shared_quiesced,
	.disable_checked=clock_test_shared_disable_checked,
};

typedef struct clock_test_callback{
	clk_hw hw,nested_hw;
	clk nested;
	clk*outer;
	bool lock_available,reentry_preserved;
	unsigned disables,enables,nested_disables;
}clock_test_callback;

static int clock_test_callback_nested_enable(clk_hw*hw){
	clock_test_callback*state=hw->private;
	state->enables++;
	return 0;
}

static void clock_test_callback_nested_disable(clk_hw*hw){
	clock_test_callback*state=hw->private;
	state->nested_disables++;
}

static const clk_ops clock_test_callback_nested_ops={
	.enable=clock_test_callback_nested_enable,
	.disable=clock_test_callback_nested_disable,
};

static int clock_test_callback_quiesced(clk_hw*hw,bool*quiesced){
	(void)hw;
	*quiesced=false;
	return 0;
}

static int clock_test_callback_disable_checked(clk_hw*hw){
	clock_test_callback*state=hw->private;
	int r;
	if(spinlock_trylock(&clock_lock))return EBUSY;
	spinlock_unlock(&clock_lock);
	state->lock_available=true;
	clk_disable_unprepare(state->outer);
	state->reentry_preserved=state->outer->enable_count==1&&
		state->outer->prepare_count==1;
	if((r=clk_prepare_enable(&state->nested))!=0)return r;
	clk_disable_unprepare(&state->nested);
	state->disables++;
	return 0;
}

static const clk_ops clock_test_callback_ops={
	.is_quiesced=clock_test_callback_quiesced,
	.disable_checked=clock_test_callback_disable_checked,
};

static int clock_checked_disable_callback(void){
	clock_test_callback state={
		.hw={.name="test-checked-callback",.ops=&clock_test_callback_ops},
		.nested_hw={.name="test-checked-callback-parent",.ops=&clock_test_callback_nested_ops},
	};
	clk clock={.hw=&state.hw};
	int failed=0;
#define check_callback(c) do{ \
	if(!(c)){ \
		failed++; \
		log_error("failed: %s",#c); \
	} \
}while(0)
	state.hw.private=&state;
	state.nested_hw.private=&state;
	state.nested=(clk){.hw=&state.nested_hw};
	state.outer=&clock;
	check_callback(clk_prepare_enable(&clock)==0);
	check_callback(clk_disable_unprepare_checked(&clock)==0);
	check_callback(state.lock_available&&state.reentry_preserved&&state.disables==1);
	check_callback(state.enables==1&&state.nested_disables==1);
	check_callback(!clock.hw->prepare_count&&!clock.hw->enable_count&&
		!clock.prepare_count&&!clock.enable_count);
	check_callback(!state.nested_hw.prepare_count&&!state.nested_hw.enable_count&&
		!state.nested.prepare_count&&!state.nested.enable_count);
	if(clock.enable_count)clk_disable_unprepare(&clock);
#undef check_callback
	return failed;
}

typedef struct clock_test_race{
	clk_hw hw;
	bool enabled;
	bool block;
	bool block_enable;
	volatile bool gate;
	volatile bool started;
	volatile bool attempted;
	volatile bool enable_gate;
	volatile bool enable_started;
	unsigned enables;
	unsigned disables;
	int enable_result;
}clock_test_race;

typedef struct clock_test_race_worker{
	clock_test_race*state;
	clk*handle;
}clock_test_race_worker;

static int clock_test_race_enable(clk_hw*hw){
	clock_test_race*state=hw->private;
	if(state->block_enable){
		uint64_t end=timer_read_milliseconds()+2000;
		__atomic_store_n(&state->enable_started,true,__ATOMIC_RELEASE);
		while(!__atomic_load_n(&state->enable_gate,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<end)task_msleep(1);
	}
	state->enables++;
	state->enabled=true;
	return 0;
}

static int clock_test_race_quiesced(clk_hw*hw,bool*quiesced){
	clock_test_race*state=hw->private;
	*quiesced=!state->enabled;
	return 0;
}

static int clock_test_race_disable(clk_hw*hw){
	clock_test_race*state=hw->private;
	if(state->block){
		uint64_t end=timer_read_milliseconds()+500;
		__atomic_store_n(&state->gate,true,__ATOMIC_RELEASE);
		while(!__atomic_load_n(&state->attempted,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<end)cpu_relax();
	}
	state->disables++;
	state->enabled=false;
	return 0;
}

static void clock_test_race_disable_plain(clk_hw*hw){
	clock_test_race*state=hw->private;
	state->disables++;
	state->enabled=false;
}

static const clk_ops clock_test_race_ops={
	.enable=clock_test_race_enable,
	.disable=clock_test_race_disable_plain,
	.is_quiesced=clock_test_race_quiesced,
	.disable_checked=clock_test_race_disable,
};

static int clock_test_race_enable_worker(void*context){
	clock_test_race_worker*worker=context;
	clock_test_race*state=worker->state;
	__atomic_store_n(&state->started,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&state->gate,__ATOMIC_ACQUIRE))task_msleep(1);
	__atomic_store_n(&state->attempted,true,__ATOMIC_RELEASE);
	state->enable_result=clk_enable(worker->handle);
	return 0;
}

static int clock_test_race_prepare_enable_worker(void*context){
	clock_test_race_worker*worker=context;
	worker->state->enable_result=clk_prepare_enable(worker->handle);
	return 0;
}

static int clock_nonblocking_disable_race(void){
	clock_test_race state={
		.hw={.name="test-nonblocking-disable",.ops=&clock_test_race_ops},
		.block_enable=true,
	};
	clk clock={.hw=&state.hw};
	clock_test_race_worker worker_state={.state=&state,.handle=&clock};
	spinlock context_lock=spinlock_initiator;
	task*worker=NULL;
	bool worker_started=false;
	int failed=0,code=-1;
#define check_deferred(c) do{ \
	if(!(c)){ \
		failed++; \
		log_error("failed: %s",#c); \
	} \
}while(0)
	state.hw.private=&state;
	worker=task_create_kernel_ex(
		"clock-disable-race",clock_test_race_prepare_enable_worker,&worker_state,
		TASK_PRIORITY_DEFAULT,false
	);
	worker_started=worker&&task_start(worker)==0;
	check_deferred(worker_started);
	for(unsigned i=0;i<1000&&!__atomic_load_n(&state.enable_started,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	check_deferred(__atomic_load_n(&state.enable_started,__ATOMIC_ACQUIRE));
	if(worker_started){
		spinlock_lock(&context_lock);
		check_deferred(!sched_can_block());
		clk_disable_unprepare(&clock);
		spinlock_unlock(&context_lock);
	}
	__atomic_store_n(&state.enable_gate,true,__ATOMIC_RELEASE);
	if(worker_started)check_deferred(task_join(worker,&code)==0&&!code);
	check_deferred(state.enable_result==ECANCELED);
	check_deferred(!state.enabled&&state.enables==1&&state.disables==1);
	check_deferred(!state.hw.enable_count&&!state.hw.prepare_count&&
		!clock.enable_count&&!clock.prepare_count);
#undef check_deferred
	return failed;
}

static int clock_nonblocking_enable_race(void){
	clock_test_race state={
		.hw={.name="test-nonblocking-enable",.ops=&clock_test_race_ops},
		.block_enable=true,
	};
	clk first={.hw=&state.hw},second={.hw=&state.hw};
	clock_test_race_worker worker_state={.state=&state,.handle=&first};
	spinlock context_lock=spinlock_initiator;
	task*worker=NULL;
	bool worker_started=false;
	unsigned hw_prepare,hw_enable,first_prepare,first_enable,second_prepare,second_enable;
	int failed=0,code=-1,enable_result=0;
#define check_atomic_enable(c) do{ \
	if(!(c)){ \
		failed++; \
		log_error("failed: %s",#c); \
	} \
}while(0)
	state.hw.private=&state;
	worker=task_create_kernel_ex(
		"clock-enable-race",clock_test_race_prepare_enable_worker,&worker_state,
		TASK_PRIORITY_DEFAULT,false
	);
	worker_started=worker&&task_start(worker)==0;
	check_atomic_enable(worker_started);
	for(unsigned i=0;i<1000&&!__atomic_load_n(&state.enable_started,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	check_atomic_enable(__atomic_load_n(&state.enable_started,__ATOMIC_ACQUIRE));
	if(worker_started){
		hw_prepare=state.hw.prepare_count;
		hw_enable=state.hw.enable_count;
		first_prepare=first.prepare_count;
		first_enable=first.enable_count;
		second_prepare=second.prepare_count;
		second_enable=second.enable_count;
		spinlock_lock(&context_lock);
		check_atomic_enable(!sched_can_block());
		enable_result=clk_enable(&second);
		spinlock_unlock(&context_lock);
		check_atomic_enable(enable_result==EBUSY);
		check_atomic_enable(state.hw.prepare_count==hw_prepare&&
			state.hw.enable_count==hw_enable&&first.prepare_count==first_prepare&&
			first.enable_count==first_enable&&second.prepare_count==second_prepare&&
			second.enable_count==second_enable&&!second.enable_failed);
	}
	__atomic_store_n(&state.enable_gate,true,__ATOMIC_RELEASE);
	if(worker_started)check_atomic_enable(task_join(worker,&code)==0&&!code);
	check_atomic_enable(state.enable_result==0&&state.enabled);
	check_atomic_enable(state.hw.enable_count==1&&state.hw.prepare_count==1&&
		first.enable_count==1&&first.prepare_count==1&&
		!second.enable_count&&!second.prepare_count);
	clk_disable_unprepare(&first);
	check_atomic_enable(!state.enabled&&!state.hw.enable_count&&!state.hw.prepare_count&&
		!first.enable_count&&!first.prepare_count);
#undef check_atomic_enable
	return failed;
}

static int clock_checked_disable_race(void){
	clock_test_race state={
		.hw={.name="test-checked-race",.ops=&clock_test_race_ops},
		.block=true,
	};
	clk first={.hw=&state.hw},second={.hw=&state.hw};
	clock_test_race_worker worker_state={.state=&state,.handle=&second};
	task*worker=NULL;
	bool enabled_after_race,worker_started=false,second_prepared=false;
	unsigned enables,disables;
	int failed=0,code=-1,enable_result;
#define check_race(c) do{ \
	if(!(c)){ \
		failed++; \
		log_error("failed: %s",#c); \
	} \
}while(0)
	state.hw.private=&state;
	check_race(clk_prepare_enable(&first)==0);
	second_prepared=!clk_prepare(&second);
	check_race(second_prepared);
	worker=task_create_kernel_ex(
		"clock-race",clock_test_race_enable_worker,&worker_state,
		TASK_PRIORITY_DEFAULT,false
	);
	worker_started=worker&&task_start(worker)==0;
	check_race(worker_started);
	for(unsigned i=0;i<1000&&!__atomic_load_n(&state.started,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	check_race(__atomic_load_n(&state.started,__ATOMIC_ACQUIRE));
	check_race(clk_disable_unprepare_checked(&first)==0);
	if(worker_started)check_race(task_join(worker,&code)==0&&!code);
	enabled_after_race=state.enabled;
	enables=state.enables;
	disables=state.disables;
	enable_result=state.enable_result;
	check_race(enable_result==0);
	check_race(enabled_after_race);
	check_race(enables==2&&disables==1);
	check_race(state.hw.enable_count==1&&state.hw.prepare_count==1);
	state.block=false;
	if(state.enabled)check_race(clk_disable_unprepare_checked(&second)==0);
	else if(second_prepared)clk_unprepare(&second);
	check_race(!state.hw.enable_count&&!state.hw.prepare_count&&!state.enabled);
#undef check_race
	return failed;
}

struct clock_test_late_parent {
	clk_hw hw;
	clk_hw *parents[2];
	clk_hw *published;
	unsigned int selected;
	unsigned int lookups;
	bool fail_switch;
};

static unsigned int clock_test_late_get(clk_hw *hw)
{
	struct clock_test_late_parent *state = hw->private;

	return state->selected;
}

static int clock_test_late_set(clk_hw *hw, unsigned int index)
{
	struct clock_test_late_parent *state = hw->private;

	if (state->fail_switch)
		return EIO;
	state->selected = index;
	return 0;
}

static int clock_test_late_resolve(clk_hw *hw, unsigned int index, clk_hw **parent)
{
	struct clock_test_late_parent *state = hw->private;

	state->lookups++;
	*parent = index == 1 ? state->published : state->parents[0];
	return *parent ? 0 : EPROBE_DEFER;
}

static const clk_ops clock_test_late_ops = {
	.get_parent = clock_test_late_get,
	.set_parent = clock_test_late_set,
	.resolve_parent = clock_test_late_resolve,
};

static int clock_late_parent_selftest(void)
{
	clk_fixed_rate first, second;
	clk_hw *first_hw = clk_fixed_rate_init(&first, "test-late-first", 24000000);
	clk_hw *second_hw = clk_fixed_rate_init(&second, "test-late-second", 48000000);
	struct clock_test_late_parent state = {
		.hw = {.ops = &clock_test_late_ops, .num_parents = 2},
		.parents = {first_hw, NULL},
	};
	clk handle = {.hw = &state.hw};
	unsigned int lookups;
	int failed = 0;

	state.hw.parents = state.parents;
	state.hw.private = &state;
#define check_late(c) do { \
	if (!(c)) { \
		failed++; \
		log_error("failed: %s", #c); \
	} \
} while (0)
	check_late(clk_set_parent(&handle, second_hw) == EPROBE_DEFER);
	check_late(!state.selected && !state.parents[1]);
	check_late(clk_prepare_enable(&handle) == 0);
	check_late(first_hw->prepare_count == 1 && first_hw->enable_count == 1);
	state.published = second_hw;
	state.hw.boot_handoff_count = 1;
	lookups = state.lookups;
	check_late(clk_set_parent(&handle, second_hw) == EBUSY);
	check_late(state.lookups == lookups && !state.selected);
	state.hw.boot_handoff_count = 0;
	state.fail_switch = true;
	check_late(clk_set_parent(&handle, second_hw) == EIO);
	check_late(!state.selected && !second_hw->prepare_count && !second_hw->enable_count);
	check_late(first_hw->prepare_count == 1 && first_hw->enable_count == 1);
	state.fail_switch = false;
	check_late(clk_set_parent(&handle, second_hw) == 0);
	check_late(state.selected == 1 && clk_get_parent(&handle) == second_hw);
	check_late(!first_hw->prepare_count && !first_hw->enable_count);
	check_late(second_hw->prepare_count == 1 && second_hw->enable_count == 1);
	clk_disable_unprepare(&handle);
	check_late(!second_hw->prepare_count && !second_hw->enable_count);
#undef check_late
	return failed;
}

static int clock_selftest(void){
	int failed = clock_late_parent_selftest();
	failed += clock_checked_disable_callback();
	failed += clock_checked_disable_race();
	failed += clock_nonblocking_disable_race();
	failed += clock_nonblocking_enable_race();
	uint32_t gate_reg=0,divider_reg=0,mux_reg=0,child_mux_reg=0;
	clk_fixed_rate root,slow;
	clk_fixed_factor factor;
	clk_gate gate;
	clk_divider divider;
	clk_mux mux,child_mux;
	clock_test_rate adjustable={.rate=24000000};
	clk_hw passthrough={0};
	clk_hw*parents[2],*child_parents[1],*passthrough_parents[1];
	clk clock={0};
	clk_hw*root_hw=clk_fixed_rate_init(&root,"test-root",24000000);
	clk_hw*slow_hw=clk_fixed_rate_init(&slow,"test-slow",12000000);
	clk_hw*factor_hw=clk_fixed_factor_init(&factor,"test-factor",root_hw,1,2,0);
	clk_hw*gate_hw=clk_gate_init(&gate,"test-gate",factor_hw,&gate_reg,3,0);
	clk_hw*divider_hw=clk_divider_init(&divider,"test-divider",gate_hw,&divider_reg,0,4,0);
	parents[0]=divider_hw;
	parents[1]=slow_hw;
	clk_mux_init(&mux,"test-mux",parents,2,&mux_reg,0,1,0);
	clock.hw=&mux.hw;
	adjustable.hw.name="test-adjustable";
	adjustable.hw.ops=&clock_test_rate_ops;
	adjustable.hw.private=&adjustable;
	passthrough_parents[0]=&adjustable.hw;
	passthrough.name="test-rate-parent";
	passthrough.ops=&clock_test_parent_ops;
	passthrough.flags=CLK_SET_RATE_PARENT;
	passthrough.parents=passthrough_parents;
	passthrough.num_parents=1;
	#define check(c) do{ \
		if(!(c)){ \
			failed++; \
			log_error("failed: %s",#c); \
		} \
	}while(0)
	check(clk_get_rate(&clock)==12000000);
	check(clk_prepare_enable(&clock)==0);
	check((gate_reg&BIT(3))!=0);
	check(root.hw.prepare_count==1&&root.hw.enable_count==1);
	check(clk_set_rate(&(clk){.hw=divider_hw},6000000)==0);
	check(clk_get_rate(&clock)==6000000);
	check(clk_set_rate(&(clk){.hw=&passthrough},150000000)==0);
	check(adjustable.rate==150000000&&clk_get_rate(&(clk){.hw=&passthrough})==150000000);
	check(clk_set_rate(&(clk){.hw=&passthrough},150000001)==0);
	check(adjustable.rate==151000000&&clk_get_rate(&(clk){.hw=&passthrough})==151000000);
	parents[1]=&mux.hw;
	check(clk_set_parent(&clock,&mux.hw)==ELOOP&&mux_reg==0);
	child_parents[0]=&mux.hw;
	clk_mux_init(&child_mux,"test-child-mux",child_parents,1,&child_mux_reg,0,1,0);
	parents[1]=&child_mux.hw;
	check(clk_set_parent(&clock,&child_mux.hw)==ELOOP&&mux_reg==0);
	parents[1]=slow_hw;
	check(clk_set_parent(&clock,slow_hw)==0);
	check(clk_get_parent(&clock)==slow_hw&&clk_get_rate(&clock)==12000000);
	clk_disable_unprepare(&clock);
	check((gate_reg&BIT(3))==0);
	check(root.hw.prepare_count==0&&root.hw.enable_count==0);
	clock_test_shared shared={.hw={.name="test-shared",.ops=&clock_test_shared_ops}};
	clk shared_first={.hw=&shared.hw},shared_second={.hw=&shared.hw};
	shared.hw.private=&shared;
	check(clk_prepare_enable(&shared_first)==0);
	check(clk_prepare_enable(&shared_second)==0);
	check(shared.hw.prepare_count==2&&shared.hw.enable_count==2);
	check(shared_first.prepare_count==1&&shared_first.enable_count==1);
	check(shared_second.prepare_count==1&&shared_second.enable_count==1);
	check(clk_disable_unprepare_checked(&shared_second)==0);
	check(shared.hw.prepare_count==1&&shared.hw.enable_count==1);
	check(shared_first.prepare_count==1&&shared_first.enable_count==1);
	check(shared_second.prepare_count==0&&shared_second.enable_count==0);
	check(clk_disable_unprepare_checked(&shared_first)==0);
	check(!shared.hw.prepare_count&&!shared.hw.enable_count&&shared.disables==1);
	check(clk_prepare(&shared_first)==0);
	unsigned disables=shared.disables;
	check(clk_disable_unprepare_checked(&shared_second)==0);
	check(shared.hw.prepare_count==1&&!shared.hw.enable_count);
	check(shared_first.prepare_count==1&&shared.disables==disables);
	clk_unprepare(&shared_first);
	check(!shared.hw.prepare_count&&!shared.hw.enable_count);
	clock_test_enable_failure failed_enable={
		.hw={.name="test-enable-failure",.ops=&clock_test_enable_failure_ops},
	};
	clk failed_handle={.hw=&failed_enable.hw},live_handle={.hw=&failed_enable.hw};
	failed_enable.hw.private=&failed_enable;
	failed_enable.disable_error=ETIMEDOUT;
	check(clk_prepare_enable(&failed_handle)==EIO&&failed_handle.enable_failed);
	check(clk_disable_unprepare_checked(&failed_handle)==ETIMEDOUT&&
		failed_handle.enable_failed&&!failed_enable.hw.enable_count&&
		failed_enable.disables==1);
	failed_enable.disable_error=0;
	check(!clk_disable_unprepare_checked(&failed_handle)&&!failed_handle.enable_failed&&
		failed_enable.disables==2);
	failed_enable.attempts=0;
	failed_enable.disables=0;
	check(clk_prepare_enable(&failed_handle)==EIO&&failed_handle.enable_failed);
	check(clk_prepare_enable(&live_handle)==0&&failed_enable.enabled&&
		failed_enable.hw.enable_count==1);
	check(clk_disable_unprepare_checked(&failed_handle)==0&&
		!failed_handle.enable_failed&&failed_enable.enabled&&
		failed_enable.hw.enable_count==1&&!failed_enable.disables);
	check(clk_disable_unprepare_checked(&live_handle)==0&&
		!failed_enable.enabled&&!failed_enable.hw.enable_count&&
		failed_enable.disables==1);
	if(failed)log_error("%d clock self-tests failed",failed);
	else log_info("all clock self-tests passed");
	#undef check
	return failed?EIO:0;
}

static int clock_selftest_entry(void){
	return clock_selftest();
}

REGISTER_DRIVER_SELFTEST(clock,"clock","clock self test",clock_selftest_entry,SELFTEST_DEFAULT);
