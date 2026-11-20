// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "sensor-threshold-test"
#include<kernel/tests/selftest.h>
#include"../fixtures/sensor-sim.h"
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<errno.h>

extern void sensor_test_set_watch_start_hook(struct sensor_device *target,
					    void (*hook)(struct sensor_watch *));
extern void sensor_test_set_watch_complete_hook(void (*hook)(void));

static unsigned passed,failed;
static completion *start_watch_complete;
static struct sensor_sim *start_race_sim;
static bool start_race_finished;

static void unregister_during_watch_start(struct sensor_watch *watch)
{
	sensor_sim_unregister(start_race_sim);
	for (unsigned int attempt = 0; attempt < 500; attempt++) {
		if (sensor_watch_alive(watch) == ENODEV) {
			start_race_finished = true;
			return;
		}
		task_msleep(1);
	}
}

struct watch_state{
	completion rising;
	completion falling;
	completion gone;
};

struct cancel_state{
	struct sensor_watch*watch;
	completion entered;
	completion release;
	completion started;
	completion done;
};

struct self_cancel_state{
	completion entered;
	completion done;
	completion worker_done;
	bool returned;
};

struct ordered_cancel_state{
	struct sensor_watch *watch;
	completion entered;
	completion release;
	completion cancel_started;
	completion cancel_done;
	completion done;
	bool returned;
};

static struct self_cancel_state *start_self_cancel_state;
static struct ordered_cancel_state *ordered_start_state;

struct update_state{
	struct sensor_watch*watch;
	struct sensor_watch_config config;
	completion done;
	int result;
};

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static void watch_event(struct sensor_watch*watch,const struct sensor_event*event,
	void*private){
	struct watch_state*state=private;
	(void)watch;
	if(event->kind==SENSOR_EVENT_GONE){
		complete(&state->gone);
		return;
	}
	if(event->kind!=SENSOR_EVENT_THRESHOLD)return;
	if(event->rising)complete(&state->rising);
	else complete(&state->falling);
}

static void blocked_watch_event(struct sensor_watch*watch,const struct sensor_event*event,
	void*private){
	struct cancel_state*state=private;
	(void)watch;
	if(event->kind!=SENSOR_EVENT_SAMPLE)return;
	complete(&state->entered);
	(void)selftest_wait_completion(&state->release);
}

static void self_cancel_watch_event(struct sensor_watch*watch,
	const struct sensor_event*event,void*private){
	struct self_cancel_state*state=private;
	if(!event||event->kind!=SENSOR_EVENT_SAMPLE)return;
	complete(&state->entered);
	sensor_watch_cancel(watch);
	state->returned=true;
	complete(&state->done);
}

static void wait_for_start_self_cancel(struct sensor_watch*watch){
	(void)watch;
	if(start_self_cancel_state)
		(void)wait_for_completion_timeout(&start_self_cancel_state->done,500);
	if(start_watch_complete)
		(void)selftest_wait_completion(start_watch_complete);
}

static void signal_watch_complete(void){
	if(start_watch_complete)
		complete(start_watch_complete);
}

static void wait_for_ordered_start(struct sensor_watch*watch){
	(void)watch;
	if(ordered_start_state)
		(void)wait_for_completion_timeout(&ordered_start_state->entered,500);
}

static void ordered_watch_event(struct sensor_watch*watch,
	const struct sensor_event*event,void*private){
	struct ordered_cancel_state*state=private;
	(void)watch;
	if(!event||event->kind!=SENSOR_EVENT_SAMPLE)return;
	complete(&state->entered);
	(void)selftest_wait_completion(&state->release);
	state->returned=true;
	complete(&state->done);
}

static int ordered_cancel_worker(void*private){
	struct ordered_cancel_state*state=private;
	complete(&state->cancel_started);
	sensor_watch_cancel(state->watch);
	complete(&state->cancel_done);
	return 0;
}

static int cancel_watch_worker(void*private){
	struct cancel_state*state=private;
	complete(&state->started);
	sensor_watch_cancel(state->watch);
	complete(&state->done);
	return 0;
}

static int update_watch_worker(void*private){
	struct update_state*state=private;
	state->result=sensor_watch_update(state->watch,&state->config);
	complete(&state->done);
	return 0;
}

static int sensor_threshold_test(void){
	static struct sensor_sim sim;
	static struct sensor_sim_dt dt;
	static const struct sensor_channel_spec channels[]={
		{
			.type=SENSOR_TYPE_TEMPERATURE,
			.flags=SENSOR_CH_PROCESSED|SENSOR_CH_THRESHOLD,
			.scale={1,1},
		},
	};
	struct sensor_channel*channel=NULL;
	struct sensor_watch*watch=NULL;
	struct sensor_watch*other_watch=NULL;
	struct watch_state state;
	struct cancel_state cancel={0};
	struct self_cancel_state self_cancel={0};
	struct self_cancel_state start_cancel={0};
	struct ordered_cancel_state ordered_start={0};
	struct update_state update={0};
	task*canceller=NULL;
	task*updater=NULL;
	struct sensor_watch_config config={
		.kind=SENSOR_WATCH_THRESHOLD,.period_ns=1000000,
		.low=30000,.high=50000,.hysteresis=5000,
	};
	device consumer={0};
	int64_t value;

	passed=failed=0;
	completion_init(&cancel.release,"sensor-callback-release");
	if(!check(!sensor_sim_init(&sim,channels,1),"create threshold fixture"))goto out;
	if(!check(!sensor_sim_dt_init(&dt,&sim,true),"create zero-cell DT"))goto out;
	consumer.of=dt.consumer;
	completion_init(&state.rising,"sensor-threshold-rising");
	completion_init(&state.falling,"sensor-threshold-falling");
	completion_init(&state.gone,"sensor-threshold-gone");
	if(!check(!device_register(drv_system,sim.dev),"register threshold fixture device"))goto out;
	if(!check(!sensor_sim_register(&sim),"register threshold provider"))goto out;
	channel=sensor_channel_get_index(&consumer,0);
	if(!check(channel!=NULL,"acquire threshold channel"))goto out;
	sim.raw[0]=42123;
	check(!sensor_channel_read(channel,&value)&&value==42123,
		"read processed threshold channel");
	check(!sensor_channel_set_thresholds(channel,-100000,85000,5000),
		"dispatch rising threshold with hysteresis");
	check(sim.threshold_calls==1&&sim.threshold_low==-100000&&
		sim.threshold_high==85000&&sim.threshold_hysteresis==5000,
		"preserve threshold bounds and hysteresis");
	sim.threshold_error=EIO;
	check(sensor_channel_set_thresholds(channel,INT64_MIN,INT64_MAX,0)==EIO,
		"propagate provider threshold error");
	sim.threshold_error=ENOTSUP;
	sim.raw[0]=0;
	check(!sensor_channel_watch(channel,&config,watch_event,&state,&watch),
		"start software threshold watch without hardware support");
	task_msleep(20);
	struct sensor_watch_config rejected=config;
	rejected.low=150000;
	rejected.high=200000;
	sim.threshold_error=EIO;
	check(sensor_watch_update(watch,&rejected)==EIO,
		"report failed threshold reconfiguration");
	sim.threshold_error=ENOTSUP;
	sim.raw[0]=100000;
	bool rose=wait_for_completion_timeout(&state.rising,500)==0;
	check(rose,"retain the previous threshold after a failed update");
	sim.raw[0]=40000;
	check(rose&&wait_for_completion_timeout(&state.falling,20)==ETIMEDOUT,
		"hysteresis suppresses falling events above the reset boundary");
	sim.raw[0]=35000;
	check(rose&&!wait_for_completion_timeout(&state.falling,500),
		"report falling at the hysteresis boundary");
	sensor_watch_cancel(watch);
	watch=NULL;
	sim.threshold_error=0;
	struct sensor_watch_config other_config=config;
	other_config.low=40000;
	other_config.high=60000;
	if(!check(!sensor_channel_watch(channel,&config,watch_event,&state,&watch),
		"start the first hardware threshold watch"))goto out;
	if(!check(!sensor_channel_watch(channel,&other_config,watch_event,&state,&other_watch),
		"start a second hardware threshold watch"))goto out;
	check(sim.threshold_low==other_config.low&&sim.threshold_high==config.high,
		"hardware threshold range covers both watches");
	other_config.low=35000;
	other_config.high=45000;
	check(!sensor_watch_update(other_watch,&other_config)&&
		sim.threshold_low==35000&&sim.threshold_high==45000,
		"updating a watch recomputes the shared hardware window");
	other_config.low=70000;
	other_config.high=80000;
	check(!sensor_watch_update(other_watch,&other_config)&&
		sim.threshold_low==35000&&sim.threshold_high==45000,
		"disjoint windows retain software polling");
	sensor_watch_cancel(other_watch);
	other_watch=NULL;
	check(sim.threshold_low==config.low&&sim.threshold_high==config.high,
		"removing a watch restores the remaining hardware thresholds");
	sensor_watch_cancel(watch);
	watch=NULL;
	sim.threshold_error=ENOTSUP;
	completion_init(&cancel.entered,"sensor-callback-entered");
	completion_init(&cancel.release,"sensor-callback-release");
	completion_init(&cancel.started,"sensor-cancel-started");
	completion_init(&cancel.done,"sensor-cancel-done");
	config.kind=SENSOR_WATCH_PERIODIC;
	if(!check(!sensor_channel_watch(channel,&config,blocked_watch_event,&cancel,&watch),
		"start a watch with a blocking callback"))goto out;
	cancel.watch=watch;
	(void)selftest_wait_completion(&cancel.entered);
	canceller=task_create_kernel_ex("sensor-watch-cancel",cancel_watch_worker,&cancel,
		TASK_PRIORITY_DEFAULT,false);
	if(!canceller||task_start(canceller)){
		if(canceller)task_free(canceller);
		canceller=NULL;
		check(false,"start concurrent watch cancellation");
		complete(&cancel.release);
		goto out;
	}
	watch=NULL;
	(void)selftest_wait_completion(&cancel.started);
	check(wait_for_completion_timeout(&cancel.done,20)==ETIMEDOUT,
		"cancellation waits for an active callback");
	complete(&cancel.release);
	(void)selftest_wait_completion(&cancel.done);
	check(!task_join(canceller,NULL),"join cancellation after callback completes");
	canceller=NULL;
	completion_init(&self_cancel.entered,"sensor-self-cancel-entered");
	completion_init(&self_cancel.done,"sensor-self-cancel-done");
	config.kind=SENSOR_WATCH_PERIODIC;
	config.period_ns=1000000;
	if(!check(!sensor_channel_watch(channel,&config,self_cancel_watch_event,
				       &self_cancel,&watch),
			"start a watch whose callback cancels itself"))
		goto out;
	check(!wait_for_completion_timeout(&self_cancel.entered,500) &&
		      !wait_for_completion_timeout(&self_cancel.done,500) &&
		      self_cancel.returned,
	      "a watch callback can cancel its own watch");
	if(watch)sensor_watch_cancel(watch);
	watch=NULL;
	completion_init(&start_cancel.entered,"sensor-start-self-cancel-entered");
	completion_init(&start_cancel.done,"sensor-start-self-cancel-done");
	completion_init(&start_cancel.worker_done,"sensor-start-self-cancel-worker-done");
	start_self_cancel_state=&start_cancel;
	start_watch_complete=&start_cancel.worker_done;
	sensor_test_set_watch_complete_hook(signal_watch_complete);
	sensor_test_set_watch_start_hook(&sim.sensor,wait_for_start_self_cancel);
	check(sensor_channel_watch(channel,&config,self_cancel_watch_event,
			&start_cancel,&watch)==ECANCELED && !watch && start_cancel.returned,
		"a callback can cancel before watch creation returns");
	sensor_test_set_watch_start_hook(NULL,NULL);
	sensor_test_set_watch_complete_hook(NULL);
	start_watch_complete=NULL;
	start_self_cancel_state=NULL;
	completion_init(&ordered_start.entered,"sensor-ordered-start-entered");
	completion_init(&ordered_start.release,"sensor-ordered-start-release");
	completion_init(&ordered_start.cancel_started,"sensor-ordered-cancel-started");
	completion_init(&ordered_start.cancel_done,"sensor-ordered-cancel-done");
	completion_init(&ordered_start.done,"sensor-ordered-start-done");
	ordered_start_state=&ordered_start;
	sensor_test_set_watch_start_hook(&sim.sensor,wait_for_ordered_start);
	check(!sensor_channel_watch(channel,&config,ordered_watch_event,
			&ordered_start,&watch) && watch && !ordered_start.returned,
		"creator publishes before a callback finishes");
	sensor_test_set_watch_start_hook(NULL,NULL);
	ordered_start_state=NULL;
	ordered_start.watch=watch;
	canceller=task_create_kernel_ex("sensor-ordered-cancel",
		ordered_cancel_worker,&ordered_start,TASK_PRIORITY_DEFAULT,false);
	if(!canceller||task_start(canceller)){
		if(canceller)task_free(canceller);
		canceller=NULL;
		complete(&ordered_start.release);
		check(false,"start cancellation after creator return");
		goto out;
	}
	(void)selftest_wait_completion(&ordered_start.cancel_started);
	check(wait_for_completion_timeout(&ordered_start.cancel_done,20)==ETIMEDOUT,
		"creator returns while the callback is still running");
	complete(&ordered_start.release);
	check(!selftest_wait_completion(&ordered_start.done) &&
			ordered_start.returned && !task_join(canceller, NULL),
		"cancel after creator return waits for the callback");
	canceller=NULL;
	watch=NULL;
	task_msleep(20);
	config.kind=SENSOR_WATCH_THRESHOLD;
	completion_init(&cancel.entered,"sensor-update-entered");
	completion_init(&cancel.release,"sensor-update-release");
	completion_init(&cancel.started,"sensor-update-cancel-started");
	completion_init(&cancel.done,"sensor-update-cancelled");
	completion_init(&update.done,"sensor-update-done");
	if(!check(!sensor_channel_watch(channel,&config,watch_event,&state,&watch),
		"start a watch for concurrent update and cancellation"))goto out;
	update.watch=watch;
	update.config=config;
	update.config.high=60000;
	sim.block_entered=&cancel.entered;
	sim.block_release=&cancel.release;
	sim.block_threshold=true;
	updater=task_create_kernel_ex("sensor-watch-update",update_watch_worker,&update,
		TASK_PRIORITY_DEFAULT,false);
	if(!updater||task_start(updater)){
		if(updater)task_free(updater);
		updater=NULL;
		check(false,"start blocked watch update");
		goto out;
	}
	if(selftest_wait_completion(&cancel.entered))goto out;
	cancel.watch=watch;
	canceller=task_create_kernel_ex("sensor-watch-cancel",cancel_watch_worker,&cancel,
		TASK_PRIORITY_DEFAULT,false);
	if(!canceller||task_start(canceller)){
		if(canceller)task_free(canceller);
		canceller=NULL;
		check(false,"cancel during watch update");
		goto out;
	}
	watch=NULL;
	(void)selftest_wait_completion(&cancel.started);
	check(wait_for_completion_timeout(&cancel.done,20)==ETIMEDOUT,
		"cancellation waits for an active watch update");
	complete_all(&cancel.release);
	check(!selftest_wait_completion(&update.done)&&update.result==ENODEV,
		"cancelled watch update reports removal");
	check(!task_join(updater,NULL),"join concurrent watch update");
	updater=NULL;
	check(!selftest_wait_completion(&cancel.done)&&!task_join(canceller,NULL),
		"join cancellation after watch update");
	canceller=NULL;
	sim.block_threshold=false;
	config.kind = SENSOR_WATCH_PERIODIC;
	config.period_ns = 1000000;
	start_race_sim = &sim;
	start_race_finished = false;
	sensor_test_set_watch_start_hook(&sim.sensor, unregister_during_watch_start);
	int start_race_result = sensor_channel_watch(channel, &config, watch_event,
							    &state, &watch);
	sensor_test_set_watch_start_hook(NULL, NULL);
	check(!start_race_result && start_race_finished &&
		      sensor_watch_alive(watch) == ENODEV,
	      "watch remains completed when its provider disappears during start");
	if (watch)
		sensor_watch_cancel(watch);
	watch = NULL;
	sensor_channel_put(channel);
	channel = NULL;
	if (!check(!sensor_sim_register(&sim), "re-register provider after watch start race"))
		goto out;
	channel = sensor_channel_get_index(&consumer, 0);
	if (!check(channel != NULL, "reacquire provider after watch start race"))
		goto out;
	completion_init(&state.gone, "sensor-threshold-gone-again");
	config.period_ns=60000000000ULL;
	if(!check(!sensor_channel_watch(channel,&config,watch_event,&state,&watch),
		"start a long-period watch before provider removal"))goto out;
	task_msleep(20);
	sensor_sim_unregister(&sim);
	check(!wait_for_completion_timeout(&state.gone,500),
		"notify a watch promptly when its provider is removed");
	sensor_watch_cancel(watch);
	watch=NULL;
	sensor_channel_put(channel);
	channel=NULL;
	check(!sensor_channel_get_index(&consumer,0)&&errno==EPROBE_DEFER,
		"reject new channels after provider removal");
out:
	sensor_test_set_watch_start_hook(NULL, NULL);
	complete_all(&cancel.release);
	if(updater)task_join(updater,NULL);
	if(canceller)task_join(canceller,NULL);
	if(other_watch)sensor_watch_cancel(other_watch);
	if(watch)sensor_watch_cancel(watch);
	if(channel)sensor_channel_put(channel);
	sensor_sim_unregister(&sim);
	sensor_sim_destroy(&sim,&dt);
	log_info("sensor threshold self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	sensor_threshold,"sensor-threshold","Native sensor threshold dispatch",
	sensor_threshold_test,SELFTEST_DEFAULT
);
