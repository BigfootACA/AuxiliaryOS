/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-grant-test"
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/power/power_supply.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

struct grant_supply{
	unsigned grants,granted;
	int input_limit_ua;
};

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static const enum power_supply_property grant_properties[]={
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
};

static int grant_get(power_supply*psy,enum power_supply_property property,
	union power_supply_propval*value){
	struct grant_supply*supply=power_supply_get_drvdata(psy);
	if(property==POWER_SUPPLY_PROP_ONLINE)value->intval=1;
	else if(property==POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT)
		value->intval=__atomic_load_n(&supply->input_limit_ua,__ATOMIC_ACQUIRE);
	else return EINVAL;
	return 0;
}

static int grant_set(power_supply*psy,enum power_supply_property property,
	const union power_supply_propval*value){
	struct grant_supply*supply=power_supply_get_drvdata(psy);
	if(property!=POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT)return EINVAL;
	__atomic_store_n(&supply->input_limit_ua,value->intval,__ATOMIC_RELEASE);
	return 0;
}

static void grant_notify(power_supply*psy,unsigned milliamps){
	struct grant_supply*supply=power_supply_get_drvdata(psy);
	supply->grants++;
	supply->granted=milliamps;
}

/* The grant is applied from a work item; wait for it to land. */
static bool grant_wait_limit(struct grant_supply*supply,int microamps){
	for(unsigned i=0;i<1000;i++){
		if(__atomic_load_n(&supply->input_limit_ua,__ATOMIC_ACQUIRE)==microamps)
			return true;
		task_msleep(1);
	}
	return false;
}

static int usb_grant_selftest(void){
	struct grant_supply charger={0},named={0};
	power_supply_desc charger_desc={
		.name="usb-grant-charger",
		.type=POWER_SUPPLY_TYPE_USB,
		.properties=grant_properties,
		.num_properties=ARRAY_SIZE(grant_properties),
		.get_property=grant_get,
		.set_property=grant_set,
		.usb_grant=grant_notify,
	};
	power_supply_desc named_desc={
		.name="usb-grant-named",
		.type=POWER_SUPPLY_TYPE_USB,
		.properties=grant_properties,
		.num_properties=ARRAY_SIZE(grant_properties),
		.get_property=grant_get,
		.set_property=grant_set,
	};
	device charger_dev={0},named_dev={0};
	power_supply_config charger_config={.dev=&charger_dev,.driver_data=&charger};
	power_supply_config named_config={.dev=&named_dev,.driver_data=&named};
	power_supply*charger_psy,*named_psy=NULL;
	unsigned saved=power_supply_usb_grant_get();
	passed=failed=0;
	strlcpy(charger_dev.id,"usb-grant-charger",sizeof(charger_dev.id));
	strlcpy(named_dev.id,"usb-grant-named",sizeof(named_dev.id));
	charger_psy=power_supply_register(&charger_dev,&charger_desc,&charger_config);
	check(charger_psy!=NULL,"register a charger that listens for USB grants");
	if(charger_psy)named_psy=power_supply_register(&named_dev,&named_desc,&named_config);
	check(named_psy!=NULL,"register a supply named by usb-psy-name");
	if(charger_psy&&named_psy){
		power_supply_usb_grant(NULL,900);
		check(charger.grants==1&&charger.granted==900,
			"without usb-psy-name every listening charger hears the grant");
		check(power_supply_usb_grant_get()==900,"the last grant is kept for late chargers");
		check(!named.input_limit_ua,"an unnamed grant leaves other supplies' limits alone");
		power_supply_usb_grant("usb-grant-named",500);
		check(grant_wait_limit(&named,500000),
			"usb-psy-name sets the named supply's input current limit");
		check(charger.grants==1,"a named grant does not reach other chargers");
		check(power_supply_usb_grant_get()==500,"a named grant is kept as well");
		power_supply_usb_grant("usb-grant-charger",700);
		task_msleep(20);
		check(charger.grants==2&&charger.granted==700&&!charger.input_limit_ua,
			"a named charger applies the grant itself instead of a raw input limit");
		check(named.input_limit_ua==500000,"a grant naming another supply leaves this one alone");
	}
	if(named_psy)check(!power_supply_unregister(named_psy),"unregister the named supply");
	if(charger_psy)check(!power_supply_unregister(charger_psy),"unregister the charger");
	power_supply_usb_grant(NULL,saved);
	log_info("USB bus grant self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb_grant,"power-supply-usb-grant","USB bus grant to chargers",
	usb_grant_selftest,SELFTEST_DEFAULT);
