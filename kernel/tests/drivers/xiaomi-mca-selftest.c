/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "xiaomi-mca-test"
#include"../../drivers/power/supply/xiaomi-mca/xiaomi-mca.h"
#include<kernel/usb/usb-gadget.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

static unsigned passed,failed;

/* The charger side of the MCA protocol: what mca_setup reads and wrote last. */
static struct{
	uint32_t type;
	/* A PD source: the highest fixed PDO, and whether its check is still running. */
	uint32_t max_volt_mv,pdo_mv,pdo_ma,verifying;
	int input_suspend;
	int input_limit;
	unsigned limit_writes;
}fake;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static void fake_put(void*value,size_t length,uint32_t number){
	uint8_t*data=value;
	memset(data,0,length);
	for(size_t i=0;i<length&&i<sizeof(number);i++)
		data[i]=(uint8_t)(number>>(8*i));
}

static int fake_xfer(qcom_pmic_glink_mca*mca,uint32_t opcode,uint32_t property,void*value,size_t length){
	(void)mca;
	if(opcode==MCA_OPCODE_WRITE){
		uint32_t number=length>=sizeof(uint32_t)?mca_get_le32(value):*(uint8_t*)value;
		if(property==MCA_PROP_BUCK_INPUT_SUSPEND)fake.input_suspend=(int)number;
		if(property==MCA_PROP_BUCK_INPUT_CURR_LIMIT){
			fake.input_limit=(int)number;
			fake.limit_writes++;
		}
		return 0;
	}
	switch(property){
		case MCA_PROP_USB_ONLINE:fake_put(value,length,1);break;
		case MCA_PROP_USB_REAL_TYPE:fake_put(value,length,fake.type);break;
		case MCA_PROP_USB_VOLTAGE_NOW:fake_put(value,length,5000000);break;
		case MCA_PROP_TYPEC_MAX_VOLT_SUPPORT:fake_put(value,length,fake.max_volt_mv);break;
		case MCA_PROP_TYPEC_VERIFY_PROCESS:fake_put(value,length,fake.verifying);break;
		case MCA_PROP_BUCK_PACK_VBAT:fake_put(value,length,3800);break;
		case MCA_PROP_BUCK_PACK_TBAT:fake_put(value,length,25);break;
		case MCA_PROP_TYPEC_PDO:{
			mca_pdo*pdos=value;
			memset(value,0,length);
			fake_put(&pdos[0].min_volt,sizeof(uint32_t),fake.pdo_mv);
			fake_put(&pdos[0].max_volt,sizeof(uint32_t),fake.pdo_mv);
			fake_put(&pdos[0].max_current,sizeof(uint32_t),fake.pdo_ma);
			break;
		}
		default:fake_put(value,length,0);break;
	}
	return 0;
}

/* As the driver's setter: a raw input limit straight to the charger. */
static int fake_set_limit(power_supply*psy,enum power_supply_property property,
	const union power_supply_propval*value){
	(void)psy;
	if(property!=POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT)return ENOTSUP;
	fake.input_limit=value->intval/1000;
	return 0;
}

/* Runs setup for a port type and grant; returns the input limit, or -1 when suspended. */
static int setup_with(qcom_pmic_glink_mca*mca,uint32_t type,unsigned grant){
	fake.type=type;
	fake.input_suspend=-1;
	fake.input_limit=-1;
	mca_usb_grant(mca->psy,grant);
	(void)mca_setup(mca);
	return fake.input_suspend==1?-1:fake.input_limit;
}

static void setup_follows_grant(void){
	static qcom_pmic_glink_mca mca;
	static device dev;
	memset(&mca,0,sizeof(mca));
	memset(&dev,0,sizeof(dev));
	strlcpy(dev.id,"xiaomi-mca-test",sizeof(dev.id));
	mca.dev=&dev;
	mca.online=true;
	mca.test_xfer=fake_xfer;
	mca.desc=(power_supply_desc){
		.name="xiaomi-mca-test",
		.type=POWER_SUPPLY_TYPE_USB,
		.properties=mca_properties,
		.num_properties=MCA_PROPERTY_COUNT,
		.get_property=mca_get_property,
		.set_property=fake_set_limit,
		.usb_grant=mca_usb_grant,
	};
	spinlock_init(&mca.state_lock);
	completion_init(&mca.event,"xiaomi-mca-test-event");
	(void)mca_setup(&mca);
	check(mca.psy!=NULL,"setup registers the MCA supply");
	if(!mca.psy)return;
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_SDP,0)==(int)MCA_UNIT_LOAD_INPUT_CURRENT_MA,
		"an unconfigured standard port draws one unit load");
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_SDP,USB_GADGET_SUSPEND_POWER_MA)==-1,
		"a suspended standard port suspends the charger input");
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_SDP,500)==500,
		"a configured standard port follows the granted current");
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_SDP,2000)==(int)MCA_SDP_MAX_INPUT_CURRENT_MA,
		"a standard port never exceeds the USB 3 maximum");
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_UNKNOWN,USB_GADGET_SUSPEND_POWER_MA)==-1,
		"an undetected port follows the grant like a standard port");
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_DCP,0)==(int)MCA_BC12_INPUT_CURRENT_MA,
		"a dedicated port keeps its BC1.2 current without a grant");
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_CDP,USB_GADGET_SUSPEND_POWER_MA)==(int)MCA_BC12_INPUT_CURRENT_MA,
		"a charging downstream port keeps its BC1.2 current while suspended");
	fake.limit_writes=0;
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_SDP,USB_GADGET_SUSPEND_POWER_MA)==-1&&
		!fake.limit_writes&&!mca.charging,
		"a suspended port writes no input limit and stops charging");
	fake.max_volt_mv=9000;
	fake.pdo_mv=9000;
	fake.pdo_ma=2000;
	fake.verifying=1;
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_PD,0)==(int)MCA_UNIT_LOAD_INPUT_CURRENT_MA,
		"a PD source still being verified keeps the unit load");
	mca_monitor(&mca);
	check(fake.input_limit==(int)MCA_UNIT_LOAD_INPUT_CURRENT_MA,
		"the monitor does not raise the input to an unrequested PDO");
	fake.verifying=0;
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_PD,0)==2000,
		"a requested PD contract sets the input limit");
	fake.max_volt_mv=0;
	check(setup_with(&mca,POWER_SUPPLY_USB_TYPE_SDP,100)==100,
		"a port that turns standard follows its grant again");
	mca_monitor(&mca);
	check(fake.input_limit==100,"the monitor does not restore the previous PD contract");
	unsigned saved=power_supply_usb_grant_get();
	fake.input_limit=-1;
	power_supply_usb_grant("xiaomi-mca-test",USB_GADGET_SUSPEND_POWER_MA);
	task_msleep(20);
	check(mca.usb_grant_ma==USB_GADGET_SUSPEND_POWER_MA&&fake.input_limit==-1,
		"a grant naming the charger reaches its policy, not a raw input limit");
	power_supply_usb_grant(NULL,saved);
	check(!power_supply_unregister(mca.psy),"unregister the MCA supply");
}

static int xiaomi_mca_selftest(void){
	passed=failed=0;
	check(mca_type_input_current(POWER_SUPPLY_USB_TYPE_DCP,0)==MCA_BC12_INPUT_CURRENT_MA,
		"a dedicated port draws its BC1.2 current");
	check(mca_type_input_current(POWER_SUPPLY_USB_TYPE_CDP,0)==MCA_BC12_INPUT_CURRENT_MA,
		"a charging downstream port draws its BC1.2 current");
	check(mca_type_input_current(POWER_SUPPLY_USB_TYPE_SDP,100)==100,
		"a standard port never exceeds a 100 mA grant");
	check(mca_type_input_current(POWER_SUPPLY_USB_TYPE_SDP,0)==MCA_UNIT_LOAD_INPUT_CURRENT_MA,
		"a standard port without a configuration draws one unit load");
	check(!mca_type_input_current(POWER_SUPPLY_USB_TYPE_SDP,USB_GADGET_SUSPEND_POWER_MA),
		"a suspended standard port draws nothing");
	setup_follows_grant();
	log_info("Xiaomi MCA self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(xiaomi_mca,"xiaomi-mca","Xiaomi MCA charger input current",
	xiaomi_mca_selftest,SELFTEST_DEFAULT);
