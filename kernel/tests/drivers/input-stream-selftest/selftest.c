/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "input-stream-test"
#include"input-stream-fixture.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>

static size_t passed,failed;
static uint64_t observed_generation;
static unsigned observed_notifications;
static bool observer_queries_valid=true;

static void inventory_changed(uint64_t generation){
	size_t written=0,total=0;
	int r=input_inventory_snapshot(NULL,0,&written,&total);
	if((r!=0&&r!=ENOSPC)||written||input_inventory_generation()<generation)
		__atomic_store_n(&observer_queries_valid,false,__ATOMIC_RELEASE);
	__atomic_store_n(&observed_generation,generation,__ATOMIC_RELEASE);
	__atomic_fetch_add(&observed_notifications,1,__ATOMIC_RELEASE);
}
REGISTER_INPUT_OBSERVER(input_stream_test,inventory_changed);

bool input_stream_test_check(bool condition,const char*description){
	if(condition)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return condition;
}

static void metadata_and_arguments(input_stream_fixture*fixture){
	input_record*record=&fixture->record;
	size_t written=0,total=0;
	input_subscription*invalid=NULL;
	input_endpoint*found=input_endpoint_get_by_id(record->id);
	input_stream_test_check(found==fixture->endpoint&&record->id&&record->connected,"published device has an independently retained stable endpoint");
	input_endpoint_put(found);
	input_stream_test_check(
		!strcmp(record->name,fixture->dev.name)&&!strcmp(record->phys,fixture->dev.phys)&&!strcmp(record->uniq,fixture->dev.uniq)&&
		record->identity.vendor==fixture->dev.id.vendor&&record->identity.bustype==BUS_VIRTUAL&&record->properties==fixture->dev.properties,
		"inventory owns copied identity and connection metadata"
	);
	input_stream_test_check(
		(record->keybit[KEY_A/64U]&BIT(KEY_A%64U))&&record->absinfo[ABS_X].maximum==1023&&record->mt_slot_count==2,
		"inventory records actual keys, axis ranges and multitouch capacity"
	);
	int r=input_inventory_snapshot(NULL,0,&written,&total);
	input_stream_test_check(r==ENOSPC&&!written&&total>0,"zero-capacity inventory query reports the live required size");
	input_stream_test_check(record->generation<=input_inventory_generation(),"inventory generation covers endpoint publication");
	input_stream_test_check(
		__atomic_load_n(&observed_generation,__ATOMIC_ACQUIRE)>=record->generation&&
		__atomic_load_n(&observer_queries_valid,__ATOMIC_ACQUIRE),
		"inventory observers may synchronously query the unlocked live registry"
	);
	input_stream_test_check(input_inventory_snapshot(NULL,1,&written,&total)==EINVAL,"inventory rejects a missing output buffer");
	input_stream_test_check(input_endpoint_record_get(NULL,record)==EINVAL,"metadata requires an endpoint");
	input_stream_test_check(input_endpoint_state_get(NULL,&fixture->state)==EINVAL,"state snapshot requires an endpoint");
	input_stream_test_check(
		input_stream_subscribe(fixture->endpoint,1,NULL,NULL,&invalid,&fixture->state)==EINVAL&&!invalid,
		"a subscription reserves enough capacity for a complete resync frame"
	);
	input_stream_test_check(input_stream_read(NULL,NULL,0,&written)==EINVAL,"read rejects a missing subscription");
	input_stream_test_check(input_stream_wait(NULL,1)==EINVAL,"wait rejects a missing subscription");
}

static void frames_and_cursors(input_stream_fixture*fixture){
	input_subscription_status status;
	size_t count=0;
	input_stream_fixture_reset(fixture);
	input_stream_test_check(
		input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&fixture->state.sequence==0,
		"initial no-event snapshot leaves sequence zero eligible for delivery"
	);
	unsigned wakes=__atomic_load_n(&fixture->wakes[0],__ATOMIC_ACQUIRE);
	input_report_key(&fixture->dev,KEY_A,true);
	input_stream_test_check(
		input_stream_read(fixture->subscriptions[0],fixture->events,ARRAY_SIZE(fixture->events),&count)==EAGAIN&&!count,
		"a physical frame remains private until SYN_REPORT"
	);
	input_stream_test_check(__atomic_load_n(&fixture->wakes[0],__ATOMIC_ACQUIRE)==wakes,"partial frames do not signal readiness");
	input_stream_test_check(
		input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&fixture->state.sequence==1&&
		(fixture->state.keys[KEY_A/64U]&BIT(KEY_A%64U)),
		"live state and its next sequence advance in the original event transaction"
	);
	input_sync(&fixture->dev);
	input_stream_test_check(input_stream_status(fixture->subscriptions[0],&status)==0&&status.available==2,"SYN_REPORT publishes the complete original frame");
	input_stream_test_check(
		input_stream_read(fixture->subscriptions[0],fixture->events,1,&count)==0&&count==1&&fixture->events[0].sequence==0&&
		fixture->events[0].type==EV_KEY&&fixture->events[0].value==1,
		"completed frames allow bounded partial reads and preserve the first sequence zero"
	);
	input_stream_test_check(input_stream_status(fixture->subscriptions[1],&status)==0&&status.available==2,"reading one cursor leaves another unchanged");
	input_stream_test_check(
		input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&fixture->state.sequence==2&&
		input_stream_status(fixture->subscriptions[0],&status)==0&&status.available==1,
		"state-only snapshot does not flush unread events from a shared protocol stream"
	);
	input_stream_test_check(
		input_stream_read(fixture->subscriptions[0],fixture->events,ARRAY_SIZE(fixture->events),&count)==0&&count==1&&
		fixture->events[0].type==EV_SYN&&fixture->events[0].code==SYN_REPORT,
		"a partial read retains the terminating frame boundary"
	);
	input_stream_test_check(
		input_fetch_events(&fixture->dev,fixture->events,ARRAY_SIZE(fixture->events))==2,
		"independent subscriptions never consume the global Linux input cursor"
	);
	input_stream_test_check(
		input_stream_reset(fixture->subscriptions[1],UINT32_MAX,
		&fixture->state)==0&&fixture->state.sequence==2,
		"reset pairs the state snapshot with its future event cursor"
	);
	input_report_key(&fixture->dev,KEY_A,false);
	input_sync(&fixture->dev);
	input_stream_test_check(
		input_stream_read(fixture->subscriptions[1],fixture->events,ARRAY_SIZE(fixture->events),&count)==0&&count==2&&
		fixture->events[0].sequence==2&&fixture->events[0].value==0,
		"the first event after reset is delivered exactly once"
	);
}

static void overflow_and_grabs(input_stream_fixture*fixture){
	input_subscription_status status;
	size_t count=0;
	input_stream_fixture_reset(fixture);
	for(unsigned index=0;index<5;index++)input_report_rel(&fixture->dev,REL_X,(int)index+1);
	input_stream_test_check(
		input_stream_status(fixture->subscriptions[2],&status)==0&&!status.available&&status.dropped>0,
		"overflow drops the incomplete frame without exposing its prefix"
	);
	input_sync(&fixture->dev);
	input_stream_test_check(
		input_stream_read(fixture->subscriptions[2],fixture->events,ARRAY_SIZE(fixture->events),&count)==0&&count==2&&
		fixture->events[0].code==SYN_DROPPED&&fixture->events[1].code==SYN_REPORT,
		"bounded overflow supplies one completed resync frame"
	);
	input_stream_test_check(
		input_stream_status(fixture->subscriptions[0],&status)==0&&status.available==6&&!status.dropped,
		"one bounded subscriber cannot overflow another cursor"
	);
	input_stream_test_check(input_stream_reset(fixture->subscriptions[2],
		UINT32_MAX,&fixture->state)==0,
		"overflow recovery snapshots actual state");
	input_report_rel(&fixture->dev,REL_X,-7);
	input_sync(&fixture->dev);
	input_stream_test_check(
		input_stream_read(fixture->subscriptions[2],fixture->events,ARRAY_SIZE(fixture->events),&count)==0&&count==2&&fixture->events[0].value==-7,
		"delivery resumes after explicit resynchronization"
	);
	input_stream_fixture_reset(fixture);
	input_stream_test_check(input_grab_device(&fixture->dev,&fixture->grabber)==0,"exclusive Linux grab pauses independent delivery");
	input_report_key(&fixture->dev,KEY_LEFTCTRL,true);
	input_sync(&fixture->dev);
	input_stream_test_check(
		input_stream_status(fixture->subscriptions[0],&status)==0&&!status.available&&status.dropped>=2,
		"grabbed input never leaks to independent subscribers"
	);
	input_stream_test_check(
		input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&(fixture->state.keys[KEY_LEFTCTRL/64U]&BIT(KEY_LEFTCTRL%64U)),
		"physical state remains current while event delivery is exclusively grabbed"
	);
	input_stream_test_check(input_release_device(&fixture->dev,&fixture->grabber)==0,"release of exclusive grab restores delivery");
	input_stream_test_check(
		input_stream_read(fixture->subscriptions[0],fixture->events,ARRAY_SIZE(fixture->events),&count)==0&&count==2&&
		fixture->events[0].code==SYN_DROPPED&&fixture->events[1].code==SYN_REPORT,
		"grab release forces state resynchronization before resumed physical frames"
	);
	input_stream_test_check(input_stream_reset(fixture->subscriptions[0],
		UINT32_MAX,&fixture->state)==0,
		"grab recovery captures current modifier state");
	input_stream_test_check(input_grab_device(&fixture->dev,&fixture->grabber)==0,"grab before handler removal succeeds");
	input_stream_test_check(input_unregister_handler(&fixture->grabber)==0,"handler unregister releases its grabs synchronously");
	fixture->handler_registered=false;
	input_stream_test_check(
		input_stream_status(fixture->subscriptions[0],&status)==0&&status.available==2,
		"handler removal also publishes a grab resumption marker"
	);
}

static void multitouch_output_and_unsubscribe(input_stream_fixture*fixture){
	input_stream_fixture_reset(fixture);
	input_event(&fixture->dev,EV_ABS,ABS_MT_SLOT,1);
	input_event(&fixture->dev,EV_ABS,ABS_MT_TRACKING_ID,42);
	input_event(&fixture->dev,EV_ABS,ABS_MT_POSITION_X,100);
	input_report_abs(&fixture->dev,ABS_X,90);
	input_sync(&fixture->dev);
	input_stream_test_check(
		input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&fixture->state.mt_slot==1&&fixture->state.mt_slot_count==2&&
		fixture->state.mt_tracking_id[1]==42&&fixture->state.mt_values[1][ABS_MT_POSITION_X-INPUT_MT_VALUE_MIN]==100&&
		fixture->state.absolute[ABS_X]==90,
		"raw MT slot selection updates the same current slot and axis state as physical drivers"
	);
	input_stream_test_check(input_endpoint_output(fixture->endpoint,EV_LED,LED_CAPSL,1)==0,"endpoint output reaches the actual input backend");
	input_stream_test_check(
		fixture->output_calls==1&&fixture->output_type==EV_LED&&fixture->output_code==LED_CAPSL&&fixture->output_value==1&&
		input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&(fixture->state.leds[0]&BIT(LED_CAPSL)),
		"output and actual LED state use the existing input core path"
	);
	input_stream_test_check(input_endpoint_output(fixture->endpoint,EV_LED,LED_CAPSL,2)==EINVAL,"invalid LED output cannot mutate hardware");
	input_stream_test_check(input_endpoint_output(fixture->endpoint,EV_LED,LED_SCROLLL,1)==ENOTSUP,"unsupported output is rejected by real capabilities");
	unsigned wakes=__atomic_load_n(&fixture->wakes[2],__ATOMIC_ACQUIRE);
	input_stream_unsubscribe(fixture->subscriptions[2]);
	fixture->subscriptions[2]=NULL;
	input_sync(&fixture->dev);
	input_stream_test_check(__atomic_load_n(&fixture->wakes[2],__ATOMIC_ACQUIRE)==wakes,"synchronous unsubscribe prevents every future callback");
}

static bool failing_match(input_dev*dev,void*context){
	return dev==context;
}

static int failing_connect(input_dev*dev,void*context){
	(void)context;
	input_stream_test_check(dev->endpoint!=NULL,"failed connect owns an unpublished endpoint for precise unwind");
	return EIO;
}

static void failing_event(input_dev*dev,unsigned type,unsigned code,int value,void*context){
	(void)dev;
	(void)type;
	(void)code;
	(void)value;
	(void)context;
}

static void failed_registration(void){
	input_dev*dev=zalloc(sizeof(*dev));
	if(!input_stream_test_check(dev!=NULL,"allocate failed-registration fixture"))return;
	dev->name="input-stream-failed-registration";
	input_handler handler={
		.match=failing_match,
		.connect=failing_connect,
		.event=failing_event,
		.data=dev,
	};
	int r=input_register_handler(&handler);
	if(input_stream_test_check(r==0,"register precise failing-connect handler")){
		uint64_t generation=input_inventory_generation();
		unsigned notifications=__atomic_load_n(&observed_notifications,__ATOMIC_ACQUIRE);
		r=input_register_device(dev);
		input_stream_test_check(
			r==EIO&&!dev->registered&&!dev->endpoint&&input_inventory_generation()==generation&&
			__atomic_load_n(&observed_notifications,__ATOMIC_ACQUIRE)==notifications,
			"failed registration never publishes transient metadata or false observer notifications"
		);
		if(!r)input_unregister_device(dev);
		input_unregister_handler(&handler);
	}
	free(dev);
}

static int input_stream_selftest(void){
	passed=failed=0;
	input_stream_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture)return ENOMEM;
	int r=input_stream_fixture_create(fixture);
	if(input_stream_test_check(r==0,"register actual generic input fixture and independent subscriptions")){
		metadata_and_arguments(fixture);
		frames_and_cursors(fixture);
		overflow_and_grabs(fixture);
		multitouch_output_and_unsubscribe(fixture);
		failed_registration();
		input_stream_test_wait_and_lifetime(fixture);
	}
	input_stream_fixture_destroy(fixture);
	free(fixture);
	log_info("input stream self test done: %zu passed, %zu failed",passed,failed);
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(input_stream,"input-stream","independent framed input subscriptions",input_stream_selftest,SELFTEST_DEFAULT);
