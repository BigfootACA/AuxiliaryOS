/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rtc-m41t80"
#include"m41t80-internal.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

static bool m41t80_leap(unsigned year){
	return year%4U==0&&(year%100U!=0||year%400U==0);
}

static unsigned m41t80_month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1||month>12)return 0;
	return month==2&&m41t80_leap(year)?29:days[month-1];
}

static int m41t80_calendar_to_time(const m41t80_calendar*calendar,time_t*out){
	uint64_t days=0,seconds;
	if(
		!calendar||!out||calendar->year<1970||calendar->month<1||
		calendar->month>12||calendar->day<1||
		calendar->day>m41t80_month_days(calendar->year,calendar->month)||
		calendar->hour>23||calendar->minute>59||calendar->second>59
	)return EINVAL;
	for(unsigned year=1970;year<calendar->year;year++)days+=m41t80_leap(year)?366:365;
	for(unsigned month=1;month<calendar->month;month++)days+=m41t80_month_days(calendar->year,month);
	days+=calendar->day-1U;
	seconds=days*86400U+calendar->hour*3600U+calendar->minute*60U+calendar->second;
	if(seconds>(uint64_t)INT64_MAX)return ERANGE;
	*out=(time_t)seconds;
	return 0;
}

static int m41t80_time_to_calendar(time_t value,m41t80_calendar*calendar){
	uint64_t seconds,days;
	unsigned year=1970,month=1,year_days,month_days;
	if(!calendar||value<0)return EINVAL;
	seconds=(uint64_t)value,days=seconds/86400U;
	calendar->wday=(unsigned)((days+4U)%7U);
	while(days>=(year_days=m41t80_leap(year)?366U:365U))days-=year_days,year++;
	while(days>=(month_days=m41t80_month_days(year,month)))days-=month_days,month++;
	calendar->year=year,calendar->month=month,calendar->day=(unsigned)days+1U;
	seconds%=86400U;
	calendar->hour=(unsigned)(seconds/3600U),seconds%=3600U;
	calendar->minute=(unsigned)(seconds/60U),calendar->second=(unsigned)(seconds%60U);
	return 0;
}

static uint8_t m41t80_bcd(unsigned value){
	return (uint8_t)(((value/10U)<<4)|(value%10U));
}

static unsigned m41t80_bin(uint8_t value){
	return (value>>4)*10U+(value&0x0fU);
}

static bool m41t80_valid_bcd(uint8_t value){
	return (value&0x0fU)<=9U&&((value>>4)&0x0fU)<=9U;
}

static int m41t80_read_block(m41t80*data,uint8_t reg,void*buffer,size_t length){
	uint8_t command=reg;
	i2c_msg messages[2];
	int done=0,r;
	if(unlikely(!data||!data->client||!buffer||!length||length>UINT16_MAX))return EINVAL;
	messages[0]=(i2c_msg){
		.addr=data->client->addr,
		.flags=data->client->flags&I2C_M_TEN,
		.len=1,
		.buf=&command,
	};
	messages[1]=(i2c_msg){
		.addr=data->client->addr,
		.flags=(data->client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=(uint16_t)length,
		.buf=buffer,
	};
	r=i2c_transfer(data->client->adapter,messages,2,&done);
	return r?:done==2?0:EIO;
}

static int m41t80_write_block(m41t80*data,uint8_t reg,const void*buffer,size_t length){
	uint8_t payload[9];
	i2c_msg message;
	int done=0,r;
	if(unlikely(!data||!data->client||!buffer||!length||length>sizeof(payload)-1U))return EINVAL;
	payload[0]=reg,memcpy(payload+1,buffer,length);
	message=(i2c_msg){
		.addr=data->client->addr,
		.flags=data->client->flags&I2C_M_TEN,
		.len=(uint16_t)(length+1U),
		.buf=payload,
	};
	r=i2c_transfer(data->client->adapter,&message,1,&done);
	return r?:done==1?0:EIO;
}

static int m41t80_read_calendar_locked(m41t80*data,m41t80_calendar*calendar){
	uint8_t flags,regs[8];
	if(i2c_smbus_read_byte_data(data->client,M41T80_REG_FLAGS,&flags)!=0)return EIO;
	if(flags&M41T80_FLAGS_OF)return ENODATA;
	if(m41t80_read_block(data,M41T80_REG_SSEC,regs,sizeof(regs))!=0)return EIO;
	if(
		!m41t80_valid_bcd(regs[M41T80_REG_SEC]&0x7fU)||
		!m41t80_valid_bcd(regs[M41T80_REG_MIN]&0x7fU)||
		!m41t80_valid_bcd(regs[M41T80_REG_HOUR]&0x3fU)||
		!m41t80_valid_bcd(regs[M41T80_REG_DAY]&0x3fU)||
		!m41t80_valid_bcd(regs[M41T80_REG_MON]&0x1fU)||
		!m41t80_valid_bcd(regs[M41T80_REG_YEAR])
	)return ENODATA;
	calendar->second=m41t80_bin(regs[M41T80_REG_SEC]&0x7fU);
	calendar->minute=m41t80_bin(regs[M41T80_REG_MIN]&0x7fU);
	calendar->hour=m41t80_bin(regs[M41T80_REG_HOUR]&0x3fU);
	calendar->day=m41t80_bin(regs[M41T80_REG_DAY]&0x3fU);
	calendar->month=m41t80_bin(regs[M41T80_REG_MON]&0x1fU);
	calendar->year=2000U+m41t80_bin(regs[M41T80_REG_YEAR]);
	calendar->wday=regs[M41T80_REG_WDAY]&0x07U;
	return m41t80_calendar_to_time(calendar,(time_t[1]){0});
}

static int m41t80_read_time(device*dev,timespec*time){
	m41t80*data=dev?dev->data:NULL;
	m41t80_calendar calendar;
	int r;
	if(unlikely(!data||!time))return EINVAL;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	r=m41t80_read_calendar_locked(data,&calendar);
	if(!r)r=m41t80_calendar_to_time(&calendar,&time->tv_sec);
	mutex_unlock(&data->op_lock);
	if(!r)time->tv_nsec=0;
	return r;
}

static int m41t80_set_time(device*dev,const timespec*time){
	m41t80*data=dev?dev->data:NULL;
	m41t80_calendar calendar;
	uint8_t regs[8],value;
	int r;
	if(unlikely(!data||!time||time->tv_nsec<0||time->tv_nsec>=1000000000L))return EINVAL;
	if((r=m41t80_time_to_calendar(time->tv_sec,&calendar))!=0)return r;
	if(calendar.year<2000||calendar.year>2099)return ERANGE;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	regs[0]=0;
	regs[1]=m41t80_bcd(calendar.second);
	regs[2]=m41t80_bcd(calendar.minute);
	regs[3]=m41t80_bcd(calendar.hour);
	regs[4]=m41t80_bcd(calendar.wday);
	regs[5]=m41t80_bcd(calendar.day);
	regs[6]=m41t80_bcd(calendar.month);
	regs[7]=m41t80_bcd(calendar.year-2000U);
	if(data->features&M41T80_FEATURE_SQ_ALT){
		r=i2c_smbus_read_byte_data(data->client,M41T80_REG_WDAY,&value);
		if(!r)regs[4]|=value&0xf0U;
	}else r=0;
	if(!r)r=m41t80_write_block(data,M41T80_REG_SSEC,regs,sizeof(regs));
	if(!r)r=i2c_smbus_write_byte_data(data->client,M41T80_REG_SEC,regs[1]&~M41T80_SEC_ST);
	mutex_unlock(&data->op_lock);
	return r;
}

static int m41t80_alarm_enable(device*dev,bool enable){
	m41t80*data=dev?dev->data:NULL;
	uint8_t value;
	int r;
	if(!data)return EINVAL;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	r=i2c_smbus_read_byte_data(data->client,M41T80_REG_ALARM_MON,&value);
	if(!r){
		value=enable?value|M41T80_ALMON_AFE:value&~M41T80_ALMON_AFE;
		r=i2c_smbus_write_byte_data(data->client,M41T80_REG_ALARM_MON,value);
	}
	mutex_unlock(&data->op_lock);
	return r;
}

static int m41t80_read_alarm(device*dev,rtc_alarm*alarm){
	m41t80*data=dev?dev->data:NULL;
	m41t80_calendar calendar;
	uint8_t regs[5],flags,control;
	time_t now,candidate;
	int r;
	if(unlikely(!data||!alarm))return EINVAL;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	r=m41t80_read_block(data,M41T80_REG_ALARM_MON,regs,sizeof(regs));
	if(!r)r=i2c_smbus_read_byte_data(data->client,M41T80_REG_FLAGS,&flags);
	if(!r)r=i2c_smbus_read_byte_data(data->client,M41T80_REG_ALARM_MON,&control);
	if(!r&&!(control&M41T80_ALMON_AFE)){
		*alarm=(rtc_alarm){0};
		goto out;
	}
	if(!r)r=m41t80_read_calendar_locked(data,&calendar);
	if(!r)r=m41t80_calendar_to_time(&calendar,&now);
	if(!r){
		calendar.month=m41t80_bin(regs[0]&0x3fU);
		calendar.day=m41t80_bin(regs[1]&0x3fU);
		calendar.hour=m41t80_bin(regs[2]&0x3fU);
		calendar.minute=m41t80_bin(regs[3]&0x7fU);
		calendar.second=m41t80_bin(regs[4]&0x7fU);
		if(calendar.month<1||calendar.month>12||calendar.day<1||
			calendar.day>m41t80_month_days(calendar.year,calendar.month))r=ENODATA;
	}
	if(!r)r=m41t80_calendar_to_time(&calendar,&candidate);
	if(!r&&candidate<=now){
		calendar.year++;
		r=m41t80_calendar_to_time(&calendar,&candidate);
	}
	if(!r){
		alarm->time=(timespec){.tv_sec=candidate},alarm->enabled=true,
			alarm->pending=!!(flags&M41T80_FLAGS_AF);
	}
out:
	mutex_unlock(&data->op_lock);
	return r;
}

static int m41t80_set_alarm(device*dev,const rtc_alarm*alarm){
	m41t80*data=dev?dev->data:NULL;
	m41t80_calendar calendar;
	uint8_t regs[5],control,flags;
	int r;
	if(unlikely(!data||!alarm))return EINVAL;
	if((r=m41t80_time_to_calendar(alarm->time.tv_sec,&calendar))!=0)return r;
	if(calendar.year<2000||calendar.year>2099)return ERANGE;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	r=i2c_smbus_read_byte_data(data->client,M41T80_REG_ALARM_MON,&control);
	if(!r)r=i2c_smbus_read_byte_data(data->client,M41T80_REG_FLAGS,&flags);
	if(!r)r=i2c_smbus_write_byte_data(data->client,M41T80_REG_ALARM_MON,control&~M41T80_ALMON_AFE);
	if(!r)r=i2c_smbus_write_byte_data(data->client,M41T80_REG_FLAGS,flags&~M41T80_FLAGS_AF);
	regs[0]=m41t80_bcd(calendar.month)|(control&M41T80_ALMON_SQWE);
	regs[1]=m41t80_bcd(calendar.day),regs[2]=m41t80_bcd(calendar.hour);
	regs[3]=m41t80_bcd(calendar.minute),regs[4]=m41t80_bcd(calendar.second);
	if(!r)r=m41t80_write_block(data,M41T80_REG_ALARM_MON,regs,sizeof(regs));
	if(!r&&alarm->enabled)r=i2c_smbus_write_byte_data(data->client,M41T80_REG_ALARM_MON,regs[0]|M41T80_ALMON_AFE);
	mutex_unlock(&data->op_lock);
	return r;
}

int m41t80_probe(i2c_client*client,const i2c_device_id*id){
	m41t80*data;
	uintptr_t match_data;
	uint8_t value;
	int r;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C))return ENOTSUP;
	match_data=client->of_match?(uintptr_t)client->of_match->data:id?id->driver_data:0;
	if(!match_data)return ENODEV;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client,data->features=(uint32_t)match_data;
	mutex_init(&data->op_lock,"m41t80-ops");
	strlcpy(data->rtc_dev.id,"m41t80-rtc",sizeof(data->rtc_dev.id));
	data->rtc_dev.data=data,data->rtc_dev.status=DEVICE_STARTED;
	if((r=i2c_smbus_read_byte_data(client,M41T80_REG_ALARM_HOUR,&value))!=0)goto fail;
	if(value&M41T80_ALHOUR_HT)
		if((r=i2c_smbus_write_byte_data(client,M41T80_REG_ALARM_HOUR,value&~M41T80_ALHOUR_HT))!=0)goto fail;
	if((r=i2c_smbus_read_byte_data(client,M41T80_REG_SEC,&value))!=0)goto fail;
	if(value&M41T80_SEC_ST)
		if((r=i2c_smbus_write_byte_data(client,M41T80_REG_SEC,value&~M41T80_SEC_ST))!=0)goto fail;
	data->rtc_ops=(rtc_ops){
		.read_time=m41t80_read_time,
		.set_time=m41t80_set_time,
		.read_alarm=m41t80_read_alarm,
		.set_alarm=m41t80_set_alarm,
		.alarm_enable=m41t80_alarm_enable,
		.alarm_granularity_sec=1,
		.alarm_range_min_sec=946684800LL,
		.alarm_range_max_sec=4102444799LL,
		.alarm_horizon_sec=RTC_ALARM_HORIZON_YEARLY,
	};
	client->data=data;
	r=rtc_register_ops(&data->rtc_dev,&data->rtc_ops);
	if(r&&r!=EEXIST)goto fail_data;
	data->rtc_registered=!r;
	log_info("M41T80 RTC registered for %s",client->name);
	return 0;
fail_data:
	client->data=NULL;
fail:
	free(data);
	return r;
}

int m41t80_remove(i2c_client*client){
	m41t80*data=client?client->data:NULL;
	if(!data)return 0;
	if(data->rtc_registered)(void)rtc_unregister(&data->rtc_dev);
	client->data=NULL;
	free(data);
	return 0;
}
