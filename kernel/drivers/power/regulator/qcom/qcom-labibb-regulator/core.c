/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm LAB/IBB regulators, based on Linux qcom-labibb-regulator.c. */

#define TAG "qcom-labibb"
#include "qcom-labibb-regulator.h"

const labibb_info labibb_infos[LABIBB_RAIL_COUNT]={
	{
		.name="lab",
		.base=PMI8998_LAB_REG_BASE,
		.type=QCOM_LAB_TYPE,
		.enable_mask=LAB_ENABLE_CTL_MASK,
		.vsel_mask=LAB_VOLTAGE_SET_MASK,
		.current_mask=LAB_CURRENT_LIMIT_MASK,
		.min_uv=4600000,
		.step_uv=100000,
		.voltages=16,
		.enable_time_us=LAB_ENABLE_TIME_US,
		.current_min_ua=200000,
		.current_step_ua=200000,
		.current_selectors=8,
		.current_override=LAB_CURRENT_LIMIT_OVERRIDE_EN,
	},{
		.name="ibb",
		.base=PMI8998_IBB_REG_BASE,
		.type=QCOM_IBB_TYPE,
		.enable_mask=IBB_ENABLE_CTL_MASK,
		.vsel_mask=IBB_VOLTAGE_SET_MASK,
		.current_mask=IBB_CURRENT_LIMIT_MASK,
		.min_uv=1400000,
		.step_uv=100000,
		.voltages=64,
		.enable_time_us=IBB_ENABLE_TIME_US,
		.current_min_ua=0,
		.current_step_ua=50000,
		.current_selectors=32,
	},
};

static const uint32_t labibb_discharge_kohms[]={300,64,32,16};
static const uint32_t labibb_soft_start_us[]={200,400,600,800};

static int labibb_read(qcom_labibb*chip,uint16_t address,uint8_t*value){
	return spmi_read(&chip->spmi,address,value,1);
}

static int labibb_write(qcom_labibb*chip,uint16_t address,uint8_t value){
	return spmi_write(&chip->spmi,address,&value,1);
}

static int labibb_update(qcom_labibb*chip,uint16_t address,uint8_t mask,uint8_t value){
	return spmi_update_bits(&chip->spmi,address,mask,value);
}

static int labibb_read_rail(labibb_rail*rail,unsigned offset,uint8_t*value){
	if(unlikely(!rail||!rail->chip||!value||(uint32_t)rail->base+offset>UINT16_MAX))return EINVAL;
	return labibb_read(rail->chip,(uint16_t)(rail->base+offset),value);
}

static int labibb_write_rail(labibb_rail*rail,unsigned offset,uint8_t value){
	if(unlikely(!rail||!rail->chip||(uint32_t)rail->base+offset>UINT16_MAX))return EINVAL;
	return labibb_write(rail->chip,(uint16_t)(rail->base+offset),value);
}

int labibb_update_rail(labibb_rail*rail,unsigned offset,uint8_t mask,uint8_t value){
	if(unlikely(!rail||!rail->chip||(uint32_t)rail->base+offset>UINT16_MAX))return EINVAL;
	return labibb_update(rail->chip,(uint16_t)(rail->base+offset),mask,value);
}

bool labibb_property(of_node*node,const char*name){
	return of_count_u8(node,name)>=0;
}

static int labibb_optional_u32(of_node*node,const char*name,uint32_t*value,bool*present){
	fdt tree;
	int length;
	if(unlikely(!node||!name||!value||!present))return EINVAL;
	if(!(tree=of_node_get_fdt(node)))return ENODEV;
	if(!fdt_getprop(tree,node->node,name,&length)){
		if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
		*present=false;
		return 0;
	}
	if(length!=(int)sizeof(fdt32_t)||of_read_u32(node,name,value)<0)
		return EINVAL;
	*present=true;
	return 0;
}

static int labibb_table_index(const uint32_t*table,unsigned count,uint32_t value){
	for(unsigned i=0;i<count;i++)if(table[i]==value)return (int)i;
	return -1;
}

static int labibb_is_enabled_locked(labibb_rail*rail){
	uint8_t value;
	int r=labibb_read_rail(rail,REG_LABIBB_ENABLE_CTL,&value);
	if(r)return -r;
	return (value&rail->info->enable_mask)==LABIBB_CONTROL_ENABLE;
}

int labibb_enable_locked(labibb_rail*rail){
	uint8_t status;
	int r;
	if((r=labibb_update_rail(rail,REG_LABIBB_ENABLE_CTL,rail->info->enable_mask,LABIBB_CONTROL_ENABLE))!=0)return r;
	for(unsigned elapsed=0;elapsed<rail->info->enable_time_us;elapsed+=LABIBB_ENABLE_POLL_US){
		usleep(LABIBB_ENABLE_POLL_US);
		if((r=labibb_read_rail(rail,REG_LABIBB_STATUS1,&status))!=0)return r;
		if(status&LABIBB_STATUS1_VREG_OK)return 0;
	}
	return ETIMEDOUT;
}

static int labibb_enable(regulator_dev*rdev){
	labibb_rail*rail=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!rail||!rail->chip))return EINVAL;
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return r;
	r=labibb_enable_locked(rail);
	if(!r)__atomic_store_n(&rail->requested_enabled,true,__ATOMIC_RELEASE);
	mutex_unlock(&rail->chip->io_lock);
	return r;
}

static int labibb_disable(regulator_dev*rdev){
	labibb_rail*rail=regulator_get_drvdata(rdev);
	bool requested;
	int r;
	if(unlikely(!rail||!rail->chip))return EINVAL;
	requested=__atomic_exchange_n(&rail->requested_enabled,false,__ATOMIC_ACQ_REL);
	if((r=mutex_lock(&rail->chip->io_lock))!=0){
		__atomic_store_n(&rail->requested_enabled,requested,__ATOMIC_RELEASE);
		return r;
	}
	r=labibb_update_rail(rail,REG_LABIBB_ENABLE_CTL,rail->info->enable_mask,0);
	mutex_unlock(&rail->chip->io_lock);
	if(r)__atomic_store_n(&rail->requested_enabled,requested,__ATOMIC_RELEASE);
	else usleep(LABIBB_OFF_ON_DELAY_US);
	return r;
}

static int labibb_is_enabled(regulator_dev*rdev){
	labibb_rail*rail=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!rail||!rail->chip))return -EINVAL;
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return -r;
	r=labibb_is_enabled_locked(rail);
	mutex_unlock(&rail->chip->io_lock);
	return r;
}

static int labibb_list_voltage(regulator_dev*rdev,unsigned selector){
	labibb_rail*rail=regulator_get_drvdata(rdev);
	uint64_t voltage;
	if(unlikely(!rail||selector>=rail->info->voltages))return -EINVAL;
	voltage=(uint64_t)rail->info->min_uv+
		(uint64_t)selector*rail->info->step_uv;
	return voltage>INT_MAX?-ERANGE:(int)voltage;
}

static int labibb_get_voltage_sel(regulator_dev*rdev){
	labibb_rail*rail=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail||!rail->chip))return -EINVAL;
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return -r;
	r=labibb_read_rail(rail,REG_LABIBB_VOLTAGE,&value);
	mutex_unlock(&rail->chip->io_lock);
	return r?-r:(int)(value&rail->info->vsel_mask);
}

static int labibb_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	labibb_rail*rail=regulator_get_drvdata(rdev);
	uint8_t mask,value;
	int r;
	if(unlikely(!rail||!rail->chip||selector>=rail->info->voltages))
		return EINVAL;
	mask=(uint8_t)(rail->info->vsel_mask|LABIBB_VOLTAGE_OVERRIDE_EN);
	value=(uint8_t)(selector|LABIBB_VOLTAGE_OVERRIDE_EN);
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return r;
	r=labibb_update_rail(rail,REG_LABIBB_VOLTAGE,mask,value);
	mutex_unlock(&rail->chip->io_lock);
	return r;
}

const regulator_ops labibb_ops={
	.enable=labibb_enable,
	.disable=labibb_disable,
	.is_enabled=labibb_is_enabled,
	.list_voltage=labibb_list_voltage,
	.get_voltage_sel=labibb_get_voltage_sel,
	.set_voltage_sel=labibb_set_voltage_sel,
};

static int labibb_configure_soft_start(labibb_rail*rail){
	uint32_t value;
	bool present;
	int selector;
	if(rail->info->type==QCOM_LAB_TYPE){
		if(labibb_optional_u32(&rail->node,"qcom,soft-start-us",&value,&present)!=0)return EINVAL;
		if(!present)value=200;
		selector=labibb_table_index(labibb_soft_start_us,ARRAY_SIZE(labibb_soft_start_us),value);
	}else{
		if(labibb_optional_u32(&rail->node,"qcom,discharge-resistor-kohms",&value,&present)!=0)return EINVAL;
		if(!present)value=300;
		selector=labibb_table_index(labibb_discharge_kohms,ARRAY_SIZE(labibb_discharge_kohms),value);
	}
	if(selector<0)return EINVAL;
	if(!labibb_property(&rail->node,"regulator-soft-start"))return 0;
	return labibb_write_rail(rail,REG_LABIBB_SOFT_START_CTL,(uint8_t)selector);
}

static int labibb_configure_pull_down(labibb_rail*rail){
	uint8_t mask,value;
	if(!labibb_property(&rail->node,"regulator-pull-down"))return 0;
	if(rail->info->type==QCOM_LAB_TYPE){
		mask=LAB_PD_CTL_MASK;
		value=LAB_PD_CTL_STRONG_PULL;
	}else{
		mask=IBB_PD_CTL_MASK;
		value=IBB_PD_CTL_HALF_STRENGTH|IBB_PD_CTL_EN;
	}
	return labibb_update_rail(rail,REG_LABIBB_PD_CTL,mask,value);
}

static int labibb_configure_active_discharge(labibb_rail*rail){
	uint32_t enabled;
	bool present;
	int r;
	if(rail->info->type!=QCOM_IBB_TYPE)return 0;
	if((r=labibb_optional_u32(&rail->node,"regulator-active-discharge",&enabled,&present))!=0||!present)return r;
	if(enabled>1U)return EINVAL;
	return labibb_update_rail(rail,REG_IBB_PWRUP_PWRDN_CTL_1,IBB_CTL_1_DISCHARGE_EN,enabled?IBB_CTL_1_DISCHARGE_EN:0);
}

static int labibb_configure_current_limit(labibb_rail*rail){
	uint32_t min_ua=rail->info->current_min_ua,max_ua;
	bool have_min=false,have_max=false;
	uint8_t mask,value;
	int selector=-1,r;
	if((r=labibb_optional_u32(&rail->node,"regulator-min-microamp",&min_ua,&have_min))!=0)return r;
	if((r=labibb_optional_u32(&rail->node,"regulator-max-microamp",&max_ua,&have_max))!=0)return r;
	if(!have_min&&!have_max)return 0;
	if(!have_max)max_ua=min_ua;
	if(!have_min)min_ua=rail->info->current_min_ua;
	if(min_ua>max_ua||min_ua<rail->info->current_min_ua)return EINVAL;
	for(unsigned i=0;i<rail->info->current_selectors;i++){
		uint64_t current=(uint64_t)rail->info->current_min_ua+
			(uint64_t)i*rail->info->current_step_ua;
		if(current>=min_ua&&current<=max_ua)selector=(int)i;
	}
	if(selector<0)return EINVAL;
	if((r=labibb_write_rail(rail,REG_LABIBB_SEC_ACCESS,LABIBB_SEC_UNLOCK_CODE))!=0)return r;
	mask=(uint8_t)(rail->info->current_mask|rail->info->current_override|LABIBB_CURRENT_LIMIT_EN);
	value=(uint8_t)(selector|rail->info->current_override|LABIBB_CURRENT_LIMIT_EN);
	return labibb_update_rail(rail,REG_LABIBB_CURRENT_LIMIT,mask,value);
}

int labibb_configure_rail(labibb_rail*rail){
	uint8_t type;
	int r;
	if((r=labibb_read_rail(rail,REG_PERPH_TYPE,&type))!=0)return r;
	if(type!=rail->info->type)return ENODEV;
	if((r=labibb_configure_soft_start(rail))!=0)return r;
	if((r=labibb_configure_pull_down(rail))!=0)return r;
	if((r=labibb_configure_active_discharge(rail))!=0)return r;
	if((r=labibb_configure_current_limit(rail))!=0)return r;
	return 0;
}

int labibb_check_sc(qcom_labibb*chip){
	uint8_t lab,ibb;
	int r;
	if((r=mutex_lock(&chip->io_lock))!=0)return r;
	r=labibb_read_rail(&chip->rails[0],REG_LABIBB_STATUS1,&lab);
	if(!r)r=labibb_read_rail(&chip->rails[1],REG_LABIBB_STATUS1,&ibb);
	mutex_unlock(&chip->io_lock);
	if(r)return r;
	return !!((lab|ibb)&LABIBB_STATUS1_SC);
}

int labibb_check_ocp(labibb_rail*rail){
	uint8_t status;
	int r;
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return r;
	r=labibb_read_rail(rail,REG_LABIBB_STATUS1,&status);
	mutex_unlock(&rail->chip->io_lock);
	if(r)return r;
	return !(status&LABIBB_STATUS1_VREG_OK);
}

int labibb_ocp_hw(labibb_rail*rail,bool enable){
	int r;
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return r;
	if(enable){
		r=labibb_update_rail(rail,REG_LABIBB_INT_LATCHED_CLR,LABIBB_INT_VREG_OK,LABIBB_INT_VREG_OK);
		if(!r)r=labibb_update_rail(rail,REG_LABIBB_INT_EN_SET,LABIBB_INT_VREG_OK,LABIBB_INT_VREG_OK);
	}else r=labibb_update_rail(rail,REG_LABIBB_INT_EN_CLR,LABIBB_INT_VREG_OK,LABIBB_INT_VREG_OK);
	mutex_unlock(&rail->chip->io_lock);
	return r;
}

bool labibb_stopping(qcom_labibb*chip){
	return __atomic_load_n(&chip->stopping,__ATOMIC_ACQUIRE);
}

void labibb_enable_sc_irqs(qcom_labibb*chip){
	if(labibb_stopping(chip))return;
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++)
		if(chip->rails[i].irq_registered[LABIBB_IRQ_SC])
			irq_enable(chip->rails[i].irq[LABIBB_IRQ_SC]);
}
