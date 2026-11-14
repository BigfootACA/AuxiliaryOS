// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "sensor-core-test"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include"../../drivers/base/bus-private.h"
#include"../fixtures/sensor-sim.h"

static unsigned int passed,failed;
extern void sensor_test_set_register_hook(void(*hook)(struct sensor_device*));

struct concurrency_state{
	struct sensor_sim*sim;
	struct sensor_sim_dt*dt;
	device*consumer;
	struct sensor_channel*handle;
	completion first_read;
	completion unregister_started;
	completion unregister_done;
	completion reader_done;
	bool revoking;
	unsigned int reads;
	unsigned int enodev;
	unsigned int errors;
};

struct blocked_state{
	struct sensor_sim*sim;
	struct sensor_sim_dt*dt;
	device*consumer;
	struct sensor_channel*handle;
	of_phandle_args args;
	int result;
	completion entered;
	completion release;
	completion done;
	completion unregister_started;
	completion unregister_done;
};

static bool join_finished_worker(task*worker,completion*done);

static void check(bool ok,const char*what){
	if(ok){
		passed++;
		return;
	}
	failed++;
	log_error("FAIL: %s",what);
}

static void check_invalid_registration(struct sensor_sim*sim,const char*what){
	int r=sensor_device_register(&sim->sensor);

	check(r==EINVAL,what);
	if(!r)
		sensor_device_unregister(&sim->sensor);
}

static void test_registration_validation(void){
	struct sensor_ops missing_ops={0};
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt = {0};
	static struct sensor_channel_spec channels[] = {
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={1,1}},
	};
	const struct sensor_ops*ops;
	const struct sensor_channel_spec valid={
		.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_PROCESSED,.scale={1,1},
	};

	if(sensor_sim_init(&sim,channels,1)||sensor_sim_dt_init(&dt,&sim,false)||device_register(drv_system,sim.dev)){
		check(false,"construct a descriptor-validation fixture");
		sensor_sim_destroy(&sim,&dt);
		return;
	}
	ops=sim.sensor.ops;
	sim.channels[0].flags=SENSOR_CH_RAW|SENSOR_CH_PROCESSED;
	sim.channels[0].scale.num=3;
	sim.channels[0].scale.den=2;
	sim.channels[0].offset=-2;
	check(!sensor_device_register(&sim.sensor),"accept raw and processed channel flags with scaling");
	sensor_sim_unregister(&sim);
	sim.channels[0]=valid;
	sim.channels[0].scale.num=2;
	check_invalid_registration(&sim,"reject non-unit processed scaling");
	sim.channels[0]=valid;
	sim.channels[0].offset=1;
	check_invalid_registration(&sim,"reject processed channel offsets");
	sim.channels[0]=valid;
	sim.channels[0].scale.num=0;
	check_invalid_registration(&sim,"reject zero scale numerators");
	sim.channels[0]=valid;
	sim.channels[0].scale.den=0;
	check_invalid_registration(&sim,"reject zero scale denominators");
	for(unsigned flags=0;flags<3;flags++)for(unsigned zero=0;zero<2;zero++){
		sim.channels[0]=valid;
		sim.channels[0].flags=flags==0?SENSOR_CH_RAW:
			flags==1?SENSOR_CH_PROCESSED:SENSOR_CH_RAW|SENSOR_CH_PROCESSED;
		sim.channels[0].offset=INT64_MIN;
		if(zero)sim.channels[0].scale.den=0;
		else sim.channels[0].scale.num=0;
		check_invalid_registration(&sim,"reject zero scales with minimum offset on every channel kind");
	}
	sim.channels[0]=valid;
	missing_ops=*ops;
	missing_ops.read=NULL;
	sim.sensor.ops=&missing_ops;
	check_invalid_registration(&sim,"reject processed-only providers without read operations");
	sim.channels[0]=valid;
	sim.channels[0].flags|=SENSOR_CH_OUTPUT;
	sim.sensor.ops=ops;
	missing_ops=*ops;
	missing_ops.write=NULL;
	sim.sensor.ops=&missing_ops;
	check_invalid_registration(&sim,"reject outputs without write operations");
	sim.sensor.ops=ops;
	sensor_sim_destroy(&sim,&dt);
}

static void test_conversion_bounds(void){
	static const struct{
		int64_t micro;
		int exp10;
		int expected;
	}cases[]={
		{1,3,0},{1,0,0},{1,-3,0},
		{1000000,3,0},{1000000,0,1},{1000000,-3,1000},
		{-1000000,-3,-1000},
		{INT_MAX,-6,INT_MAX},{INT_MIN,-6,INT_MIN},
		{(int64_t)INT_MAX*10+9,-5,INT_MAX},
		{(int64_t)INT_MIN*10-9,-5,INT_MIN},
		{INT_MAX/10,-7,(INT_MAX/10)*10},
		{INT_MIN/10,-7,(INT_MIN/10)*10},
	};
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt = {0};
	static struct sensor_channel_spec channels[] = {
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={1,1}},
	};
	struct sensor_channel*channel;
	device consumer={0};
	int value;
	unsigned int sample;
	int exp10;

	if(sensor_sim_init(&sim,channels,1)||sensor_sim_dt_init(&dt,&sim,false)||device_register(drv_system,sim.dev)){
		check(false,"construct a conversion-bound fixture");
		sensor_sim_destroy(&sim,&dt);
		return;
	}
	consumer.of=dt.consumer;
	channel=sensor_sim_register(&sim)?NULL:sensor_channel_get_index(&consumer,0);
	check(channel,"acquire a conversion-bound channel");
	if(!channel)
		goto done;
	for(sample=0;sample<ARRAY_SIZE(cases);sample++){
		sim.raw[0]=cases[sample].micro;
		check(
			!sensor_channel_read_scaled(channel,cases[sample].exp10,&value)&&value==cases[sample].expected,
			"match independent scaled unit values"
		);
	}
	sim.raw[0]=1;
	check(!sensor_channel_read_scaled(channel,0,&value)&&value==0,"truncate a positive sub-unit sample toward zero");
	sim.raw[0]=-1;
	check(!sensor_channel_read_scaled(channel,0,&value)&&value==0,"truncate a negative sub-unit sample toward zero");
	for(exp10=-27;exp10<=2;exp10++){
		sim.raw[0]=0;
		check(!sensor_channel_read_scaled(channel,exp10,&value)&&value==0,"zero scales across accepted exponents");
	}
	sim.raw[0]=INT64_MAX;
	value=123;
	check(sensor_channel_read_scaled(channel,-27,&value)==ERANGE,"reject positive overflow at the smallest exponent");
	check(value==123,"overflow leaves the scaled output unchanged");
	check(sensor_channel_read_scaled(channel,-7,&value)==ERANGE,"reject positive overflow near int32 scaling");
	sim.raw[0]=INT64_MIN;
	check(sensor_channel_read_scaled(channel,-27,&value)==ERANGE,"reject negative overflow at the smallest exponent");
	check(sensor_channel_read_scaled(channel,-7,&value)==ERANGE,"reject negative overflow near int32 scaling");
	sim.raw[0]=INT64_MAX;
	check(sensor_channel_read_scaled(channel,-3,&value)==ERANGE,"bound positive int64 conversion");
	sim.raw[0]=INT64_MIN;
	check(sensor_channel_read_scaled(channel,-3,&value)==ERANGE,"bound negative int64 conversion");
	check(sensor_channel_read_scaled(channel,4,&value)==ERANGE,"reject the first positive conversion exponent");
	check(sensor_channel_read_scaled(channel,-28,&value)==ERANGE,"reject the first negative conversion exponent");
	check(
		sensor_channel_read_scaled(NULL,0,&value)==EINVAL&&sensor_channel_read_scaled(channel,0,NULL)==EINVAL,
		"reject invalid scaled-read arguments"
	);
	sensor_channel_put(channel);
done:
	sensor_sim_destroy(&sim,&dt);
}

static void test_processed_rational_bounds(void)
{
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt = {0};
	static struct sensor_channel_spec channels[] = {
		{.type = SENSOR_TYPE_TEMPERATURE,
		 .flags = SENSOR_CH_RAW | SENSOR_CH_PROCESSED,
		 .scale = {1, 1}},
	};
	struct sensor_channel *channel;
	device consumer = {0};
	int64_t micro;

	if (sensor_sim_init(&sim, channels, 1)) {
		check(false, "construct processed rational fixture");
		sensor_sim_destroy(&sim, &dt);
		return;
	}
	sim.sensor.name = "sensor-rational";
	if (sensor_sim_dt_init(&dt, &sim, false) ||
	    device_register(drv_system, sim.dev) ||
	    sensor_sim_register(&sim)) {
		check(false, "construct processed rational fixture");
		sensor_sim_destroy(&sim, &dt);
		return;
	}
	consumer.of = dt.consumer;
	channel = sensor_channel_get_index(&consumer, 0);
	check(channel, "acquire a processed rational channel");
	if (channel) {
		sim.raw[0] = INT64_MAX;
		sim.channels[0].offset = 1;
		check(sensor_channel_read(channel, &micro) == 0 &&
		      micro == INT64_MAX,
		      "wrapped positive overflow still saturates upward");
		sim.channels[0].offset = 1;
		sim.channels[0].scale.num = 1;
		sim.channels[0].scale.den = 2;
		sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
		sim.raw[0] = INT64_MAX;
		check(sensor_channel_read(channel, &micro) == 0 &&
		      micro == INT64_MAX / 2 + 1,
		      "addition overflow is divided before final saturation");
		sim.channels[0].offset = 0;
		sim.channels[0].scale.num = 3;
		sim.channels[0].scale.den = 2;
		sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
		sim.raw[0] = INT64_MAX / 2;
		check(sensor_channel_read(channel, &micro) == 0 &&
		      micro == 6917529027641081854LL,
		      "product overflow is divided before final saturation");
		sim.channels[0].scale.num = UINT32_MAX;
		sim.channels[0].scale.den = UINT32_MAX;
		sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
		sim.raw[0] = INT64_MAX / 3;
		check(sensor_channel_read(channel, &micro) == 0 &&
		      micro == INT64_MAX / 3,
		      "wide product retains its quotient after division");
		sim.channels[0].scale.num = INT64_MAX;
		sim.channels[0].scale.den = UINT32_MAX;
		sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
		sim.raw[0] = INT64_MAX;
		check(sensor_channel_read(channel, &micro) == 0 &&
		      micro == INT64_MAX,
		      "division keeps an overflowing product in range");
		sim.channels[0].scale.num = INT64_MAX;
		sim.channels[0].scale.den = 1;
		sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
		sim.raw[0] = INT64_MIN;
		check(sensor_channel_read(channel, &micro) == 0 &&
		      micro == INT64_MIN,
		      "wrapped negative overflow still saturates downward");
		sensor_channel_put(channel);
	}
	sensor_sim_destroy(&sim, &dt);
}

static void test_combined_raw_processed(void){
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt = {0};
	static struct sensor_channel_spec channels[] = {
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW|SENSOR_CH_PROCESSED,.scale={3,2},.offset=-2},
	};
	struct sensor_channel*channel;
	device consumer={0};
	int64_t raw,micro;

	if(
		sensor_sim_init(&sim,channels,1)||sensor_sim_dt_init(&dt,&sim,false)||
		device_register(drv_system,sim.dev)||sensor_sim_register(&sim)
	){
		check(false,"construct combined raw/processed fixture");
		sensor_sim_destroy(&sim,&dt);
		return;
	}
	consumer.of=dt.consumer;
	channel=sensor_channel_get_index(&consumer,0);
	check(channel,"acquire a combined raw/processed channel");
	if(!channel)
		goto done;
	sim.raw[0]=5;
	check(sensor_channel_read_raw(channel,&raw)==0&&raw==5,"combined channels retain the provider raw sample");
	check(sensor_channel_read(channel,&micro)==0&&micro==4,"combined channels expose transformed micro-SI");
	sensor_scale_changed(&sim.sensor,0,(struct sensor_scale){8,2});
	check(sensor_channel_read(channel,&micro)==0&&micro==12,"updated scale applies to existing consumers");
	sensor_scale_changed(&sim.sensor,0,(struct sensor_scale){3,2});
	sim.raw[0]=INT64_MAX;
	check(!sensor_channel_read(channel,&micro)&&micro==INT64_MAX,
		"combined scaling saturates above INT64_MAX");
	sim.raw[0]=INT64_MIN;
	check(!sensor_channel_read(channel,&micro)&&micro==INT64_MIN,
		"combined scaling saturates below INT64_MIN");
	sim.channels[0].offset=INT64_MIN;
	sim.channels[0].scale.num=INT64_MIN;
	sim.channels[0].scale.den=1;
	sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
	sim.raw[0]=INT64_MIN;
	check(!sensor_channel_read(channel,&micro)&&micro==INT64_MAX,
		"positive int128 overflow saturates toward INT64_MAX");
	sim.raw[0]=INT64_MIN+1;
	check(!sensor_channel_read(channel,&micro)&&micro==INT64_MAX,
		"neighbor of int128 overflow saturates toward INT64_MAX");
	sim.channels[0].scale.den=UINT32_MAX;
	sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
	sim.raw[0]=INT64_MIN;
	check(!sensor_channel_read(channel,&micro)&&micro==INT64_MAX,
		"maximum unsigned denominator preserves positive overflow saturation");
	static const struct{
		int64_t value,offset,numerator;
		uint32_t denominator;
		int64_t expected;
	}bounds[]={
		{INT64_MAX,1,1,2,4611686018427387904LL},
		{INT64_MIN,-1,1,2,-4611686018427387904LL},
		{INT64_MIN,INT64_MIN,1,UINT32_MAX,-4294967297LL},
		{INT64_MIN,INT64_MIN,-1,UINT32_MAX,4294967297LL},
		{INT64_MAX,INT64_MAX,1,UINT32_MAX,4294967296LL},
		{INT64_MAX,0,2,3,6148914691236517204LL},
		{INT64_MIN,0,2,3,-6148914691236517205LL},
		{INT64_MIN,INT64_MAX,INT64_MIN,UINT32_MAX,2147483648LL},
		{INT64_MAX,INT64_MIN,1,2,0},
		{INT64_MIN,INT64_MAX,-1,2,0},
		{INT64_MIN,0,1,1,INT64_MIN},
		{INT64_MIN,0,-1,1,INT64_MAX},
		{INT64_MAX,INT64_MAX,INT64_MIN,UINT32_MAX,INT64_MIN},
		{UINT32_MAX-1,0,UINT32_MAX,UINT32_MAX,UINT32_MAX-1},
		{UINT32_MAX-2,0,UINT32_MAX,UINT32_MAX-1,UINT32_MAX-2},
		{UINT32_MAX-1,0,INT64_MAX,UINT32_MAX,9223372034707292158LL},
		{UINT32_MAX-1,0,INT64_MIN,UINT32_MAX,-9223372034707292159LL},
		{INT64_MAX,INT64_MIN,INT64_MAX,UINT32_MAX,-2147483648LL},
		{INT64_MIN,INT64_MIN,1,2,INT64_MIN},
		{INT64_MAX,INT64_MAX,1,2,INT64_MAX},
		{INT64_MIN,INT64_MIN,-1,2,INT64_MAX},
		{0,INT64_MIN,1,UINT32_MAX,-2147483648LL},
		{INT64_MAX,INT64_MIN,UINT32_MAX,UINT32_MAX,-1},
		{INT64_MAX,0,UINT32_MAX-1,UINT32_MAX,9223372034707292158LL},
		{INT64_MIN,0,UINT32_MAX-1,UINT32_MAX,-9223372034707292159LL},
	};
	for(size_t i=0;i<ARRAY_SIZE(bounds);i++){
		sim.raw[0]=bounds[i].value;
		sim.channels[0].offset=bounds[i].offset;
		sim.channels[0].scale.num=bounds[i].numerator;
		sim.channels[0].scale.den=bounds[i].denominator;
		sensor_scale_changed(&sim.sensor,0,sim.channels[0].scale);
		check(!sensor_channel_read(channel,&micro)&&micro==bounds[i].expected,
			"portable conversion preserves wide sums products signs truncation and saturation");
	}
	sensor_channel_put(channel);
done:
	sensor_sim_destroy(&sim,&dt);
}

static void test_failures(void){
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt = {0};
	static struct sensor_channel_spec channels[] = {
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={1,1}},
		{.type=SENSOR_TYPE_TEMPERATURE,.flags=SENSOR_CH_PROCESSED|SENSOR_CH_OUTPUT,.scale={1,1}},
	};
	struct sensor_channel*channel,*output;
	of_phandle_args args={0};
	device consumer={0};
	int64_t value;

	if(sensor_sim_init(&sim,channels,2)||sensor_sim_dt_init(&dt,&sim,false)||device_register(drv_system,sim.dev)){
		check(false,"construct a failure-path fixture");
		sensor_sim_destroy(&sim,&dt);
		return;
	}
	consumer.of=dt.consumer;
	if(sensor_sim_register(&sim)){
		check(false,"register the failure-path fixture");
		goto done;
	}
	sim.of_xlate_error=EIO;
	args.node=dt.provider;
	args.args_count=1;
	args.args[0]=0;
	check(!sensor_channel_get_args(&consumer,&args)&&errno==EIO,"of_xlate errors propagate");
	sim.of_xlate_error=0;
	args.args_count=1;
	args.args[0]=0;
	args.args[0]=UINT32_MAX;
	check(!sensor_channel_get_args(&consumer,&args)&&errno==ERANGE,"large Device Tree channel indices are rejected");
	args.args[0]=2;
	check(!sensor_channel_get_args(&consumer,&args)&&errno==ERANGE,"out-of-range channel indices are rejected");
	sim.error=EIO;
	channel=sensor_channel_get_index(&consumer,0);
	check(channel&&sensor_channel_read(channel,&value)==EIO,"read callback errors propagate");
	sim.error=0;
	output=sensor_channel_get_index(&consumer,1);
	sim.write_error=EIO;
	check(output&&sensor_channel_write(output,7)==EIO,"write callback errors propagate");
	sim.write_error=0;
	check(channel&&sensor_channel_write(channel,7)==EINVAL&&sensor_channel_write(NULL,7)==EINVAL,"validate output-write targets");
	args.args_count=0;
	args.args[0]=0;
	check(!sensor_channel_get_prop(&consumer,"missing-property",0)&&errno==ENOENT,"missing properties reject acquisition");
	sensor_channel_put(output);
	sensor_channel_put(channel);
done:
	sensor_sim_destroy(&sim,&dt);
}

static void test_zero_cells(void){
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt = {0};
	static struct sensor_channel_spec channels[] = {
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={1,1}},
	};
	struct sensor_channel*channel;
	device consumer={0};

	if(
		sensor_sim_init(&sim,channels,1)||sensor_sim_dt_init(&dt,&sim,true)||
		device_register(drv_system,sim.dev)||sensor_sim_register(&sim)
	){
		check(false,"construct a zero-cell binding fixture");
		sensor_sim_destroy(&sim,&dt);
		return;
	}
	consumer.of=dt.consumer;
	channel=sensor_channel_get_index(&consumer,0);
	check(channel,"default a zero-cell channel to index zero");
	sensor_channel_put(channel);
	sensor_sim_destroy(&sim,&dt);
}

static int blocked_read_operation(void*arg){
	struct blocked_state*state=arg;
	int64_t value;

	state->result=sensor_channel_read(state->handle,&value);
	complete(&state->done);
	return 0;
}

static int blocked_write_operation(void*arg){
	struct blocked_state*state=arg;

	state->result=sensor_channel_write(state->handle,123);
	complete(&state->done);
	return 0;
}

static int blocked_xlate_operation(void*arg){
	struct blocked_state*state=arg;
	struct sensor_channel*channel=sensor_channel_get_args(state->consumer,&state->args);

	state->result=channel?0:-errno;
	if(channel)
		sensor_channel_put(channel);
	complete(&state->done);
	return 0;
}

static int blocked_unregister_worker(void*arg){
	struct blocked_state*state=arg;

	complete(&state->unregister_started);
	sensor_sim_unregister(state->sim);
	complete_all(&state->unregister_done);
	return 0;
}

static struct blocked_state*register_hook_state;

static void blocked_register_hook(struct sensor_device*sensor){
	struct blocked_state*state=__atomic_load_n(&register_hook_state,__ATOMIC_ACQUIRE);
	if(!state||sensor!=&state->sim->sensor)return;
	complete(&state->entered);
	(void)selftest_wait_completion(&state->release);
}

static int blocked_register_worker(void*arg){
	struct blocked_state*state=arg;
	state->result=sensor_sim_register(state->sim);
	complete_all(&state->done);
	return 0;
}

static void test_registration_removal(void){
	static struct sensor_sim sim;
	static const struct sensor_channel_spec channels[]={
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={1,1}},
	};
	struct blocked_state state={.sim=&sim};
	struct blocked_state second={.sim=&sim};
	struct sensor_channel*channel=NULL;
	task*registrar=NULL,*remover=NULL,*second_remover=NULL;
	int64_t value;
	bool revoked=false;
	completion_init(&state.entered,"sensor-register-entered");
	completion_init(&state.release,"sensor-register-release");
	completion_init(&state.done,"sensor-register-done");
	completion_init(&state.unregister_started,"sensor-register-remove-started");
	completion_init(&state.unregister_done,"sensor-register-remove-done");
	completion_init(&second.unregister_started,"sensor-register-remove2-started");
	completion_init(&second.unregister_done,"sensor-register-remove2-done");
	if(sensor_sim_init(&sim,channels,1)){
		check(false,"create concurrent registration fixture");
		return;
	}
	__atomic_store_n(&register_hook_state,&state,__ATOMIC_RELEASE);
	sensor_test_set_register_hook(blocked_register_hook);
	registrar=task_create_kernel_ex("sensor-register",blocked_register_worker,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!registrar||task_start(registrar)){
		if(registrar)task_free(registrar);
		registrar=NULL;
		check(false,"start blocked sensor registration");
		goto out;
	}
	if(selftest_wait_completion(&state.entered))goto out;
	channel=sensor_channel_get_device(&sim.sensor,0);
	if(!channel){
		check(false,"acquire a sensor during registration");
		goto out;
	}
	remover=task_create_kernel_ex("sensor-register-remove",blocked_unregister_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!remover||task_start(remover)){
		if(remover)task_free(remover);
		remover=NULL;
		check(false,"start removal during registration");
		goto out;
	}
	if(selftest_wait_completion(&state.unregister_started))goto out;
	for(unsigned attempt=0;attempt<500;attempt++){
		if(sensor_channel_read(channel,&value)==ENODEV){
			revoked=true;
			break;
		}
		task_msleep(1);
	}
	check(revoked,"observe sensor revocation during publication");
	check(sensor_sim_register(&sim)==EEXIST,
		"reject registration during sensor teardown");
	second_remover=task_create_kernel_ex("sensor-register-remove2",blocked_unregister_worker,
		&second,TASK_PRIORITY_DEFAULT,false);
	if(!second_remover||task_start(second_remover)){
		if(second_remover)task_free(second_remover);
		second_remover=NULL;
		check(false,"start a second sensor removal");
		goto out;
	}
	if(selftest_wait_completion(&second.unregister_started))goto out;
	check(wait_for_completion_timeout(&state.unregister_done,50)==ETIMEDOUT,
		"removal waits for sensor publication");
	check(wait_for_completion_timeout(&second.unregister_done,50)==ETIMEDOUT,
		"concurrent removal waits for sensor teardown");
out:
	sensor_test_set_register_hook(NULL);
	__atomic_store_n(&register_hook_state,NULL,__ATOMIC_RELEASE);
	complete_all(&state.release);
	if(registrar)task_join(registrar,NULL);
	if(remover)task_join(remover,NULL);
	if(second_remover)task_join(second_remover,NULL);
	if(channel)sensor_channel_put(channel);
	if(registrar&&remover){
		check(!state.result,"finish registration before removal");
		check(!sim.sensor.ipcbus,"removal leaves no published sensor object");
	}
	if(!sim.sensor.core)sensor_ipcbus_unregister(&sim.sensor);
	sensor_sim_destroy(&sim,NULL);
}

static void test_serialized_provider_operations(void){
	static struct sensor_sim sim;
	static const struct sensor_channel_spec channels[]={
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={1,1}},
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW|SENSOR_CH_OUTPUT,.scale={1,1}},
	};
	struct blocked_state first={.sim=&sim},second={.sim=&sim};
	task*reader=NULL,*writer=NULL;
	int result;
	completion_init(&first.entered,"sensor-serial-entered");
	completion_init(&first.release,"sensor-serial-release");
	completion_init(&first.done,"sensor-serial-read-done");
	completion_init(&second.done,"sensor-serial-write-done");
	if(sensor_sim_init(&sim,channels,2)||sensor_sim_register(&sim)){
		check(false,"create provider serialization fixture");
		goto out;
	}
	first.handle=sensor_channel_get_device(&sim.sensor,0);
	second.handle=sensor_channel_get_device(&sim.sensor,1);
	if(!first.handle||!second.handle){
		check(false,"acquire provider serialization channels");
		goto out;
	}
	sim.block_read=true;
	sim.block_entered=&first.entered;
	sim.block_release=&first.release;
	reader=task_create_kernel_ex("sensor-serial-read",blocked_read_operation,&first,
		TASK_PRIORITY_DEFAULT,false);
	if(!reader||task_start(reader)){
		if(reader)task_free(reader);
		reader=NULL;
		check(false,"start blocked provider read");
		goto out;
	}
	if(selftest_wait_completion(&first.entered)){
		check(false,"enter blocked provider read");
		goto out;
	}
	writer=task_create_kernel_ex("sensor-serial-write",blocked_write_operation,&second,
		TASK_PRIORITY_DEFAULT,false);
	if(!writer||task_start(writer)){
		if(writer)task_free(writer);
		writer=NULL;
		check(false,"start concurrent provider write");
		goto out;
	}
	result=wait_for_completion_timeout(&second.done,50);
	check(result==ETIMEDOUT,"serialize provider write behind an active read");
out:
	complete_all(&first.release);
	if(reader)task_join(reader,NULL);
	if(writer)task_join(writer,NULL);
	if(first.handle)sensor_channel_put(first.handle);
	if(second.handle)sensor_channel_put(second.handle);
	sensor_sim_destroy(&sim,NULL);
}

static void test_blocked_provider_operations(void){
	static const int kinds[]={0,1,2};
	unsigned int kind;

	for(kind=0;kind<ARRAY_SIZE(kinds);kind++){
		static struct sensor_sim sim = {0};
		static struct sensor_sim_dt dt = {0};
		static struct sensor_channel_spec channels[] = {
			{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW|SENSOR_CH_PROCESSED,.scale={2,1}},
			{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW|SENSOR_CH_OUTPUT,.scale={1,1}},
		};
		struct blocked_state state={
			.sim=&sim,
			.dt=&dt,
			.args={.args_count=1},
		};
		device consumer={0};
		task*worker=NULL,*remover=NULL;

		if(
			sensor_sim_init(&sim,channels,2)||sensor_sim_dt_init(&dt,&sim,false)||
			device_register(drv_system,sim.dev)||sensor_sim_register(&sim)
		){
			check(false,"construct a blocked provider operation");
			goto done;
		}
		consumer.of=dt.consumer;
		state.consumer=&consumer;
		state.args.node=dt.provider;
		state.args.args_count=1;
		state.args.args[0]=kind==1?1:0;
		completion_init(&state.entered,"sensor-operation-entered");
		completion_init(&state.release,"sensor-operation-release");
		completion_init(&state.done,"sensor-operation-done");
		completion_init(&state.unregister_started,"sensor-operation-removal");
		completion_init(&state.unregister_done,"sensor-operation-removed");

		if(kind==2){
			sim.block_xlate=true;
			sim.block_entered=&state.entered;
			sim.block_release=&state.release;
			worker=task_create_kernel_ex("sensor-blocked-xlate",blocked_xlate_operation,&state,TASK_PRIORITY_DEFAULT,false);
		}else{
			state.handle=sensor_channel_get_index(&consumer,kind?1:0);
			check(state.handle,"acquire a handle for blocked operation");
			sim.block_read=kind==0;
			sim.block_write=kind==1;
			sim.block_entered=&state.entered;
			sim.block_release=&state.release;
			worker=task_create_kernel_ex(
				"sensor-blocked-op",kind?blocked_write_operation:blocked_read_operation,&state,TASK_PRIORITY_DEFAULT,false
			);
		}
		if(!worker||task_start(worker)){
			if(worker)task_free(worker);
			worker=NULL;
			goto fail;
		}
		if(selftest_wait_completion(&state.entered))
			goto fail;
		remover=task_create_kernel_ex("sensor-operation-remover",blocked_unregister_worker,&state,TASK_PRIORITY_DEFAULT,false);
		if(!remover||task_start(remover)){
			if(remover)task_free(remover);
			remover=NULL;
			goto fail;
		}
		if(selftest_wait_completion(&state.unregister_started))
			goto fail;
		complete(&state.release);
		bool removed=join_finished_worker(remover,&state.unregister_done);
		bool worked=join_finished_worker(worker,&state.done);
		if(removed&&worked)
			check(!state.result,"blocked provider operation completes");
		else
			check(false,"blocked provider operation joins");
		if(state.handle){
			int result=kind==1?sensor_channel_write(state.handle,7):sensor_channel_read(state.handle,&(int64_t){0});

			check(result==ENODEV,"retained handle returns ENODEV after removal");
			sensor_channel_put(state.handle);
			state.handle=NULL;
		}
		worker=remover=NULL;
		goto done;
fail:
		check(false,"deterministic provider removal blocks in callback");
		complete_all(&state.release);
done:
		if(worker)
			task_join(worker,NULL);
		if(remover)
			task_join(remover,NULL);
		if(state.handle)
			sensor_channel_put(state.handle);
		sensor_sim_destroy(&sim,&dt);
	}
}

static int reader_worker(void*arg){
	struct concurrency_state*state=arg;
	unsigned int i;
	int64_t value;
	struct sensor_channel*handle;

	handle=state->handle;
	state->handle=NULL;

	for(i=0;i<256;i++){
		struct sensor_channel*channel;
		int r;

		channel=sensor_channel_get_index(state->consumer,0);
		if(!channel){
			if(errno!=EPROBE_DEFER||!__atomic_load_n(&state->revoking,__ATOMIC_ACQUIRE))
				__atomic_add_fetch(&state->errors,1,__ATOMIC_RELAXED);
			else
				break;
			continue;
		}
		r=sensor_channel_read(channel,&value);
		if(!r){
			__atomic_add_fetch(&state->reads,1,__ATOMIC_RELAXED);
			complete(&state->first_read);
			if(selftest_wait_completion(&state->unregister_started))
				__atomic_add_fetch(&state->errors,1,__ATOMIC_RELAXED);
		}else if(r==ENODEV)
			__atomic_add_fetch(&state->enodev,1,__ATOMIC_RELAXED);
		else
			__atomic_add_fetch(&state->errors,1,__ATOMIC_RELAXED);
		sensor_channel_put(channel);
	}
	if(selftest_wait_completion(&state->unregister_done))
		__atomic_add_fetch(&state->errors,1,__ATOMIC_RELAXED);
	if(handle){
		int r=sensor_channel_read(handle,&value);

		if(r==ENODEV)
			__atomic_add_fetch(&state->enodev,1,__ATOMIC_RELAXED);
		else
			__atomic_add_fetch(&state->errors,1,__ATOMIC_RELAXED);
		sensor_channel_put(handle);
	}
	complete_all(&state->reader_done);
	return 0;
}

static int unregister_worker(void*arg){
	struct concurrency_state*state=arg;

	__atomic_store_n(&state->revoking,true,__ATOMIC_RELEASE);
	complete_all(&state->unregister_started);
	sensor_sim_unregister(state->sim);
	complete_all(&state->unregister_done);
	return 0;
}

static bool join_waited_worker(task*worker,int result){
	(void)task_join(worker,NULL);
	return !result;
}

static bool join_finished_worker(task*worker,completion*done){
	return join_waited_worker(worker,selftest_wait_completion(done));
}

typedef struct delayed_join_state{
	completion done;
	completion release;
	bool finished;
}delayed_join_state;

static int delayed_join_worker(void*arg){
	delayed_join_state*state=arg;
	selftest_wait_completion(&state->release);
	__atomic_store_n(&state->finished,true,__ATOMIC_RELEASE);
	complete(&state->done);
	return 0;
}

static void test_join_timeout(void){
	delayed_join_state state={0};
	completion_init(&state.done,"sensor-delayed-join");
	completion_init(&state.release,"sensor-delayed-release");
	task*worker=task_create_kernel_ex("sensor-delayed-join",delayed_join_worker,&state,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start a delayed sensor fixture worker");
		if(worker)task_free(worker);
		return;
	}
	int result=wait_for_completion_timeout(&state.done,1);
	complete(&state.release);
	bool timely=join_waited_worker(worker,result);
	bool finished=__atomic_load_n(&state.finished,__ATOMIC_ACQUIRE);
	check(result==ETIMEDOUT&&!timely&&finished,"timeout joins the worker before releasing its stack fixture");
	if(!finished)task_join(worker,NULL);
}

static void test_concurrent_unregister(void){
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt = {0};
	static struct sensor_channel_spec channels[] = {
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={1,1}},
	};
	struct concurrency_state state={
		.sim=&sim,
		.dt=&dt,
	};
	device consumer={0};
	task*reader=NULL,*remover=NULL;
	struct sensor_channel*channel;

	completion_init(&state.first_read,"sensor-first-read");
	completion_init(&state.unregister_started,"sensor-unregister-start");
	completion_init(&state.unregister_done,"sensor-unregister-done");
	completion_init(&state.reader_done,"sensor-reader-done");
	if(sensor_sim_init(&sim,channels,1)||sensor_sim_dt_init(&dt,&sim,false)||device_register(drv_system,sim.dev)){
		check(false,"construct a concurrent removal fixture");
		goto done;
	}
	if(sensor_sim_register(&sim)){
		check(false,"register the concurrent removal fixture");
		goto done;
	}
	consumer.of=dt.consumer;
	state.consumer=&consumer;
	channel=sensor_channel_get_index(&consumer,0);
	check(channel,"retain a handle before concurrent removal");
	if(!channel)
		goto unregister;
	state.handle=channel;
	reader=task_create_kernel_ex("sensor-readers",reader_worker,&state,TASK_PRIORITY_DEFAULT,false);
	if(!reader||task_start(reader)){
		check(false,"start concurrent sensor readers");
		if(reader)
			task_free(reader);
		reader=NULL;
		sensor_channel_put(channel);
		state.handle=NULL;
		goto unregister;
	}
	if(selftest_wait_completion(&state.first_read)){
		check(false,"observe a concurrent sensor read");
		goto unregister;
	}
	remover=task_create_kernel_ex("sensor-remover",unregister_worker,&state,TASK_PRIORITY_DEFAULT,false);
	if(!remover||task_start(remover)){
		check(false,"start concurrent provider removal");
		if(remover)
			task_free(remover);
		remover=NULL;
		goto unregister;
	}
	if(!join_finished_worker(remover,&state.unregister_done)){
		check(false,"provider removal joins within the test timeout");
	}
	remover=NULL;
	if(!join_finished_worker(reader,&state.reader_done)){
		check(false,"concurrent readers join within the test timeout");
	}
	reader=NULL;
	check(state.reads&&state.enodev&&!state.errors,"concurrent reads complete and end in ENODEV");
	check(!sensor_channel_get_index(&consumer,0)&&errno==EPROBE_DEFER,"new consumers cannot acquire a revoked provider");
	goto done;
unregister:
	__atomic_store_n(&state.revoking,true,__ATOMIC_RELEASE);
	complete_all(&state.unregister_started);
	sensor_sim_unregister(&sim);
	complete_all(&state.unregister_done);
	if(reader){
		check(join_finished_worker(reader,&state.reader_done),"join readers after setup failure");
		reader=NULL;
	}
done:
	if(reader)
		task_join(reader,NULL);
	if(remover)
		task_join(remover,NULL);
	sensor_sim_destroy(&sim,&dt);
}

static void test_multiple_sensors_per_device(void){
	static struct sensor_sim first,second;
	static struct sensor_sim_dt fixture;
	static const struct sensor_channel_spec channels[]={
		{.type=SENSOR_TYPE_ACCEL,.flags=SENSOR_CH_RAW,.scale={1,1}},
	};
	struct sensor_channel*first_channel=NULL,*second_channel=NULL;
	struct sensor_channel*resolved=NULL;
	of_phandle_args bridge_args;
	device consumer={0};
	int64_t value;
	if(sensor_sim_init(&first,channels,1)||sensor_sim_init(&second,channels,1)){
		check(false,"create shared-device sensor fixtures");
		goto out;
	}
	second.sensor.dev=first.dev;
	if(sensor_sim_dt_init(&fixture,&first,false)||device_register(drv_system,first.dev)){
		check(false,"create shared-device sensor DT");
		goto out;
	}
	consumer.of=fixture.consumer;
	first.raw[0]=123;
	second.raw[0]=456;
	if(sensor_sim_register(&first)){
		check(false,"register first shared-device sensor");
		goto out;
	}
	if(sensor_sim_register(&second)){
		check(false,"register multiple sensors with the same device and name");
		goto out;
	}
	check(true,"register multiple sensors with the same device and name");
	first_channel=sensor_channel_get_device(&first.sensor,0);
	second_channel=sensor_channel_get_device(&second.sensor,0);
	check(first_channel&&second_channel&&
		!sensor_channel_read(first_channel,&value)&&value==123&&
		!sensor_channel_read(second_channel,&value)&&value==456,
		"shared-device sensors retain independent channels");
	resolved=sensor_channel_get_index(&consumer,0);
	check(!resolved&&errno==EEXIST,"reject ambiguous shared-device DT translation");
	if(resolved){sensor_channel_put(resolved);resolved=NULL;}
	second.sensor.thermal_bridge=true;
	resolved=sensor_channel_get_index(&consumer,0);
	check(resolved&&!sensor_channel_read(resolved,&value)&&value==123,
		"an io lookup takes the provider rather than its thermal bridge");
	if(resolved){sensor_channel_put(resolved);resolved=NULL;}
	if(!of_parse_phandle_with_args(&consumer.of,"io-channels","#io-channel-cells",0,&bridge_args)){
		resolved=sensor_channel_get_of(&bridge_args);
		check(resolved&&!sensor_channel_read(resolved,&value)&&value==456,
			"a thermal lookup takes the thermal bridge rather than the provider");
		if(resolved){sensor_channel_put(resolved);resolved=NULL;}
	}else check(false,"parse the shared-device DT channel");
	second.sensor.thermal_bridge=false;
	second.of_xlate_error=ENOENT;
	resolved=sensor_channel_get_index(&consumer,0);
	check(resolved&&!sensor_channel_read(resolved,&value)&&value==123,
		"select the matching shared-device DT provider");
	if(resolved){sensor_channel_put(resolved);resolved=NULL;}
	sensor_sim_unregister(&first);
	check(first_channel&&sensor_channel_read(first_channel,&value)==ENODEV&&
		second_channel&&!sensor_channel_read(second_channel,&value)&&value==456,
		"removing one shared-device sensor preserves the other");
out:
	if(first_channel)sensor_channel_put(first_channel);
	if(second_channel)sensor_channel_put(second_channel);
	sensor_sim_destroy(&first,&fixture);
	sensor_sim_destroy(&second,NULL);
}

static int sensor_core_selftest(void){
	static struct sensor_sim sim = {0};
	static struct sensor_sim_dt dt_storage = {0};
	struct sensor_sim_dt*dt=&dt_storage;
	static struct sensor_channel_spec channels[] = {
		{.type=SENSOR_TYPE_VOLTAGE,.flags=SENSOR_CH_RAW,.scale={3,2},.offset=-2},
		{.type=SENSOR_TYPE_TEMPERATURE,.flags=SENSOR_CH_PROCESSED,.scale={1,1}},
	};
	struct sensor_channel*channel;
	device consumer={0};
	int64_t raw,micro;
	enum sensor_type type;
	uint32_t flags;

	passed=0;
	failed=0;
	if(sensor_sim_init(&sim,channels,2)||sensor_sim_dt_init(dt,&sim,false)){
		check(false,"construct a sensor core fixture");
		goto done;
	}
	consumer.of=dt->consumer;
	check(!sensor_channel_get_index(&consumer,0)&&errno==EPROBE_DEFER,
		"defer while the DT provider device is absent");
	if(device_register(drv_system,sim.dev)){
		check(false,"register a sensor fixture device");
		goto done;
	}
	check(
		dt->provider.node!=dt->consumer.node&&
		of_path_offset(dt->tree,"/sensor-provider")==dt->provider.node&&
		of_path_offset(dt->tree,"/sensor-consumer")==dt->consumer.node&&
		fdt_get_phandle(dt->tree,dt->provider.node)==1,
		"Device Tree resolves distinct provider and consumer nodes"
	);
	check(!sensor_channel_get_index(&consumer,0)&&errno==EPROBE_DEFER,"reject unregistered providers");
	check(sensor_sim_register(&sim)==0,"register the unified sensor device");
	sim.raw[0]=5;
	sim.raw[1]=-750000;
	channel=sensor_channel_get_index(&consumer,0);
	check(channel,"acquire a sensor channel");
	check(channel&&sensor_channel_get_info(channel,&type,&flags)==0&&type==SENSOR_TYPE_VOLTAGE&&flags==SENSOR_CH_RAW,"query channel type and flags");
	check(channel&&sensor_channel_read(channel,&micro)==0&&micro==5,"RAW-only channels return untransformed samples");
	check(channel&&sensor_channel_read_raw(channel,&raw)==0&&raw==5,"retain raw samples");
	sim.raw[0]=INT64_MAX;
	check(channel&&sensor_channel_read(channel,&micro)==0&&micro==INT64_MAX,"RAW-only channels retain the positive int64 boundary");
	sim.raw[0]=INT64_MIN;
	check(channel&&sensor_channel_read(channel,&micro)==0&&micro==INT64_MIN,"RAW-only channels retain the negative int64 boundary");
	sim.raw[0]=5;
	sensor_channel_put(channel);
	channel=sensor_channel_get_index(&consumer,1);
	check(channel,"acquire a processed channel");
	check(channel&&sensor_channel_read(channel,&micro)==0&&micro==-750000,"keep processed micro-SI values exact");
	sensor_channel_put(channel);
	channel=sensor_channel_get(&consumer,"test");
	check(channel,"resolve io-channel-names through the Device Tree");
	sensor_channel_put(channel);
	channel=sensor_channel_get_index(&consumer,0);
	check(channel,"retain a consumer across provider removal");
	sensor_sim_unregister(&sim);
	check(channel&&sensor_channel_read(channel,&micro)==ENODEV,"revoked consumer reads return ENODEV");
	check(channel&&sensor_channel_get_info(channel,&type,&flags)==ENODEV,"revoked channel metadata returns ENODEV");
	sensor_channel_put(channel);
	check(!sensor_channel_get_index(&consumer,0)&&errno==EPROBE_DEFER,"revoked providers fail acquisition");
	sensor_sim_destroy(&sim,dt);
	test_registration_validation();
	test_multiple_sensors_per_device();
	test_conversion_bounds();
	test_processed_rational_bounds();
	test_combined_raw_processed();
	test_failures();
	test_zero_cells();
	test_serialized_provider_operations();
	test_registration_removal();
	test_blocked_provider_operations();
	test_join_timeout();
	for(unsigned repeat=0;repeat<10;repeat++)
		test_concurrent_unregister();
	goto log;
done:
	sensor_sim_destroy(&sim,dt);
log:
	log_info("sensor core self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(sensor_core,"sensor-core","Unified sensor core model",sensor_core_selftest,SELFTEST_DEFAULT);
