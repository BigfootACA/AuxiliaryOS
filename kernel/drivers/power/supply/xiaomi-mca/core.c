/* SPDX-License-Identifier: GPL-2.0-only */
/* Xiaomi MCA charger policy and property protocol over Qualcomm PMIC GLINK. */

#define TAG "xiaomi-mca"
#include "xiaomi-mca.h"

static const mca_charge_step mca_steps_8_13[]={
	{4493U,4320U},{UINT32_MAX,452U},
};
static const mca_charge_step mca_steps_13_18[]={
	{4493U,7100U},{UINT32_MAX,452U},
};
static const mca_charge_step mca_steps_18_48[]={
	{4150U,12400U},{4473U,7230U},{UINT32_MAX,452U},
};
static const mca_charge_step mca_steps_48_55[]={
	{4053U,4320U},{UINT32_MAX,452U},
};
/*
 * BUCK_PACK_TBAT is a signed whole-degree Celsius MCA wire property.  It is
 * not POWER_SUPPLY_PROP_TEMP, whose public Linux ABI uses tenths of a degree;
 * consequently these downstream charge-curve boundaries must not be scaled
 * to 80/130/180/480/550.
 */
static const mca_charge_band mca_charge_bands[]={
	{8,13,4500U,mca_steps_8_13,ARRAY_SIZE(mca_steps_8_13)},
	{13,18,4500U,mca_steps_13_18,ARRAY_SIZE(mca_steps_13_18)},
	{18,48,4480U,mca_steps_18_48,ARRAY_SIZE(mca_steps_18_48)},
	{48,55,4060U,mca_steps_48_55,ARRAY_SIZE(mca_steps_48_55)},
};

const enum power_supply_property mca_properties[]={
	POWER_SUPPLY_PROP_STATUS,POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
};

static_assert(sizeof(qcom_pmic_glink_header)==12,"PMIC GLINK header wire size mismatch");
static_assert(sizeof(mca_pdo)==12,"MCA PDO wire size mismatch");
static_assert(sizeof(mca_request)==276,"MCA request wire size mismatch");
static_assert(sizeof(mca_response)==280,"MCA response wire size mismatch");
static_assert(offsetof(mca_notification,data)==16,"MCA notification header wire size mismatch");

uint32_t mca_get_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|
		((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void mca_put_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

static bool mca_link_state(qcom_pmic_glink_mca*mca,uint64_t*generation){
	bool online;
	uintn_t flags=spinlock_lock_irqsave(&mca->state_lock);
	online=mca->online&&!mca->stopping;
	if(generation)*generation=mca->generation;
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	return online;
}

static void mca_cancel_pending(qcom_pmic_glink_mca*mca,uint32_t sequence,int error){
	uintn_t flags=spinlock_lock_irqsave(&mca->state_lock);
	if(mca->pending&&mca->pending_sequence==sequence){
		mca->pending=false;
		mca->response_error=error;
	}
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
}

static int mca_xfer(qcom_pmic_glink_mca*mca,uint32_t opcode,uint32_t property,void*value,size_t length){
	mca_request request={0};
	uint32_t sequence;
	uint64_t generation;
	uintn_t flags;
	int r;
	if(unlikely(!mca||length>MCA_DATA_LEN||(opcode!=MCA_OPCODE_READ&&opcode!=MCA_OPCODE_WRITE)))return EINVAL;
	if(mca->test_xfer)
		return mca->test_xfer(mca,opcode,property,value,length);
	if(!mca_link_state(mca,&generation))return EAGAIN;
	if((r=mutex_lock(&mca->request_lock))!=0)return r;
	if(!mca_link_state(mca,&generation)){
		r=EAGAIN;
		goto out_unlock;
	}
	request.header.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR);
	request.header.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP);
	request.header.opcode=qcom_pmic_glink_cpu_to_le32(opcode);
	mca_put_le32(&request.property_id,property);
	sequence=++mca->sequence;
	if(!sequence)sequence=++mca->sequence;
	mca_put_le32(&request.seq_num,sequence);
	if(opcode==MCA_OPCODE_WRITE&&value&&length)
		memcpy(request.data,value,length);
	completion_reinit(&mca->response);
	flags=spinlock_lock_irqsave(&mca->state_lock);
	if(!mca->online||mca->stopping||mca->generation!=generation){
		spinlock_unlock_irqrestore(&mca->state_lock,flags);
		r=EAGAIN;
		goto out_unlock;
	}
	mca->pending=true;
	mca->pending_sequence=sequence;
	mca->pending_property=property;
	mca->pending_opcode=opcode;
	mca->pending_generation=generation;
	mca->response_error=ETIMEDOUT;
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	if((r=qcom_pmic_glink_send(mca->client,&request,sizeof(request)))!=0){
		mca_cancel_pending(mca,sequence,r);
		dev_err(mca->dev,"failed to send MCA property %u: %s",property,strerror(r));
		goto out_unlock;
	}
	do{
		r=wait_for_completion_timeout(&mca->response,MCA_REQUEST_TIMEOUT_MS);
	}while(r==EINTR);
	if(r){
		mca_cancel_pending(mca,sequence,r);
		if(r==ETIMEDOUT)dev_err(mca->dev,"timed out on MCA property %u",property);
		goto out_unlock;
	}
	flags=spinlock_lock_irqsave(&mca->state_lock);
	if(mca->pending||mca->generation!=generation||!mca->online)
		r=ECANCELED;
	else r=mca->response_error;
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	if(r){
		if(r==EIO)dev_err(mca->dev,"MCA property %u failed, firmware code %u",property,mca->firmware_code);
		goto out_unlock;
	}
	if(opcode==MCA_OPCODE_READ&&value&&length)
		memcpy(value,mca->response_data,length);
out_unlock:
	mutex_unlock(&mca->request_lock);
	return r;
}

static int mca_read_u32(qcom_pmic_glink_mca*mca,uint32_t property,uint32_t*out){
	uint8_t value[sizeof(uint32_t)];
	int r;
	if(unlikely(!out))return EINVAL;
	if((r=mca_xfer(mca,MCA_OPCODE_READ,property,value,sizeof(value)))==0)
		*out=mca_get_le32(value);
	return r;
}

int mca_write_u32(qcom_pmic_glink_mca*mca,uint32_t property,uint32_t value){
	uint8_t data[sizeof(uint32_t)];
	mca_put_le32(data,value);
	return mca_xfer(mca,MCA_OPCODE_WRITE,property,data,sizeof(data));
}

static int mca_write_u8(qcom_pmic_glink_mca*mca,uint32_t property,uint8_t value){
	return mca_xfer(mca,MCA_OPCODE_WRITE,property,&value,sizeof(value));
}

static uint32_t mca_negotiate_voltage(qcom_pmic_glink_mca*mca,uint32_t*current_ma){
	mca_pdo pdos[MCA_PDO_COUNT];
	uint32_t limit,in_progress,best_voltage=0,best_current=0;
	if(mca_read_u32(mca,MCA_PROP_TYPEC_MAX_VOLT_SUPPORT,&limit)||!limit)
		return 0;
	if(mca_xfer(mca,MCA_OPCODE_READ,MCA_PROP_TYPEC_PDO,pdos,sizeof(pdos)))return 0;
	for(size_t i=0;i<ARRAY_SIZE(pdos);i++){
		uint32_t minimum=mca_get_le32(&pdos[i].min_volt);
		uint32_t maximum=mca_get_le32(&pdos[i].max_volt);
		if(!minimum||minimum!=maximum||maximum>limit)continue;
		if(maximum>best_voltage){
			best_voltage=maximum;
			best_current=mca_get_le32(&pdos[i].max_current);
		}
	}
	if(!best_voltage)return 0;
	if(mca_read_u32(mca,MCA_PROP_TYPEC_VERIFY_PROCESS,&in_progress)||in_progress)return 0;
	if(mca_write_u32(mca,MCA_PROP_TYPEC_FIXED_VOL_REQ,best_voltage))return 0;
	/* Only a requested contract may lift the input limit in mca_monitor(). */
	*current_ma=best_current;
	mca->source_current_ma=best_current;
	mca->source_volt_mv=best_voltage;
	dev_debug(mca->dev,"requested %u mV, MCA source offers %u mA",best_voltage,best_current);
	return best_voltage;
}

static const mca_charge_band*mca_find_band(int temperature){
	for(size_t i=0;i<ARRAY_SIZE(mca_charge_bands);i++)
		if(temperature>=mca_charge_bands[i].temp_min&&temperature<mca_charge_bands[i].temp_max)
			return &mca_charge_bands[i];
	return NULL;
}

static uint32_t mca_step_current(const mca_charge_band*band,uint32_t voltage_mv){
	for(size_t i=0;i<band->step_count;i++)
		if(voltage_mv<band->steps[i].max_volt_mv)
			return band->steps[i].current_ma;
	return band->steps[band->step_count-1U].current_ma;
}

void mca_monitor(qcom_pmic_glink_mca*mca){
	const mca_charge_band*band;
	uint32_t online,pack_mv,raw_temp,vbus_uv,charge_ma,input_ma;
	int temperature;
	if(mca_read_u32(mca,MCA_PROP_USB_ONLINE,&online)||!online){
		mca->monitoring=false;
		return;
	}
	if(mca_read_u32(mca,MCA_PROP_BUCK_PACK_VBAT,&pack_mv))return;
	if(mca_read_u32(mca,MCA_PROP_BUCK_PACK_TBAT,&raw_temp))return;
	temperature=(int32_t)raw_temp;
	band=mca_find_band(temperature);
	if(!band){
		dev_warn(mca->dev,"pack temperature %d is outside the MCA charge bands",temperature);
		(void)mca_write_u8(mca,MCA_PROP_BUCK_ENABLE_CHARGING,0);
		mca->charging=false;
		return;
	}
	if(pack_mv>=band->float_volt_mv){
		if(mca->charging){
			dev_debug(mca->dev,"pack reached %u mV, charge complete",pack_mv);
			(void)mca_write_u8(mca,MCA_PROP_BUCK_ENABLE_CHARGING,0);
			mca->charging=false;
		}
		return;
	}
	if(!mca->charging&&pack_mv>band->float_volt_mv-MCA_RECHARGE_HYST_MV)return;
	charge_ma=MIN(
		mca_step_current(band,pack_mv),
		MCA_POWER_LIMIT_MW/(MCA_BUDGET_REF_VOLT_MV/1000U)
	);
	input_ma=mca->source_current_ma;
	if(!mca_read_u32(mca,MCA_PROP_USB_VOLTAGE_NOW,&vbus_uv)&&vbus_uv>1000U)
		input_ma=MIN(
			input_ma,
			MCA_POWER_LIMIT_MW*1000U/(vbus_uv/1000U)
		);
	(void)mca_write_u32(mca,MCA_PROP_BUCK_CHARGE_CURR,charge_ma);
	if(input_ma&&input_ma!=mca->input_current_ma&&!mca_write_u32(mca,MCA_PROP_BUCK_INPUT_CURR_LIMIT,input_ma))
		mca->input_current_ma=input_ma;
	if(!mca_write_u8(mca,MCA_PROP_BUCK_ENABLE_CHARGING,1))
		mca->charging=true;
}

static int mca_register_power_supply(qcom_pmic_glink_mca*mca){
	power_supply_config config={
		.dev=mca->dev,
		.of_node=&mca->dev->of,
		.driver_data=mca,
	};
	if(mca->psy)return 0;
	mca->psy=power_supply_register(mca->dev,&mca->desc,&config);
	if(!mca->psy){
		int r=errno?:EIO;
		dev_err(mca->dev,"failed to register MCA power supply: %s",strerror(r));
		return r;
	}
	return 0;
}

/*
 * The real type uses the power_supply_usb_type numbering. Only BC1.2 ports
 * allow current without a grant; any other port follows the host, like Linux
 * SDP: one unit load until configured, input suspended below it.
 */
uint32_t mca_type_input_current(uint32_t type,unsigned grant){
	if(type==POWER_SUPPLY_USB_TYPE_DCP)return MCA_BC12_INPUT_CURRENT_MA;
	if(type==POWER_SUPPLY_USB_TYPE_CDP)return MCA_BC12_INPUT_CURRENT_MA;
	if(!grant)return MCA_UNIT_LOAD_INPUT_CURRENT_MA;
	if(grant<MCA_UNIT_LOAD_INPUT_CURRENT_MA)return 0;
	return MIN(grant,MCA_SDP_MAX_INPUT_CURRENT_MA);
}

bool mca_setup(qcom_pmic_glink_mca*mca){
	uint32_t online,type,voltage,status,input_current=mca->input_current_ma;
	int r;
	if((r=mca_read_u32(mca,MCA_PROP_USB_ONLINE,&online))!=0)return false;
	if(!mca_register_power_supply(mca))power_supply_changed(mca->psy);
	if(!online){
		mca->monitoring=false;
		mca->charging=false;
		mca->source_current_ma=0;
		mca->source_volt_mv=0;
		mca->input_current_ma=MCA_DEFAULT_INPUT_CURRENT_MA;
		return false;
	}
	if(!mca_read_u32(mca,MCA_PROP_USB_REAL_TYPE,&type)&&!mca_read_u32(mca,MCA_PROP_USB_VOLTAGE_NOW,&voltage))
		dev_debug(mca->dev,"MCA input type %u attached at %u uV",type,voltage);
	/* A port that changed type must not keep the last PD contract. */
	mca->source_current_ma=0;
	mca->source_volt_mv=0;
	if(mca_read_u32(mca,MCA_PROP_USB_REAL_TYPE,&type))
		type=POWER_SUPPLY_USB_TYPE_UNKNOWN;
	uintn_t flags=spinlock_lock_irqsave(&mca->state_lock);
	unsigned grant=mca->usb_grant_ma;
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	input_current=mca_type_input_current(type,grant);
	if(mca_write_u8(mca,MCA_PROP_BUCK_INPUT_SUSPEND,!input_current))return false;
	mca->input_current_ma=input_current;
	if(!input_current){
		mca->charging=false;
		mca->monitoring=false;
		if(mca->psy)power_supply_changed(mca->psy);
		return true;
	}
	if(mca_negotiate_voltage(mca,&input_current))
		mca->input_current_ma=input_current;
	if(mca_write_u32(mca,MCA_PROP_BUCK_INPUT_CURR_LIMIT,mca->input_current_ma))return false;
	(void)mca_write_u8(mca,MCA_PROP_BUCK_ENABLE_AICL,1);
	(void)mca_write_u8(mca,MCA_PROP_BUCK_RERUN_AICL,1);
	if(mca_write_u8(mca,MCA_PROP_BUCK_ENABLE_CHARGING,1))return false;
	mca->charging=true;
	mca->monitoring=true;
	if(!mca_read_u32(mca,MCA_PROP_BUCK_CHGR_STATUS,&status))
		dev_debug(mca->dev,"MCA charging enabled, status %u%s",status,status==MCA_CHGR_STATUS_DISABLED?" (still disabled)":"");
	if(mca->psy)power_supply_changed(mca->psy);
	return true;
}

static int mca_hboost_enable(qcom_pmic_glink_mca*mca,bool enable){
	return mca_write_u32(
		mca,MCA_PROP_BUCK_BOOST_ENABLE,
		MCA_REVERSE_BOOST_REQUEST|(MCA_REVERSE_BOOST_SRC_HBOOST<<8)|(enable?1U:0U)
	);
}

static int mca_hboost_voltage(qcom_pmic_glink_mca*mca,uint32_t millivolt){
	return mca_write_u32(mca,MCA_PROP_BUCK_BOOST_VOLTAGE,(MCA_REVERSE_BOOST_SRC_HBOOST<<16)|millivolt);
}

/* Anything unreadable counts as a source: VBUS must never be driven against one. */
static bool mca_source_attached(qcom_pmic_glink_mca*mca){
	uint32_t mode,online;
	if(mca_read_u32(mca,MCA_PROP_USB_ONLINE,&online)||online)return true;
	if(mca_read_u32(mca,MCA_PROP_TYPEC_MODE,&mode))return true;
	return mode>=MCA_TYPEC_MODE_SOURCE_FIRST&&mode<=MCA_TYPEC_MODE_SOURCE_LAST;
}

void mca_reverse_off(qcom_pmic_glink_mca*mca){
	int r;
	if(mca->reverse_boost)(void)mca_hboost_enable(mca,false);
	if((r=sc8541_set_reverse_gate(false))!=0)dev_warn(mca->dev,"reverse supply gate stayed open: %s",strerror(r));
	mca->reverse_boost=false;
	mca->reverse_on=false;
	dev_debug(mca->dev,"reverse supply off");
}

/*
 * Open the charge pump's OVP gate, then ramp the PMIC boost onto VBUS.
 * Nothing happens while the charger link is down, as only the charger
 * firmware can tell that no source is attached.
 */
void mca_apply_reverse(qcom_pmic_glink_mca*mca,bool online){
	uint32_t millivolt;
	uintn_t flags;
	bool wanted,source;
	int r;
	flags=spinlock_lock_irqsave(&mca->state_lock);
	wanted=mca->reverse_wanted;
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	if(!wanted&&!mca->reverse_on)return;
	source=!online||mca_source_attached(mca);
	if(mca->reverse_on&&(!wanted||source))mca_reverse_off(mca);
	if(!wanted||mca->reverse_on||source)return;
	if((r=sc8541_set_reverse_gate(true))!=0){
		if(r!=mca->reverse_error)dev_warn(mca->dev,"reverse supply needs the charge pump gate: %s",strerror(r));
		mca->reverse_error=r;
		return;
	}
	mca->reverse_error=0;
	mca->reverse_on=true;
	msleep(MCA_REVERSE_SETTLE_MS);
	millivolt=MCA_REVERSE_BOOST_START_MV;
	if((r=mca_hboost_voltage(mca,millivolt))==0)r=mca_hboost_enable(mca,true);
	while(!r&&millivolt<MCA_REVERSE_BOOST_MV){
		millivolt=MIN(millivolt+MCA_REVERSE_BOOST_STEP_MV,MCA_REVERSE_BOOST_MV);
		msleep(MCA_REVERSE_BOOST_STEP_MS);
		r=mca_hboost_voltage(mca,millivolt);
	}
	mca->reverse_boost=true;
	if(r){
		dev_warn(mca->dev,"reverse boost failed: %s",strerror(r));
		mca_reverse_off(mca);
		flags=spinlock_lock_irqsave(&mca->state_lock);
		mca->reverse_wanted=false;
		spinlock_unlock_irqrestore(&mca->state_lock,flags);
		return;
	}
	dev_debug(mca->dev,"reverse supply on at %u mV",millivolt);
}

int mca_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	qcom_pmic_glink_mca*mca=power_supply_get_drvdata(psy);
	uint32_t data;
	int r;
	if(unlikely(!mca||!value))return EINVAL;
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:
			r=mca_read_u32(mca,MCA_PROP_USB_ONLINE,&data);
			if(!r)value->intval=!!data;
			return r;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			r=mca_read_u32(mca,MCA_PROP_USB_VOLTAGE_NOW,&data);
			if(!r)value->intval=data>INT_MAX?INT_MAX:(int)data;
			return r;
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
			r=mca_read_u32(mca,MCA_PROP_BUCK_INPUT_CURR_LIMIT,&data);
			if(!r)value->intval=data>(uint32_t)INT_MAX/1000U?
				INT_MAX:(int)(data*1000U);
			return r;
		case POWER_SUPPLY_PROP_STATUS:
			r=mca_read_u32(mca,MCA_PROP_BUCK_CHGR_STATUS,&data);
			if(!r)value->intval=data==MCA_CHGR_STATUS_DISABLED?
				POWER_SUPPLY_STATUS_NOT_CHARGING:
				POWER_SUPPLY_STATUS_CHARGING;
			return r;
		default:return ENOTSUP;
	}
}
