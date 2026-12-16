/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner sun6i and later RTC, adapted from Linux rtc-sun6i.c.
 */

#define TAG "sun6i-rtc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/storage/eeprom.h>
#include<kernel/core/irq.h>
#include<kernel/time/rtc.h>
#include"sun6i-rtc-internal.h"

static bool sun6i_leap_year(unsigned year){
	return year%4U==0U&&(year%100U!=0U||year%400U==0U);
}

static unsigned sun6i_month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1U||month>12U)return 0;
	return month==2U&&sun6i_leap_year(year)?29U:days[month-1U];
}

static uint64_t sun6i_days_before_year(unsigned year){
	uint64_t previous=(uint64_t)year-1U;
	return (uint64_t)year*365U+previous/4U-previous/100U+previous/400U;
}

static int sun6i_calendar_to_seconds(
	unsigned year,unsigned month,unsigned day,unsigned hour,unsigned minute,
	unsigned second,time_t*out
){
	uint64_t days,seconds;
	if(unlikely(!out||year<SUN6I_YEAR_MIN||month<1U||month>12U||day<1U||day>sun6i_month_days(year,month)||hour>23U||minute>59U||second>59U))
		return EINVAL;
	days=sun6i_days_before_year(year)-sun6i_days_before_year(SUN6I_YEAR_MIN);
	for(unsigned m=1;m<month;m++)days+=sun6i_month_days(year,m);
	days+=day-1U;
	seconds=days*SUN6I_SECONDS_PER_DAY+hour*3600U+minute*60U+second;
	if(seconds>INT64_MAX)return EOVERFLOW;
	*out=(time_t)seconds;
	return 0;
}

static int sun6i_seconds_to_calendar(
	time_t value,unsigned*year,unsigned*month,unsigned*day,unsigned*hour,
	unsigned*minute,unsigned*second
){
	uint64_t days,remainder;
	unsigned y=SUN6I_YEAR_MIN,m=1,span;
	if(value<0)return ERANGE;
	days=(uint64_t)value/SUN6I_SECONDS_PER_DAY;
	remainder=(uint64_t)value%SUN6I_SECONDS_PER_DAY;
	while(days>=(span=sun6i_leap_year(y)?366U:365U)){
		days-=span;
		if(unlikely(++y>2200U))return ERANGE;
	}
	while(days>=(span=sun6i_month_days(y,m)))days-=span,m++;
	if(year)*year=y;
	if(month)*month=m;
	if(day)*day=(unsigned)days+1U;
	if(hour)*hour=(unsigned)(remainder/3600U);
	remainder%=3600U;
	if(minute)*minute=(unsigned)(remainder/60U);
	if(second)*second=(unsigned)(remainder%60U);
	return 0;
}

static int sun6i_rtc_sample(sun6i_rtc*rtc,uint32_t*date,uint32_t*hms){
	uint32_t first_date,first_hms;
	for(unsigned i=0;i<SUN6I_STABLE_READ_LOOPS;i++){
		first_date=sun6i_rtc_readl(rtc,SUN6I_RTC_YMD);
		first_hms=sun6i_rtc_readl(rtc,SUN6I_RTC_HMS);
		if(first_date==sun6i_rtc_readl(rtc,SUN6I_RTC_YMD)&&first_hms==sun6i_rtc_readl(rtc,SUN6I_RTC_HMS)){
			*date=first_date,*hms=first_hms;
			return 0;
		}
	}
	return EAGAIN;
}

static int sun6i_rtc_decode(
	sun6i_rtc*rtc,uint32_t date,uint32_t hms,time_t*out
){
	unsigned hour=(hms>>16)&0x1fU,minute=(hms>>8)&0x3fU;
	unsigned second=hms&0x3fU;
	if(hour>23U||minute>59U||second>59U)return ENODATA;
	if(rtc->variant->linear_day){
		uint64_t seconds=(uint64_t)(date&UINT16_MAX)*SUN6I_SECONDS_PER_DAY+
			hour*3600U+minute*60U+second;
		*out=(time_t)seconds;
		return 0;
	}
	if(sun6i_calendar_to_seconds(SUN6I_YEAR_MIN+((date>>16)&0x3fU),(date>>8)&0xfU,date&0x1fU,hour,minute,second,out)!=0)
		return ENODATA;
	return 0;
}

static int sun6i_rtc_encode(
	sun6i_rtc*rtc,time_t value,uint32_t*date,uint32_t*hms
){
	unsigned year,month,day,hour,minute,second;
	uint64_t days;
	int r;
	if(unlikely(!date||!hms||value<0))return EINVAL;
	if((r=sun6i_seconds_to_calendar(value,&year,&month,&day,&hour,&minute,&second))!=0)return r;
	*hms=(hour<<16)|(minute<<8)|second;
	if(rtc->variant->linear_day){
		days=(uint64_t)value/SUN6I_SECONDS_PER_DAY;
		if(days>SUN6I_LINEAR_DAY_MAX)return ERANGE;
		*date=(uint32_t)days;
		return 0;
	}
	if(year>SUN6I_YEAR_MAX)return ERANGE;
	*date=((year-SUN6I_YEAR_MIN)<<16)|(month<<8)|day;
	if(sun6i_leap_year(year))*date|=BIT(22);
	return 0;
}

static int sun6i_rtc_wait(sun6i_rtc*rtc,uint32_t mask){
	for(unsigned i=0;i<SUN6I_WRITE_WAIT_LOOPS;i++){
		if(!(sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL)&mask))return 0;
		usleep(100);
	}
	return ETIMEDOUT;
}

#ifdef CONFIG_SELFTEST
static void(*sun6i_rtc_test_clear_hook)(void*);
static void*sun6i_rtc_test_clear_priv;
static void(*sun6i_rtc_test_settle_hook)(void*);
static void*sun6i_rtc_test_settle_priv;

void sun6i_rtc_test_set_clear_hook(void(*hook)(void*),void*priv){
	sun6i_rtc_test_clear_hook=hook;
	sun6i_rtc_test_clear_priv=priv;
}

void sun6i_rtc_test_set_settle_hook(void(*hook)(void*),void*priv){
	sun6i_rtc_test_settle_hook=hook;
	sun6i_rtc_test_settle_priv=priv;
}
#endif

static int sun6i_rtc_read_time(device*dev,timespec*time){
	sun6i_rtc*rtc;
	uint32_t date,hms;
	time_t seconds;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)||!time))return EINVAL;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	r=sun6i_rtc_sample(rtc,&date,&hms);
	if(!r)r=sun6i_rtc_decode(rtc,date,hms,&seconds);
	mutex_unlock(&rtc->op_lock);
	if(r)return r;
	time->tv_sec=seconds,time->tv_nsec=0;
	return 0;
}

static int sun6i_rtc_set_time(device*dev,const timespec*time){
	sun6i_rtc*rtc;
	uint32_t date,hms;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)||!time||time->tv_nsec<0||time->tv_nsec>=1000000000L))return EINVAL;
	if((r=sun6i_rtc_encode(rtc,time->tv_sec,&date,&hms))!=0)return r;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	if((r=sun6i_rtc_wait(rtc,SUN6I_LOSC_CTRL_ACC_MASK))!=0)goto done;
	sun6i_rtc_writel(rtc,SUN6I_RTC_HMS,hms);
	if((r=sun6i_rtc_wait(rtc,SUN6I_LOSC_CTRL_RTC_HMS_ACC))!=0)goto done;
	sun6i_rtc_writel(rtc,SUN6I_RTC_YMD,date);
	r=sun6i_rtc_wait(rtc,SUN6I_LOSC_CTRL_RTC_YMD_ACC);
done:
	mutex_unlock(&rtc->op_lock);
	return r;
}

static void sun6i_rtc_alarm_state_locked(sun6i_rtc*rtc,bool enable){
	if(!enable){
		sun6i_rtc_writel(rtc,SUN6I_ALRM_IRQ_STA,SUN6I_ALRM_IRQ_STA_CNT_PENDING);
#ifdef CONFIG_SELFTEST
		if(sun6i_rtc_test_clear_hook)
			sun6i_rtc_test_clear_hook(sun6i_rtc_test_clear_priv);
#endif
	}
	sun6i_rtc_writel(rtc,SUN6I_ALRM_EN,enable?SUN6I_ALRM_EN_CNT_EN:0);
	sun6i_rtc_writel(rtc,SUN6I_ALRM_IRQ_EN,enable?SUN6I_ALRM_IRQ_EN_CNT_IRQ_EN:0);
	sun6i_rtc_writel(rtc,SUN6I_ALARM_CONFIG,enable?SUN6I_ALARM_CONFIG_WAKEUP:0);
}

void sun6i_rtc_alarm_state(sun6i_rtc*rtc,bool enable){
	uintn_t flags=spinlock_lock_irqsave(&rtc->hw_lock);
	sun6i_rtc_alarm_state_locked(rtc,enable);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
}

static int sun6i_rtc_read_alarm(device*dev,rtc_alarm*alarm){
	sun6i_rtc*rtc;
	uint32_t enabled,pending,date,hms,remaining;
	timespec now;
	time_t target=0;
	int r=0;
	if(unlikely(!dev||!(rtc=dev->data)||!alarm))return EINVAL;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	enabled=sun6i_rtc_readl(rtc,SUN6I_ALRM_IRQ_EN);
	pending=sun6i_rtc_readl(rtc,SUN6I_ALRM_IRQ_STA);
	if(rtc->variant->linear_day){
		date=sun6i_rtc_readl(rtc,SUN6I_ALRM_COUNTER);
		hms=sun6i_rtc_readl(rtc,SUN6I_ALRM_COUNTER_HMS);
		r=sun6i_rtc_decode(rtc,date,hms,&target);
	}else if(rtc->alarm_valid)target=rtc->alarm_time;
	else if(enabled&SUN6I_ALRM_IRQ_EN_CNT_IRQ_EN){
		remaining=sun6i_rtc_readl(rtc,SUN6I_ALRM_COUNTER_HMS);
		mutex_unlock(&rtc->op_lock);
		if((r=sun6i_rtc_read_time(dev,&now))!=0)return r;
		if(remaining>(uint64_t)INT64_MAX-(uint64_t)now.tv_sec)return EOVERFLOW;
		target=now.tv_sec+(time_t)remaining;
		goto out;
	}
	mutex_unlock(&rtc->op_lock);
	if(r)return r;
out:
	alarm->time=(timespec){.tv_sec=target,.tv_nsec=0};
	alarm->enabled=!!(enabled&SUN6I_ALRM_IRQ_EN_CNT_IRQ_EN);
	alarm->pending=!!(pending&SUN6I_ALRM_IRQ_STA_CNT_PENDING);
	return 0;
}

static int sun6i_rtc_set_alarm(device*dev,const rtc_alarm*alarm){
	sun6i_rtc*rtc;
	uint32_t counter,hms=0;
	timespec now;
	uint64_t delta;
	uintn_t flags;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)||!alarm))return EINVAL;
	if(!alarm->enabled){
		if((r=mutex_lock(&rtc->op_lock))!=0)return r;
		flags=spinlock_lock_irqsave(&rtc->hw_lock);
		sun6i_rtc_alarm_state_locked(rtc,false);
		spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
		mutex_unlock(&rtc->op_lock);
		return 0;
	}
	if(alarm->time.tv_nsec<0||alarm->time.tv_nsec>=1000000000L||
		alarm->time.tv_sec<0)return EINVAL;
	if(rtc->variant->linear_day){
		if((r=sun6i_rtc_encode(rtc,alarm->time.tv_sec,&counter,&hms))!=0)
			return r;
	}else{
		if((r=sun6i_rtc_read_time(dev,&now))!=0)return r;
		if(alarm->time.tv_sec<=now.tv_sec)return EINVAL;
		delta=(uint64_t)(alarm->time.tv_sec-now.tv_sec);
		if(delta>UINT32_MAX)return ERANGE;
		counter=(uint32_t)delta;
	}
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	sun6i_rtc_alarm_state_locked(rtc,false);
	sun6i_rtc_writel(rtc,SUN6I_ALRM_COUNTER,0);
	if(rtc->variant->linear_day)sun6i_rtc_writel(rtc,SUN6I_ALRM_COUNTER_HMS,0);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	/* op_lock keeps another rearm out while the hardware resets the counter. */
	usleep(100);
#ifdef CONFIG_SELFTEST
	if(sun6i_rtc_test_settle_hook)
		sun6i_rtc_test_settle_hook(sun6i_rtc_test_settle_priv);
#endif
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	sun6i_rtc_writel(rtc,SUN6I_ALRM_COUNTER,counter);
	if(rtc->variant->linear_day)sun6i_rtc_writel(rtc,SUN6I_ALRM_COUNTER_HMS,hms);
	rtc->alarm_time=alarm->time.tv_sec;
	rtc->alarm_valid=true;
	sun6i_rtc_alarm_state_locked(rtc,true);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	mutex_unlock(&rtc->op_lock);
	return 0;
}

static int sun6i_rtc_alarm_enable(device*dev,bool enable){
	sun6i_rtc*rtc;
	uintn_t flags;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)))return EINVAL;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	if(enable&&!rtc->alarm_valid){
		mutex_unlock(&rtc->op_lock);
		return ENODATA;
	}
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	sun6i_rtc_alarm_state_locked(rtc,enable);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	mutex_unlock(&rtc->op_lock);
	return 0;
}

const rtc_ops sun6i_rtc_ops={
	.read_time=sun6i_rtc_read_time,
	.set_time=sun6i_rtc_set_time,
	.read_alarm=sun6i_rtc_read_alarm,
	.set_alarm=sun6i_rtc_set_alarm,
	.alarm_enable=sun6i_rtc_alarm_enable,
	.alarm_granularity_sec=1,
	.alarm_range_min_sec=0,
	.alarm_range_max_sec=2019686399LL,
};

bool sun6i_rtc_alarm_irq(unsigned irq,void*arg){
	sun6i_rtc*rtc=arg;
	rtc_alarm_event event={0};
	uint32_t pending;
	uintn_t flags;
	(void)irq;
	if(unlikely(!rtc))return false;
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	pending=sun6i_rtc_readl(rtc,SUN6I_ALRM_IRQ_STA);
	if(pending&SUN6I_ALRM_IRQ_STA_CNT_PENDING){
		sun6i_rtc_writel(rtc,SUN6I_ALRM_IRQ_STA,SUN6I_ALRM_IRQ_STA_CNT_PENDING);
		rtc_alarm_capture(rtc->dev,&event);
	}
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	if(!(pending&SUN6I_ALRM_IRQ_STA_CNT_PENDING))return false;
	rtc_alarm_notify(rtc->dev,&event);
	return true;
}

static int sun6i_rtc_nvmem_read(
	eeprom_device*eeprom,uint32_t offset,void*buffer,size_t length
){
	sun6i_rtc*rtc=eeprom?eeprom->priv:NULL;
	uint8_t*out=buffer;
	uint32_t word=0,aligned=UINT32_MAX;
	int r;
	if(unlikely(!rtc||(!buffer&&length)))return EINVAL;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	for(size_t i=0;i<length;i++){
		uint32_t current=(offset+(uint32_t)i)&~UINT32_C(3);
		if(current!=aligned){
			aligned=current;
			word=sun6i_rtc_readl(rtc,SUN6I_GP_DATA+current);
		}
		out[i]=(uint8_t)(word>>(8U*((offset+(uint32_t)i)&3U)));
	}
	mutex_unlock(&rtc->op_lock);
	return 0;
}

static int sun6i_rtc_nvmem_write(
	eeprom_device*eeprom,uint32_t offset,const void*buffer,size_t length
){
	sun6i_rtc*rtc=eeprom?eeprom->priv:NULL;
	const uint8_t*in=buffer;
	uint32_t position=offset;
	int r;
	if(unlikely(!rtc||(!buffer&&length)))return EINVAL;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	while(length){
		uint32_t aligned=position&~UINT32_C(3);
		unsigned skip=position&3U;
		size_t take=MIN(length,(size_t)(4U-skip));
		uint32_t word=sun6i_rtc_readl(rtc,SUN6I_GP_DATA+aligned);
		for(size_t i=0;i<take;i++){
			unsigned shift=8U*(skip+(unsigned)i);
			word=(word&~(UINT32_C(0xff)<<shift))|((uint32_t)in[i]<<shift);
		}
		sun6i_rtc_writel(rtc,SUN6I_GP_DATA+aligned,word);
		position+=(uint32_t)take,in+=take,length-=take;
	}
	mutex_unlock(&rtc->op_lock);
	return 0;
}

const eeprom_ops sun6i_rtc_nvmem_ops={
	.read=sun6i_rtc_nvmem_read,
	.write=sun6i_rtc_nvmem_write,
};

uint64_t sun6i_losc_rate(clk_hw*hw,uint64_t parent_rate){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	uint32_t divider=0;
	if(!rtc)return 0;
	if(rtc->variant->linear_day)return 32768U;
	if(rtc->external&&(sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL)&SUN6I_LOSC_CTRL_EXT_OSC))
		return parent_rate;
	if(rtc->variant->fixed_prescaler)
		parent_rate/=rtc->variant->fixed_prescaler;
	if(rtc->variant->has_prescaler)
		divider=sun6i_rtc_readl(rtc,SUN6I_LOSC_CLK_PRESCAL)&0x1fU;
	return parent_rate/(divider+1U);
}
