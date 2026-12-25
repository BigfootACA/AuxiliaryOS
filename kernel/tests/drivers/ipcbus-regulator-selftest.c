/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-regulator-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/power/regulator.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include"../../drivers/power/regulator/core/regulator-private.h"

static unsigned passed,failed;
static uint8_t property_value[8192];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static bool get_bool(ipcbus_view view,const char*name,bool*out){
	return ipcbus_view_bool(ipcbus_view_get(view,name),out);
}

static int read_text(const char*path,char*text,size_t size,size_t*done){
	file*file=NULL;
	int r=file_open(NULL,&file,path,FILE_READ);
	if(r)return r;
	r=file_read(file,text,size-1,done);
	file_unref(file);
	if(!r)text[*done]=0;
	return r;
}

struct mock_rail{
	bool enabled;
	bool bypass;
	unsigned selector,sets,enables,disables,mode;
	int current_limit,load;
};

static int mock_enable(regulator_dev*rdev){
	struct mock_rail*rail=regulator_get_drvdata(rdev);
	rail->enabled=true,rail->enables++;
	return 0;
}

static int mock_disable(regulator_dev*rdev){
	struct mock_rail*rail=regulator_get_drvdata(rdev);
	rail->enabled=false,rail->disables++;
	return 0;
}

static int mock_enabled(regulator_dev*rdev){
	return ((struct mock_rail*)regulator_get_drvdata(rdev))->enabled?1:0;
}

static int mock_enabled_error(regulator_dev*rdev){
	(void)rdev;
	return -EIO;
}

static int mock_enabled_positive(regulator_dev*rdev){
	(void)rdev;
	return 2;
}

static int mock_get_selector(regulator_dev*rdev){
	return (int)((struct mock_rail*)regulator_get_drvdata(rdev))->selector;
}

static int mock_set_selector(regulator_dev*rdev,unsigned selector){
	struct mock_rail*rail=regulator_get_drvdata(rdev);
	rail->selector=selector,rail->sets++;
	return 0;
}

static int mock_get_current_limit(regulator_dev*rdev){
	return ((struct mock_rail*)regulator_get_drvdata(rdev))->current_limit;
}

static int mock_set_current_limit(regulator_dev*rdev,int min_uA,int max_uA){
	struct mock_rail*rail=regulator_get_drvdata(rdev);
	(void)min_uA;
	rail->current_limit=max_uA;
	return 0;
}

static int mock_set_load(regulator_dev*rdev,int load_uA){
	((struct mock_rail*)regulator_get_drvdata(rdev))->load=load_uA;
	return 0;
}

static unsigned mock_get_mode(regulator_dev*rdev){
	return ((struct mock_rail*)regulator_get_drvdata(rdev))->mode;
}

static int mock_get_bypass(regulator_dev*rdev,bool*enable){
	*enable=((struct mock_rail*)regulator_get_drvdata(rdev))->bypass;
	return 0;
}

static const regulator_ops mock_ops={
	.enable=mock_enable,
	.disable=mock_disable,
	.is_enabled=mock_enabled,
	.get_voltage_sel=mock_get_selector,
	.set_voltage_sel=mock_set_selector,
	.get_current_limit=mock_get_current_limit,
	.set_current_limit=mock_set_current_limit,
	.set_load=mock_set_load,
	.get_mode=mock_get_mode,
	.get_bypass=mock_get_bypass,
};

static const regulator_ops mock_unknown_ops={
	.enable=mock_enable,.disable=mock_disable,
	.get_voltage_sel=mock_get_selector,.set_voltage_sel=mock_set_selector,
	.get_mode=mock_get_mode,
};

static const regulator_ops mock_error_ops={
	.enable=mock_enable,.disable=mock_disable,
	.is_enabled=mock_enabled_error,.get_mode=mock_get_mode,
};

static const regulator_ops mock_positive_ops={
	.enable=mock_enable,.disable=mock_disable,
	.is_enabled=mock_enabled_positive,.get_mode=mock_get_mode,
};

static int recv_changed(ipcbus_kconn*conn,int64_t*users,bool*enabled){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<8;attempt++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type!=IPCBUS_MSG_EVENT){
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			continue;
		}
		ipcbus_view view=ipcbus_kconn_value(conn,&ent);
		r=ipcbus_view_int(ipcbus_view_get(view,"users"),users)?0:EBADMSG;
		if(!r){
			ipcbus_view value=ipcbus_view_get(view,"enabled");
			r=value.at&&ipcbus_view_type(value)==IPCBUS_TYPE_BOOL?0:EBADMSG;
			if(!r&&!ipcbus_view_bool(value,enabled))r=EBADMSG;
		}
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		return r;
	}
	return EAGAIN;
}

static int state_users(const char*path,int64_t*users){
	ipcbus_view value;
	int r;
	if((r=get(path,"State",&value)))return r;
	return ipcbus_view_int(ipcbus_view_get(value,"users"),users)?0:EBADMSG;
}

static int regulator_selftest(void){
	struct mock_rail rail={.selector=1,.mode=REGULATOR_MODE_NORMAL};
	struct mock_rail protected={.selector=1,.mode=REGULATOR_MODE_NORMAL};
	regulation_constraints constraints={.min_uV=900000,.max_uV=1200000,
		.min_uA=100,.max_uA=500};
	regulator_desc desc={
		.name="ipcbus-regulator-test",
		.ops=&mock_ops,
		.n_voltages=4,
		.min_uV=900000,
		.uV_step=100000,
	};
	regulator_desc always_desc={
		.name="ipcbus-regulator-always-test",
		.ops=&mock_ops,
		.n_voltages=4,
		.min_uV=900000,
		.uV_step=100000,
	};
	regulator_desc bypass_supply_desc={
		.name="ipcbus-regulator-bypass-supply",
		.n_voltages=1,.fixed_uV=1200000,
	};
	regulator_dev bypass_supply={.desc=&bypass_supply_desc};
	device dev={0},always_dev={0};
	regulator_config config={.dev=&dev,.driver_data=&rail,
		.constraints=constraints};
	regulator_config always_config={.dev=&always_dev,
		.driver_data=&protected};
	regulator_dev*tested=NULL,*always=NULL,*unknown=NULL;
	regulator_dev*error_state=NULL,*positive_state=NULL;
	regulator*first=NULL,*second=NULL,*third=NULL,*unused=NULL;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	char base[160],path[192],always_path[192],text[64],expected[64];
	size_t done=0;
	unsigned tested_id=0,always_id=0;
	int64_t users,number;
	bool enabled,flag;
	passed=failed=0;
	strlcpy(dev.id,"ipcbus-regulator-test",sizeof(dev.id));
	strlcpy(always_dev.id,"ipcbus-regulator-always",sizeof(always_dev.id));
	always_config.constraints=constraints;
	always_config.constraints.always_on=true;
	if(!check((tested=regulator_register(&desc,&config))!=NULL,
	   "register a synthetic regulator"))goto out;
	tested_id=tested->id;
	mutex_init(&bypass_supply.lock,"regulator-bypass-supply");
	if(kobject_bus_path(base,sizeof(base),"/kernel/power/regulator",dev.id)||
	   snprintf(path,sizeof(path),"%s/regulator0",base)>=(int)sizeof(path)){
		check(false,"format the regulator object path");
		goto out;
	}
	if(!check(!get(path,"Info",&value),"read regulator Info"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_MAP,"Info is a map");
	number=0;
	check(ipcbus_view_int(ipcbus_view_get(value,"min_uv"),&number)&&
		number==900000,"Info reports the minimum voltage");
	check(ipcbus_view_int(ipcbus_view_get(value,"max_uv"),&number)&&
		number==1200000,"Info reports the maximum voltage");
	check(get_bool(value,"always_on",&flag)&&!flag,
		"Info reports a non-always-on rail");
	check(get_bool(value,"can_set_voltage",&flag)&&flag,
		"Info reports voltage control");
	if(!check(!get(path,"Constraints",&value),"read regulator Constraints"))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"min_uv"),&number)&&
		number==900000,"Constraints reports the minimum");
	check(ipcbus_view_int(ipcbus_view_get(value,"max_uv"),&number)&&
		number==1200000,"Constraints reports the maximum");
	if(!check(!get(path,"State",&value),"read regulator State"))goto out;
	check(get_bool(value,"enabled",&flag)&&!flag,"State starts disabled");
	check(ipcbus_view_int(ipcbus_view_get(value,"users"),&number)&&!number,
		"State starts with no users");
	check(ipcbus_view_int(ipcbus_view_get(value,"voltage_uv"),&number)&&
		number==1000000,"State reports the current voltage");
	check(ipcbus_view_type(ipcbus_view_get(value,"mode"))==
		IPCBUS_TYPE_STRING,"State reports a mode string");
	if(!check(!get(path,"Consumers",&value),"read regulator Consumers"))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"count"),&number)&&!number,
		"Consumers starts empty");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/type",
		tested_id);
	if(!check(!read_text(expected,text,sizeof(text),&done),
		"read the Linux regulator type"))goto out;
	check(!strcmp(text,"voltage\n"),"type reports voltage");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/min_microamps",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==100,
		"min_microamps reports the constraint");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/max_microamps",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==500,
		"max_microamps reports the constraint");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/microamps",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done),
		"microamps is visible with a current-limit reader");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/bypass",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&!strcmp(text,"disabled\n"),
		"bypass is visible with a bypass reader");
	rail.bypass=true;
	check(!read_text(expected,text,sizeof(text),&done)&&!strcmp(text,"enabled\n"),
		"bypass reports the provider state");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/microvolts",
		tested_id);
	tested->supply=NULL;
	check(regulator_rdev_voltage(tested)==-EPROBE_DEFER,
		"bypassed voltage defers when the rail has no supply");
	tested->supply=&bypass_supply;
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==1200000,
		"bypassed voltage reads the supply voltage");
	tested->supply=NULL;
	rail.bypass=false;
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/suspend_mem_state",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&!strcmp(text,"disabled\n"),
		"suspend state is always visible like Linux");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/requested_microamps",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==0,
		"requested_microamps reports the aggregate load");
	first=regulator_get(NULL,desc.name);
	second=regulator_get(NULL,desc.name);
	if(!check(first&&second,"open two consumer votes"))goto out;
	check(!regulator_set_load(first,100),
		"set a load on the first disabled consumer");
	check(!regulator_set_load(second,200),
		"set a load on the second disabled consumer");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/requested_microamps",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==0,
		"requested_microamps excludes disabled consumers");
	check(!regulator_enable(first),"enable the first consumer vote");
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==100,
		"requested_microamps includes an enabled consumer load");
	check(!regulator_enable(second),"enable the second consumer vote");
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==300,
		"requested_microamps sums enabled consumer loads");
	check(!regulator_enable(first),"repeat the first consumer enable");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/num_users",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==2,
		"repeated enable on one handle does not add a regulator user");
	check(!regulator_set_voltage(first,1100000,1200000),
		"first consumer requests a voltage");
	check(!regulator_set_voltage(second,1000000,1200000),
		"second consumer requests a compatible voltage");
	check(rail.selector==2,"the aggregated voltage picks 1.1 V");
	if(!check(!state_users(path,&users),"read State after the votes"))goto out;
	check(users==2,"State counts both consumer votes");
	if(!check(!get(path,"State",&value),"read voltage State"))goto out;
	check(get_bool(value,"enabled",&flag)&&flag,
		"State reports the enabled aggregation");
	check(ipcbus_view_int(ipcbus_view_get(value,"voltage_uv"),&number)&&
		number==1100000,"State reports the aggregated voltage");
	if(!check(!get(path,"Consumers",&value),"read the consumer snapshot"))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"count"),&number)&&number==2,
		"Consumers counts both votes");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/state",
		tested_id);
	if(!check(!read_text(expected,text,sizeof(text),&done),
	   "read the sysfs state parity view"))goto out;
	check(!strcmp(text,"enabled\n"),"sysfs state matches the bus state");
	snprintf(expected,sizeof(expected),
		"/sys/class/regulator/regulator.%u/microvolts",tested_id);
	if(!check(!read_text(expected,text,sizeof(text),&done),
	   "read the sysfs microvolts parity view"))goto out;
	check(strtol(text,NULL,10)==1100000,
		"sysfs microvolts matches the bus voltage");
	snprintf(expected,sizeof(expected),
	   "/sys/class/regulator/regulator.%u/num_users",tested_id);
	if(!check(!read_text(expected,text,sizeof(text),&done),
	   "read the sysfs num_users parity view"))goto out;
	check(strtol(text,NULL,10)==2,"sysfs users match the bus users");
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),
		"subscribe to regulator changes");
	check(!regulator_disable(first),"drop the first consumer vote");
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==2,
		"one repeated enable keeps the regulator user");
	check(!recv_changed(conn,&users,&enabled)&&users==2&&enabled,
		"a repeated enable change publishes the unchanged provider user count");
	check(!regulator_disable(first),"drop the repeated first consumer vote");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/requested_microamps",
		tested_id);
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==200,
		"requested_microamps drops a disabled consumer load");
	check(!recv_changed(conn,&users,&enabled)&&users==1&&enabled,
		"Changed publishes the surviving vote");
	if(!check(!state_users(path,&users),"read State after one vote"))goto out;
	check(users==1,"one consumer vote remains");
	check(!regulator_disable(second),"drop the second consumer vote");
	check(!read_text(expected,text,sizeof(text),&done)&&strtol(text,NULL,10)==0,
		"requested_microamps clears after all consumers disable");
	check(!regulator_set_load(first,0)&&!regulator_set_load(second,0),
		"clear consumer loads before releasing their handles");
	if(!check(!state_users(path,&users),"read State after all votes"))goto out;
	check(!users,"all consumer votes are released");
	if(!check(!get(path,"State",&value),"read disabled State"))goto out;
	check(get_bool(value,"enabled",&flag)&&!flag,
		"the rail is disabled without votes");
	regulator_put(first),first=NULL;
	regulator_put(second),second=NULL;
	check(!regulator_unregister(tested),"unregister the synthetic regulator");
	tested=NULL;
	check(get(path,"Info",&value)==ENOENT,
		"unregistering withdraws the regulator object");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/state",
		tested_id);
	check(read_text(expected,text,sizeof(text),&done)!=0,
		"the sysfs regulator view is gone");
	{
		regulator_desc unknown_desc=desc;
		regulator_config unknown_config=config;
		device unknown_dev={0};
		char unknown_path[192];
		strlcpy(unknown_dev.id,"ipcbus-regulator-unknown",sizeof(unknown_dev.id));
		unknown_config.dev=&unknown_dev;
		unknown_desc.ops=&mock_unknown_ops;
		rail.mode=REGULATOR_MODE_INVALID;
		check((unknown=regulator_register(&unknown_desc,&unknown_config))!=NULL,
			"register a regulator without is_enabled");
		if(unknown){
			snprintf(unknown_path,sizeof(unknown_path),
				"/sys/class/regulator/regulator.%u/state",unknown->id);
			check(read_text(unknown_path,text,sizeof(text),&done)!=0,
				"a regulator without is_enabled hides state");
			snprintf(unknown_path,sizeof(unknown_path),
				"/sys/class/regulator/regulator.%u/opmode",unknown->id);
			check(!read_text(unknown_path,text,sizeof(text),&done)&&
				!strcmp(text,"unknown\n"),
				"an invalid provider mode renders as unknown");
			check(regulator_rdev_mode(unknown)==REGULATOR_MODE_INVALID,
				"an invalid provider mode remains invalid at the regulator API");
			check(!regulator_unregister(unknown),"unregister the unknown-state regulator");
			unknown=NULL;
		}
	}
	{
		regulator_desc error_desc=desc;
		regulator_config error_config=config;
		device error_dev={0};
		char error_path[192];
		strlcpy(error_dev.id,"ipcbus-regulator-error",sizeof(error_dev.id));
		error_config.dev=&error_dev;
		error_desc.ops=&mock_error_ops;
		check((error_state=regulator_register(&error_desc,&error_config))!=NULL,
			"register a regulator with a failing state reader");
		if(error_state){
			snprintf(error_path,sizeof(error_path),
				"/sys/class/regulator/regulator.%u/state",error_state->id);
			check(!read_text(error_path,text,sizeof(text),&done)&&
				!strcmp(text,"unknown\n"),
				"a failing state reader renders as unknown");
			check(!regulator_unregister(error_state),
				"unregister the failing-state regulator");
			error_state=NULL;
		}
	}
	{
		regulator_desc positive_desc=desc;
		regulator_config positive_config=config;
		device positive_dev={0};
		char positive_path[192];
		strlcpy(positive_dev.id,"ipcbus-regulator-positive",sizeof(positive_dev.id));
		positive_config.dev=&positive_dev;
		positive_desc.ops=&mock_positive_ops;
		check((positive_state=regulator_register(&positive_desc,&positive_config))!=NULL,
			"register a regulator with a positive state reader");
		if(positive_state){
			snprintf(positive_path,sizeof(positive_path),
				"/sys/class/regulator/regulator.%u/state",positive_state->id);
			check(!read_text(positive_path,text,sizeof(text),&done)&&
				!strcmp(text,"enabled\n"),
				"a positive state reader renders as enabled");
			check(!regulator_unregister(positive_state),
				"unregister the positive-state regulator");
			positive_state=NULL;
		}
	}
	if(!check((always=regulator_register(&always_desc,&always_config))!=NULL,
	   "register a protected always-on rail"))goto out;
	always_id=always->id;
	if(kobject_bus_path(base,sizeof(base),"/kernel/power/regulator",
	   always_dev.id)||snprintf(always_path,sizeof(always_path),
		   "%s/regulator0",base)>=(int)sizeof(always_path)){
		check(false,"format the always-on object path");
		goto out;
	}
	if(!check(!get(always_path,"Info",&value),"read always-on Info"))goto out;
	check(get_bool(value,"always_on",&flag)&&flag,
		"Info marks the protected rail always-on");
	if(!check(!get(always_path,"State",&value),"read always-on State"))
		goto out;
	check(get_bool(value,"enabled",&flag)&&flag,
		"the protected rail is enabled at registration");
	check(ipcbus_view_int(ipcbus_view_get(value,"users"),&number)&&number==1,
		"the protected rail carries its boot reference");
	third=regulator_get(NULL,always_desc.name);
	if(!check(third,"open the protected rail consumer"))goto out;
	check(!regulator_enable(third),"add a protected rail consumer vote");
	if(!check(!state_users(always_path,&users),"read protected users"))goto out;
	check(users==2,"the protected rail aggregates both votes");
	check(!regulator_disable(third),"release the protected rail consumer vote");
	regulator_put(third),third=NULL;
	unused=regulator_get(NULL,always_desc.name);
	if(!check(unused,"open an unvoted protected rail handle"))goto out;
	check(regulator_disable(unused)==EPERM,
		"an unvoted handle cannot undo the always-on reference");
	regulator_put(unused),unused=NULL;
	check(regulator_unregister(always)==EBUSY,
		"a protected rail with a boot reference cannot unregister");
	mutex_lock_uninterruptible(&always->lock);
	always->use_count=0;
	mutex_unlock(&always->lock);
	check(!regulator_unregister(always),"retire the protected test rail");
	always=NULL;
	check(get(always_path,"Info",&value)==ENOENT,
		"the protected rail object is withdrawn");
	snprintf(expected,sizeof(expected),"/sys/class/regulator/regulator.%u/state",
		always_id);
	check(read_text(expected,text,sizeof(text),&done)!=0,
		"the protected sysfs view is gone");
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	if(unused)regulator_put(unused);
	if(third)regulator_put(third);
	if(second)regulator_put(second);
	if(first)regulator_put(first);
	if(error_state)regulator_unregister(error_state);
	if(positive_state)regulator_unregister(positive_state);
	if(tested)regulator_unregister(tested);
	if(always){
		mutex_lock_uninterruptible(&always->lock);
		always->use_count=0;
		mutex_unlock(&always->lock);
		regulator_unregister(always);
	}
	log_info("IPCBUS regulator self test done: %u passed, %u failed",passed,
		failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_regulator_state,"ipcbus-regulator",
	"IPCBUS aggregated regulator state",
	regulator_selftest,SELFTEST_DEFAULT);
