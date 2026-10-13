/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Haoyu HYM8563 RTC and clock output support, adapted from Linux.
 */

#define TAG "hym8563"
#include"hym8563-internal.h"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/irq.h>
#include<kernel/time/rtc.h>
#include<kernel/soc/clock.h>

static bool hym_leap(unsigned year){
	return year%4U==0&&(year%100U!=0||year%400U==0);
}

static unsigned hym_month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1||month>12)return 0;
	return month==2&&hym_leap(year)?29:days[month-1];
}

static int hym_calendar_to_time(const hym_calendar*calendar,time_t*out){
	uint64_t days=0,seconds;
	if(
		!calendar||!out||calendar->year<1970||calendar->month<1||
		calendar->month>12||calendar->day<1||
		calendar->day>hym_month_days(calendar->year,calendar->month)||
		calendar->hour>23||calendar->minute>59||calendar->second>59
	)return EINVAL;
	for(unsigned year=1970;year<calendar->year;year++)days+=hym_leap(year)?366:365;
	for(unsigned month=1;month<calendar->month;month++)
		days+=hym_month_days(calendar->year,month);
	days+=calendar->day-1U;
	seconds=days*86400U+calendar->hour*3600U+
		calendar->minute*60U+calendar->second;
	if(seconds>(uint64_t)INT64_MAX)return ERANGE;
	*out=(time_t)seconds;
	return 0;
}

static int hym_time_to_calendar(time_t value,hym_calendar*calendar){
	uint64_t seconds,days;
	unsigned year=1970,month=1,year_days,month_days;
	if(!calendar||value<0)return EINVAL;
	seconds=(uint64_t)value,days=seconds/86400U;
	calendar->wday=(unsigned)((days+4U)%7U);
	while(days>=(year_days=hym_leap(year)?366U:365U))days-=year_days,year++;
	while(days>=(month_days=hym_month_days(year,month)))days-=month_days,month++;
	calendar->year=year,calendar->month=month,calendar->day=(unsigned)days+1U;
	seconds%=86400U;
	calendar->hour=(unsigned)(seconds/3600U),seconds%=3600U;
	calendar->minute=(unsigned)(seconds/60U);
	calendar->second=(unsigned)(seconds%60U);
	return 0;
}

static uint8_t hym_bcd(unsigned value){
	return (uint8_t)(((value/10U)<<4)|(value%10U));
}

static unsigned hym_bin(uint8_t value){
	return (value>>4)*10U+(value&0x0fU);
}

static bool hym_valid_bcd(uint8_t value){
	return (value&0x0fU)<=9U&&((value>>4)&0x0fU)<=9U;
}

static int hym_read_block(hym8563*hym,uint8_t reg,void*buffer,size_t length){
	uint8_t command=reg;
	int done=0,r;
	i2c_msg messages[2]={
		{
			.addr=hym->client->addr,
			.flags=hym->client->flags&I2C_M_TEN,
			.len=1,
			.buf=&command,
		},
		{
			.addr=hym->client->addr,
			.flags=(hym->client->flags&I2C_M_TEN)|I2C_M_RD,
			.len=(uint16_t)length,
			.buf=buffer,
		},
	};
	if(unlikely(!buffer||!length||length>UINT16_MAX))return EINVAL;
	r=i2c_transfer(hym->client->adapter,messages,ARRAY_SIZE(messages),&done);
	return r?:done==2?0:EIO;
}

static int hym_write_block(hym8563*hym,uint8_t reg,const void*buffer,size_t length){
	uint8_t payload[17];
	int done=0,r;
	i2c_msg message={
		.addr=hym->client->addr,
		.flags=hym->client->flags&I2C_M_TEN,
		.buf=payload,
	};
	if(unlikely(!buffer||!length||length>sizeof(payload)-1U))return EINVAL;
	payload[0]=reg,memcpy(payload+1,buffer,length);
	message.len=(uint16_t)(length+1U);
	r=i2c_transfer(hym->client->adapter,&message,1,&done);
	return r?:done==1?0:EIO;
}

static int hym_update_bits(hym8563*hym,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t old,new_value;
	int r;
	if(unlikely(!hym))return EINVAL;
	if((r=mutex_lock(&hym->op_lock))!=0)return r;
	if((r=i2c_smbus_read_byte_data(hym->client,reg,&old))==0){
		new_value=(old&~mask)|(value&mask);
		if(new_value!=old)
			r=i2c_smbus_write_byte_data(hym->client,reg,new_value);
	}
	mutex_unlock(&hym->op_lock);
	return r;
}

static int hym_read_calendar(hym8563*hym,hym_calendar*calendar){
	static const uint8_t masks[]={0x7f,0x7f,0x3f,0x3f,0x07,0x1f,0xff};
	uint8_t data[7];
	int r;
	if((r=hym_read_block(hym,HYM8563_SEC,data,sizeof(data)))!=0)return r;
	if(data[0]&HYM8563_SEC_VL)return ENODATA;
	for(unsigned i=0;i<ARRAY_SIZE(data);i++)
		if(!hym_valid_bcd(data[i]&masks[i]))return ENODATA;
	calendar->second=hym_bin(data[0]&0x7fU);
	calendar->minute=hym_bin(data[1]&0x7fU);
	calendar->hour=hym_bin(data[2]&0x3fU);
	calendar->day=hym_bin(data[3]&0x3fU);
	calendar->wday=hym_bin(data[4]&0x07U);
	calendar->month=hym_bin(data[5]&0x1fU);
	calendar->year=hym_bin(data[6])+2000U;
	if(calendar->wday>6||hym_calendar_to_time(calendar,(time_t[1]){0})!=0)
		return ENODATA;
	return 0;
}

static int hym_read_time(device*dev,timespec*time){
	hym8563*hym=dev?dev->data:NULL;
	hym_calendar calendar;
	if(unlikely(!hym||!time))return EINVAL;
	CHKRET(hym_read_calendar(hym,&calendar));
	CHKRET(hym_calendar_to_time(&calendar,&time->tv_sec));
	time->tv_nsec=0;
	return 0;
}

static int hym_set_time(device*dev,const timespec*time){
	hym8563*hym=dev?dev->data:NULL;
	hym_calendar calendar;
	uint8_t data[7];
	int r;
	if(unlikely(!hym||!time||time->tv_nsec<0||time->tv_nsec>=1000000000L))
		return EINVAL;
	CHKRET(hym_time_to_calendar(time->tv_sec,&calendar));
	if(calendar.year<2000||calendar.year>=2100)return ERANGE;
	data[0]=hym_bcd(calendar.second),data[1]=hym_bcd(calendar.minute);
	data[2]=hym_bcd(calendar.hour),data[3]=hym_bcd(calendar.day);
	data[4]=hym_bcd(calendar.wday),data[5]=hym_bcd(calendar.month);
	data[6]=hym_bcd(calendar.year-2000U);
	if((r=i2c_smbus_write_byte_data(hym->client,HYM8563_CTL1,HYM8563_CTL1_STOP))!=0)return r;
	r=hym_write_block(hym,HYM8563_SEC,data,sizeof(data));
	if(i2c_smbus_write_byte_data(hym->client,HYM8563_CTL1,0)!=0&&!r)r=EIO;
	return r;
}

static int hym_alarm_enable(device*dev,bool enable){
	hym8563*hym=dev?dev->data:NULL;
	if(unlikely(!hym))return EINVAL;
	return hym_update_bits(hym,HYM8563_CTL2,HYM8563_CTL2_AIE,enable?HYM8563_CTL2_AIE:0);
}

static bool hym_alarm_matches(const hym_calendar*calendar,const uint8_t*alarm){
	return (alarm[0]&HYM8563_ALM_DISABLE||
		hym_bin(alarm[0]&0x7fU)==calendar->minute)&&
		(alarm[1]&HYM8563_ALM_DISABLE||
		hym_bin(alarm[1]&0x3fU)==calendar->hour)&&
		(alarm[2]&HYM8563_ALM_DISABLE||
		hym_bin(alarm[2]&0x3fU)==calendar->day)&&
		(alarm[3]&HYM8563_ALM_DISABLE||
		hym_bin(alarm[3]&0x07U)==calendar->wday);
}

static int hym_read_alarm(device*dev,rtc_alarm*alarm){
	hym8563*hym=dev?dev->data:NULL;
	hym_calendar calendar;
	uint8_t data[4],control;
	time_t now,candidate;
	int r;
	if(unlikely(!hym||!alarm))return EINVAL;
	if(
		(r=hym_read_block(hym,HYM8563_ALM_MIN,data,sizeof(data)))!=0||
		(r=i2c_smbus_read_byte_data(hym->client,HYM8563_CTL2,&control))!=0
	)
		return r;
	if(
		(r=hym_read_calendar(hym,&calendar))!=0||
		(r=hym_calendar_to_time(&calendar,&now))!=0
	)return r;
	candidate=(now/60+1)*60;
	for(unsigned i=0;i<366U*24U*60U;i++,candidate+=60){
		if(hym_time_to_calendar(candidate,&calendar)!=0)return EIO;
		if(hym_alarm_matches(&calendar,data))break;
		if(i+1U==366U*24U*60U)return ERANGE;
	}
	alarm->time=(timespec){.tv_sec=candidate,.tv_nsec=0};
	alarm->enabled=!!(control&HYM8563_CTL2_AIE);
	alarm->pending=!!(control&HYM8563_CTL2_AF);
	return 0;
}

static int hym_set_alarm(device*dev,const rtc_alarm*alarm){
	hym8563*hym=dev?dev->data:NULL;
	hym_calendar calendar;
	uint8_t data[4];
	int r;
	if(unlikely(!hym||!alarm||alarm->time.tv_nsec))return EINVAL;
	CHKRET(hym_time_to_calendar(alarm->time.tv_sec,&calendar));
	if(calendar.second)return EINVAL;
	data[0]=hym_bcd(calendar.minute),data[1]=hym_bcd(calendar.hour);
	data[2]=hym_bcd(calendar.day),data[3]=HYM8563_ALM_DISABLE;
	if((r=hym_alarm_enable(dev,false))!=0)return r;
	if((r=hym_write_block(hym,HYM8563_ALM_MIN,data,sizeof(data)))!=0)return r;
	if(alarm->enabled)return hym_alarm_enable(dev,true);
	return 0;
}

const rtc_ops hym_rtc_ops={
	.read_time=hym_read_time,
	.set_time=hym_set_time,
	.read_alarm=hym_read_alarm,
	.set_alarm=hym_set_alarm,
	.alarm_enable=hym_alarm_enable,
};

static bool hym_irq_handler(unsigned irq,void*arg){
	hym8563*hym=arg;
	bool handled=false;
	uintn_t flags;
	if(!hym)return false;
	flags=spinlock_lock_irqsave(&hym->irq_lock);
	if(hym->irq_claimed&&!hym->irq_stopping&&irq==hym->irq){
		hym->irq_pending=true;
		irq_disable(irq);
		wait_queue_wake_all(&hym->irq_wait);
		handled=true;
	}
	spinlock_unlock_irqrestore(&hym->irq_lock,flags);
	return handled;
}

static int hym_irq_thread(void*arg){
	hym8563*hym=arg;
	for(;;){
		uint8_t control;
		bool alarm=false;
		int r;
		uintn_t flags=spinlock_lock_irqsave(&hym->irq_lock);
		while(!hym->irq_stopping&&!hym->irq_pending){
			r=wait_queue_wait_guarded_irqsave(
				&hym->irq_wait,&hym->irq_lock,&flags);
			if(r){
				spinlock_unlock_irqrestore(&hym->irq_lock,flags);
				return r;
			}
		}
		if(hym->irq_stopping){
			spinlock_unlock_irqrestore(&hym->irq_lock,flags);
			break;
		}
		hym->irq_pending=false;
		spinlock_unlock_irqrestore(&hym->irq_lock,flags);

		r=mutex_lock(&hym->op_lock);
		if(!r){
			r=i2c_smbus_read_byte_data(hym->client,HYM8563_CTL2,&control);
			if(!r&&(control&HYM8563_CTL2_AF)){
				alarm=true;
				control&=(uint8_t)~HYM8563_CTL2_AF;
				r=i2c_smbus_write_byte_data(hym->client,HYM8563_CTL2,control);
			}
			mutex_unlock(&hym->op_lock);
		}
		if(!r&&alarm)rtc_alarm_notify(&hym->rtc_dev);

		flags=spinlock_lock_irqsave(&hym->irq_lock);
		if(hym->irq_claimed&&!hym->irq_stopping)irq_enable(hym->irq);
		spinlock_unlock_irqrestore(&hym->irq_lock,flags);
	}
	return 0;
}

void hym_stop_irq(hym8563*hym){
	task*worker;
	bool claimed;
	uintn_t flags;
	if(!hym)return;
	flags=spinlock_lock_irqsave(&hym->irq_lock);
	claimed=hym->irq_claimed;
	hym->irq_claimed=false;
	hym->irq_stopping=true;
	worker=hym->irq_worker;
	wait_queue_wake_all(&hym->irq_wait);
	spinlock_unlock_irqrestore(&hym->irq_lock,flags);
	if(claimed)(void)irq_unregister_handler(hym->irq,hym_irq_handler,hym);
	if(worker)(void)task_join(worker,NULL);
	flags=spinlock_lock_irqsave(&hym->irq_lock);
	hym->irq_worker=NULL;
	hym->irq_pending=false;
	spinlock_unlock_irqrestore(&hym->irq_lock,flags);
}

int hym_start_irq(hym8563*hym){
	uintn_t flags;
	int r;
	if(unlikely(!hym))return EINVAL;
	hym->irq_worker=task_create_kernel_ex(
		"hym8563-irq",hym_irq_thread,hym,TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!hym->irq_worker))
		return errno?:ENOMEM;
	if((r=task_start(hym->irq_worker))!=0){
		task_free(hym->irq_worker);
		hym->irq_worker=NULL;
		return r;
	}
	flags=spinlock_lock_irqsave(&hym->irq_lock);
	hym->irq_stopping=false;
	hym->irq_claimed=true;
	spinlock_unlock_irqrestore(&hym->irq_lock,flags);
	if((r=irq_register(hym->irq,hym_irq_handler,hym,"hym8563-rtc"))!=0){
		hym_stop_irq(hym);
		return r;
	}
	return 0;
}

static uint64_t hym_clk_rate(clk_hw*hw,uint64_t parent_rate){
	static const uint32_t rates[]={32768,1024,32,1};
	hym8563*hym=hw?hw->private:NULL;
	uint8_t value;
	(void)parent_rate;
	if(!hym||i2c_smbus_read_byte_data(hym->client,HYM8563_CLKOUT,&value)!=0)
		return 0;
	return rates[value&HYM8563_CLKOUT_MASK];
}

static int64_t hym_clk_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	static const uint32_t rates[]={32768,1024,32,1};
	(void)hw;
	(void)parent_rate;
	for(unsigned i=0;i<ARRAY_SIZE(rates);i++)if(rates[i]<=rate)return rates[i];
	return 1;
}

static int hym_clk_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	static const uint32_t rates[]={32768,1024,32,1};
	hym8563*hym=hw?hw->private:NULL;
	(void)parent_rate;
	if(!hym)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(rates);i++)if(rates[i]==rate){
		return hym_update_bits(hym,HYM8563_CLKOUT,HYM8563_CLKOUT_MASK,(uint8_t)i);
	}
	return EINVAL;
}

static int hym_clk_prepare(clk_hw*hw){
	hym8563*hym=hw?hw->private:NULL;
	if(!hym)return EINVAL;
	return hym_update_bits(hym,HYM8563_CLKOUT,HYM8563_CLKOUT_ENABLE,HYM8563_CLKOUT_ENABLE);
}

static void hym_clk_unprepare(clk_hw*hw){
	hym8563*hym=hw?hw->private:NULL;
	if(hym)(void)hym_update_bits(hym,HYM8563_CLKOUT,HYM8563_CLKOUT_ENABLE,0);
}

static int hym_clk_enabled(clk_hw*hw){
	hym8563*hym=hw?hw->private:NULL;
	uint8_t value;
	if(!hym)return EINVAL;
	CHKRET(i2c_smbus_read_byte_data(hym->client,HYM8563_CLKOUT,&value));
	return !!(value&HYM8563_CLKOUT_ENABLE);
}

const clk_ops hym_clk_ops={
	.prepare=hym_clk_prepare,
	.unprepare=hym_clk_unprepare,
	.is_enabled=hym_clk_enabled,
	.recalc_rate=hym_clk_rate,
	.round_rate=hym_clk_round,
	.set_rate=hym_clk_set_rate,
};
