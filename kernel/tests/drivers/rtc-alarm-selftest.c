/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "rtc-alarm-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/rtc.h>
#include<kernel/time/timer.h>
#include"../../drivers/rtc/sun6i-rtc/sun6i-rtc-internal.h"
#include"../../drivers/rtc/hym8563/hym8563-internal.h"
#ifdef CONFIG_REGULATOR_RK8XX
#include"../../drivers/power/regulator/rk8xx/rk8xx-private.h"
#endif

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

typedef struct sun6i_settle{
	sun6i_rtc*rtc;
	unsigned clears;
	bool settled;
	bool unlocked;
	uint64_t start,end;
}sun6i_settle;

static void sun6i_clear_hook(void*priv){
	sun6i_settle*settle=priv;
	settle->clears++;
	settle->start=timer_read_tick();
}

static void sun6i_settle_hook(void*priv){
	sun6i_settle*settle=priv;
	settle->settled=true;
	settle->unlocked=!spinlock_locked(&settle->rtc->hw_lock);
	settle->end=timer_read_tick();
}

typedef struct rtc_i2c_fixture{
	i2c_adapter adapter;
	i2c_client client;
	uint8_t regs[256];
}rtc_i2c_fixture;

static int rtc_i2c_xfer(i2c_adapter*adapter,i2c_msg*messages,int count,
	int*done){
	rtc_i2c_fixture*fixture=adapter->algo_data;
	uint8_t reg;
	*done=0;
	if(count==1&&!(messages[0].flags&I2C_M_RD)){
		if(!messages[0].len)return EINVAL;
		reg=messages[0].buf[0];
		if((size_t)reg+messages[0].len-1U>sizeof(fixture->regs))
			return EINVAL;
		memcpy(fixture->regs+reg,messages[0].buf+1,
			messages[0].len-1U);
		*done=1;
		return 0;
	}
	if(count==2&&!(messages[0].flags&I2C_M_RD)&&
		(messages[1].flags&I2C_M_RD)){
		if(messages[0].len!=1)return EINVAL;
		reg=messages[0].buf[0];
		if((size_t)reg+messages[1].len>sizeof(fixture->regs))
			return EINVAL;
		memcpy(messages[1].buf,fixture->regs+reg,messages[1].len);
		*done=2;
		return 0;
	}
	return EINVAL;
}

static uint32_t rtc_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_BYTE|I2C_FUNC_SMBUS_BYTE_DATA|
		I2C_FUNC_SMBUS_WORD_DATA;
}

static const i2c_algorithm rtc_i2c_algorithm={
	.master_xfer=rtc_i2c_xfer,.functionality=rtc_i2c_functionality
};

static int rtc_i2c_init(rtc_i2c_fixture*fixture,const char*name){
	memzero(fixture,sizeof(*fixture));
	fixture->adapter=(i2c_adapter){
		.nr=-1,.algo=&rtc_i2c_algorithm,.algo_data=fixture
	};
	strlcpy(fixture->adapter.name,name,sizeof(fixture->adapter.name));
	if(i2c_add_adapter(&fixture->adapter))return errno?:EIO;
	fixture->client=(i2c_client){
		.addr=0x51,.adapter=&fixture->adapter,.registered=true
	};
	strlcpy(fixture->client.name,name,sizeof(fixture->client.name));
	return 0;
}

static void rtc_i2c_fini(rtc_i2c_fixture*fixture){
	if(fixture->adapter.registered)(void)i2c_del_adapter(&fixture->adapter);
}

#ifdef CONFIG_RTC_DRV_SUN6I
static void test_sun6i_alarm_contract(void){
	sun6i_rtc_variant variant={.rc_osc_rate=32768};
	sun6i_rtc*rtc=zalloc(sizeof(*rtc));
	device dev={0};
	uint8_t*regs=zalloc(SUN6I_REQUIRED_SIZE);
	timespec now={.tv_sec=1700000000};
	rtc_alarm alarm={.time={.tv_sec=1700000060},.enabled=true};
	rtc_alarm off={.enabled=false};
	sun6i_settle settle={0};
	uint64_t frequency;
	if(!check(rtc&&regs,"Sun6i test allocation succeeds"))goto out;
	rtc->dev=&dev,rtc->base=regs,rtc->variant=&variant;
	spinlock_init(&rtc->hw_lock);
	mutex_init(&rtc->op_lock,"sun6i-rtc-test");
	strlcpy(dev.id,"sun6i-rtc-test",sizeof(dev.id));
	dev.data=rtc;
	sun6i_rtc_test_set_clear_hook(sun6i_clear_hook,&settle);
	sun6i_rtc_test_set_settle_hook(sun6i_settle_hook,&settle);
	settle.rtc=rtc,settle.clears=0,settle.settled=false,settle.unlocked=false;
	check(!sun6i_rtc_ops.set_time(&dev,&now),
		"Sun6i test programs its RTC time");
	check(!sun6i_rtc_ops.set_alarm(&dev,&alarm)&&
		sun6i_rtc_readl(rtc,SUN6I_ALRM_EN)&SUN6I_ALRM_EN_CNT_EN&&
		sun6i_rtc_readl(rtc,SUN6I_ALRM_IRQ_EN)&
			SUN6I_ALRM_IRQ_EN_CNT_IRQ_EN&&
		sun6i_rtc_readl(rtc,SUN6I_ALARM_CONFIG)&
			SUN6I_ALARM_CONFIG_WAKEUP,
		"Sun6i rearms a wake alarm");
	frequency=timer_read_freq();
	check(settle.settled&&settle.unlocked,
		"Sun6i releases its hardware lock while the alarm counter settles");
	check(settle.settled&&(!frequency||settle.end-settle.start>=frequency/20000),
		"Sun6i waits for the alarm counter to settle");
	sun6i_rtc_writel(rtc,SUN6I_ALRM_IRQ_STA,
		SUN6I_ALRM_IRQ_STA_CNT_PENDING);
	check(!sun6i_rtc_ops.alarm_enable(&dev,false)&&
		!(sun6i_rtc_readl(rtc,SUN6I_ALRM_EN)&SUN6I_ALRM_EN_CNT_EN)&&
		!(sun6i_rtc_readl(rtc,SUN6I_ALRM_IRQ_EN)&
			SUN6I_ALRM_IRQ_EN_CNT_IRQ_EN)&&
		settle.clears&&
		!(sun6i_rtc_readl(rtc,SUN6I_ALARM_CONFIG)&
			SUN6I_ALARM_CONFIG_WAKEUP),
		"Sun6i disables and clears its pending wake alarm");
	settle.clears=0;
	check(!sun6i_rtc_ops.set_alarm(&dev,&off)&&settle.clears,
		"Sun6i accepts a deadline-less alarm disable");
	sun6i_rtc_writel(rtc,SUN6I_ALRM_IRQ_STA,
		SUN6I_ALRM_IRQ_STA_CNT_PENDING);
	settle.clears=0;
	check(!sun6i_rtc_ops.set_alarm(&dev,&alarm)&&
		settle.clears&&
		sun6i_rtc_readl(rtc,SUN6I_ALRM_IRQ_EN)&
			SUN6I_ALRM_IRQ_EN_CNT_IRQ_EN,
		"Sun6i rearm clears the old pending latch");
	sun6i_rtc_test_set_clear_hook(NULL,NULL);
	sun6i_rtc_test_set_settle_hook(NULL,NULL);
out:
	sun6i_rtc_test_set_clear_hook(NULL,NULL);
	sun6i_rtc_test_set_settle_hook(NULL,NULL);
	free(rtc);
	free(regs);
}
#endif

#ifdef CONFIG_RTC_DRV_HYM8563
static void test_hym_alarm_contract(void){
	rtc_i2c_fixture fixture;
	hym8563*hym=zalloc(sizeof(*hym));
	device dev={0};
	time_t alarm_sec=1700000040;
	rtc_alarm alarm={.enabled=true},off={.enabled=false};
	alarm_sec-=alarm_sec%60;
	alarm.time.tv_sec=alarm_sec+60;
	if(!check(hym,"HYM8563 fixture allocation"))return;
	if(!check(!rtc_i2c_init(&fixture,"hym8563-test"),
		"HYM8563 fixture initializes")){free(hym);return;}
	hym->client=&fixture.client;
	mutex_init(&hym->op_lock,"hym8563-test");
	strlcpy(dev.id,"hym8563-test",sizeof(dev.id));
	dev.data=hym;
	fixture.regs[HYM8563_CTL2]=HYM8563_CTL2_AIE|HYM8563_CTL2_AF;
	check(!hym_rtc_ops.set_alarm(&dev,&off),
		"HYM8563 accepts a deadline-less alarm disable");
	check(!(fixture.regs[HYM8563_CTL2]&
		(HYM8563_CTL2_AIE|HYM8563_CTL2_AF)),
		"HYM8563 disable clears AIE and AF");
	fixture.regs[HYM8563_CTL2]=HYM8563_CTL2_AIE|HYM8563_CTL2_AF;
	check(!hym_rtc_ops.set_alarm(&dev,&alarm)&&
		(fixture.regs[HYM8563_CTL2]&HYM8563_CTL2_AIE)&&
		!(fixture.regs[HYM8563_CTL2]&HYM8563_CTL2_AF),
		"HYM8563 rearm clears stale AF before enabling AIE");
	fixture.regs[HYM8563_CTL2]=HYM8563_CTL2_AIE|HYM8563_CTL2_AF;
	check(!hym_rtc_ops.alarm_enable(&dev,false)&&
		!(fixture.regs[HYM8563_CTL2]&
			(HYM8563_CTL2_AIE|HYM8563_CTL2_AF)),
		"HYM8563 standalone disable clears the alarm flag");
	rtc_i2c_fini(&fixture);
	free(hym);
}
#endif

#ifdef CONFIG_REGULATOR_RK8XX
static const rk8xx_rtc_regs rk8xx_test_regs={
	.seconds=0x00,
	.alarm_seconds=0x08,
	.control=0x10,
	.status=0x11,
	.interrupt=0x12,
	.parent_status=0x4c,
	.parent_mask=0x4d,
	.parent_alarm_bit=BIT(5),
};

typedef struct rk8xx_race{
	rk8xx_data*data;
	bool called,locked;
}rk8xx_race;

static void rk8xx_race_hook(void*priv){
	rk8xx_race*race=priv;
	race->called=true;
	race->locked=mutex_is_locked(&race->data->lock);
}

static void test_rk8xx_alarm_contract(void){
	rtc_i2c_fixture fixture;
	rk8xx_data*data=zalloc(sizeof(*data));
	device dev={0};
	rtc_alarm alarm={.time={.tv_sec=1700000060},.enabled=true};
	rtc_alarm off={.enabled=false};
	rk8xx_race race={0};
	if(!check(data,"RK8xx fixture allocation"))return;
	if(!check(!rtc_i2c_init(&fixture,"rk8xx-rtc-test"),
		"RK8xx fixture initializes")){free(data);return;}
	data->i2c=&fixture.client,data->rtc_regs=&rk8xx_test_regs;
	mutex_init(&data->lock,"rk8xx-rtc-test");
	strlcpy(dev.id,"rk8xx-rtc-test",sizeof(dev.id));
	dev.data=data;
	fixture.regs[data->rtc_regs->interrupt]=BIT(3);
	fixture.regs[data->rtc_regs->status]=0xff;
	check(!rk8xx_rtc_ops.set_alarm(&dev,&off)&&
		!(fixture.regs[data->rtc_regs->interrupt]&BIT(3))&&
		fixture.regs[data->rtc_regs->status]==0xfe,
		"RK8xx accepts a deadline-less disable and clears its latch");
	fixture.regs[data->rtc_regs->status]=0xff;
	check(!rk8xx_rtc_ops.set_alarm(&dev,&alarm)&&
		(fixture.regs[data->rtc_regs->interrupt]&BIT(3))&&
		fixture.regs[data->rtc_regs->status]==0xfe,
		"RK8xx rearm clears the old latch before enabling");
	check(!rk8xx_rtc_ops.alarm_enable(&dev,false)&&
		!(fixture.regs[data->rtc_regs->interrupt]&BIT(3))&&
		fixture.regs[data->rtc_regs->status]==0xfe,
		"RK8xx standalone disable clears its latch");

	fixture.regs[data->rtc_regs->parent_status]|=
		data->rtc_regs->parent_alarm_bit;
	{
		uint8_t status=0;
		check(!i2c_smbus_read_byte_data(&fixture.client,
			data->rtc_regs->parent_status,&status)&&
			(status&data->rtc_regs->parent_alarm_bit),
			"RK8xx fixture exposes its parent alarm status");
	}
	rk8xx_rtc_test_set_irq_hook(NULL,NULL);
	check(!rk8xx_rtc_test_irq(&dev),
		"RK8xx IRQ fixture handles a pending alarm");
	fixture.regs[data->rtc_regs->parent_status]|=
		data->rtc_regs->parent_alarm_bit;
	race.data=data;
	rk8xx_rtc_test_set_irq_hook(rk8xx_race_hook,&race);
	check(!rk8xx_rtc_test_irq(&dev)&&race.called&&race.locked,
		"RK8xx IRQ holds its driver lock through alarm capture");
	rk8xx_rtc_test_set_irq_hook(NULL,NULL);
out:
	rk8xx_rtc_test_set_irq_hook(NULL,NULL);
	rtc_i2c_fini(&fixture);
	free(data);
}
#endif

#ifdef CONFIG_RTC_DRV_DS1307
#include"../../drivers/rtc/rtc-ds1307/ds1307-internal.h"

static void test_ds1307_alarm_caps(void){
	ds1307 ds={0};
	ds.desc=&ds_descs[DS_1337];
	ds_init_alarm_ops(&ds);
	check(ds.rtc_ops.set_alarm==ds_set_alarm&&
		ds.rtc_ops.alarm_granularity_sec==1&&
		ds.rtc_ops.alarm_range_min_sec==946684800LL&&
		ds.rtc_ops.alarm_range_max_sec==7258118399LL&&
		ds.rtc_ops.alarm_horizon_sec==RTC_ALARM_HORIZON_MONTHLY,
		"DS1337 advertises monthly alarms across 2000-2199");
	memset(&ds,0,sizeof(ds));
	ds.desc=&ds_descs[MCP794XX];
	ds_init_alarm_ops(&ds);
	check(ds.rtc_ops.alarm_granularity_sec==1&&
		ds.rtc_ops.alarm_range_max_sec==4102444799LL&&
		ds.rtc_ops.alarm_horizon_sec==RTC_ALARM_HORIZON_YEARLY,
		"MCP794XX advertises yearly alarms across 2000-2099");
	memset(&ds,0,sizeof(ds));
	ds.desc=&ds_descs[RX8130];
	ds_init_alarm_ops(&ds);
	check(ds.rtc_ops.alarm_granularity_sec==60&&
		ds.rtc_ops.alarm_range_max_sec==4102444799LL&&
		ds.rtc_ops.alarm_horizon_sec==RTC_ALARM_HORIZON_MONTHLY,
		"RX8130 advertises minute monthly alarms across 2000-2099");
}
#endif

static int rtc_alarm_contract_selftest(void){
	passed=failed=0;
#ifdef CONFIG_RTC_DRV_SUN6I
	test_sun6i_alarm_contract();
#endif
#ifdef CONFIG_RTC_DRV_HYM8563
	test_hym_alarm_contract();
#endif
#ifdef CONFIG_REGULATOR_RK8XX
	test_rk8xx_alarm_contract();
#endif
#ifdef CONFIG_RTC_DRV_DS1307
	test_ds1307_alarm_caps();
#endif
	log_info("RTC alarm backend contracts: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(rtc_alarm_contract,"rtc-alarm-contract",
	"RTC alarm disarm, rearm and wake contracts",
	rtc_alarm_contract_selftest,SELFTEST_DEFAULT);
