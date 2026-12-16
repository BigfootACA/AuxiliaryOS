/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rtc-rs5c372"
#include"rs5c372-internal.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

static bool rs5c372_leap(unsigned year){
	return year%4U==0&&(year%100U!=0||year%400U==0);
}

static unsigned rs5c372_month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1||month>12)return 0;
	return month==2&&rs5c372_leap(year)?29:days[month-1];
}

static int rs5c372_calendar_to_time(const rs5c372_calendar*calendar,time_t*out){
	uint64_t days=0,seconds;
	if(
		!calendar||!out||calendar->year<1970||calendar->month<1||calendar->month>12||
		calendar->day<1||calendar->day>rs5c372_month_days(calendar->year,calendar->month)||
		calendar->hour>23||calendar->minute>59||calendar->second>59
	)return EINVAL;
	for(unsigned year=1970;year<calendar->year;year++)days+=rs5c372_leap(year)?366:365;
	for(unsigned month=1;month<calendar->month;month++)days+=rs5c372_month_days(calendar->year,month);
	days+=calendar->day-1U;
	seconds=days*86400U+calendar->hour*3600U+calendar->minute*60U+calendar->second;
	if(seconds>(uint64_t)INT64_MAX)return ERANGE;
	*out=(time_t)seconds;
	return 0;
}

static int rs5c372_time_to_calendar(time_t value,rs5c372_calendar*calendar){
	uint64_t seconds,days;
	unsigned year=1970,month=1,year_days,month_days;
	if(!calendar||value<0)return EINVAL;
	seconds=(uint64_t)value,days=seconds/86400U;
	calendar->wday=(unsigned)((days+4U)%7U);
	while(days>=(year_days=rs5c372_leap(year)?366U:365U))days-=year_days,year++;
	while(days>=(month_days=rs5c372_month_days(year,month)))days-=month_days,month++;
	calendar->year=year,calendar->month=month,calendar->day=(unsigned)days+1U;
	seconds%=86400U;
	calendar->hour=(unsigned)(seconds/3600U),seconds%=3600U;
	calendar->minute=(unsigned)(seconds/60U),calendar->second=(unsigned)(seconds%60U);
	return 0;
}

static uint8_t rs5c372_bcd(unsigned value){
	return (uint8_t)(((value/10U)<<4)|(value%10U));
}

static unsigned rs5c372_bin(uint8_t value){
	return (value>>4)*10U+(value&0x0fU);
}

static bool rs5c372_valid_bcd(uint8_t value){
	return (value&0x0fU)<=9U&&((value>>4)&0x0fU)<=9U;
}

static int rs5c372_read_regs(rs5c372*data){
	uint8_t raw[17];
	i2c_msg message={
		.addr=data->client->addr,
		.flags=(data->client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=sizeof(raw),
		.buf=raw,
	};
	int done=0,r;
	if((r=i2c_transfer(data->client->adapter,&message,1,&done))!=0)return r;
	if(done!=1)return EIO;
	memcpy(data->regs,raw+1,sizeof(data->regs));
	return 0;
}

static int rs5c372_write_block(rs5c372*data,unsigned reg,const uint8_t*buffer,size_t length){
	uint8_t payload[17];
	i2c_msg message;
	int done=0,r;
	if(!data||!buffer||!length||length>sizeof(payload)-1U)return EINVAL;
	payload[0]=RS5C_ADDR(reg),memcpy(payload+1,buffer,length);
	message=(i2c_msg){
		.addr=data->client->addr,
		.flags=data->client->flags&I2C_M_TEN,
		.len=(uint16_t)(length+1U),
		.buf=payload,
	};
	r=i2c_transfer(data->client->adapter,&message,1,&done);
	return r?:done==1?0:EIO;
}

static unsigned rs5c372_reg2hour(rs5c372*data,uint8_t value){
	unsigned hour;
	if(data->time24)return rs5c372_bin(value&0x3fU);
	hour=rs5c372_bin(value&0x1fU);
	if(hour==12)hour=0;
	if(value&0x20U)hour+=12;
	return hour;
}

static uint8_t rs5c372_hour2reg(rs5c372*data,unsigned hour){
	if(data->time24)return rs5c372_bcd(hour);
	if(hour>12)return 0x20U|rs5c372_bcd(hour-12U);
	if(hour==12)return 0x20U|rs5c372_bcd(12);
	if(!hour)return rs5c372_bcd(12);
	return rs5c372_bcd(hour);
}

static int rs5c372_read_calendar_locked(rs5c372*data,rs5c372_calendar*calendar){
	uint8_t control;
	if(rs5c372_read_regs(data)!=0)return EIO;
	control=data->regs[RS5C_REG_CTRL2];
	if(
		(data->type==RS5C_R2025SD&&!(control&RS5C_CTRL2_XSTP))||
		(data->type!=RS5C_R2025SD&&(control&RS5C_CTRL2_XSTP))
	)return ENODATA;
	if(
		!rs5c372_valid_bcd(data->regs[RS5C372_REG_SECS]&0x7fU)||
		!rs5c372_valid_bcd(data->regs[RS5C372_REG_MINS]&0x7fU)||
		!rs5c372_valid_bcd(data->regs[RS5C372_REG_HOURS]&0x3fU)||
		!rs5c372_valid_bcd(data->regs[RS5C372_REG_DAY]&0x3fU)||
		!rs5c372_valid_bcd(data->regs[RS5C372_REG_MONTH]&0x1fU)||
		!rs5c372_valid_bcd(data->regs[RS5C372_REG_YEAR])
	)return ENODATA;
	calendar->second=rs5c372_bin(data->regs[RS5C372_REG_SECS]&0x7fU);
	calendar->minute=rs5c372_bin(data->regs[RS5C372_REG_MINS]&0x7fU);
	calendar->hour=rs5c372_reg2hour(data,data->regs[RS5C372_REG_HOURS]);
	calendar->wday=rs5c372_bin(data->regs[RS5C372_REG_WDAY]&0x07U);
	calendar->day=rs5c372_bin(data->regs[RS5C372_REG_DAY]&0x3fU);
	calendar->month=rs5c372_bin(data->regs[RS5C372_REG_MONTH]&0x1fU);
	calendar->year=2000U+rs5c372_bin(data->regs[RS5C372_REG_YEAR]);
	if(calendar->wday>6)return ENODATA;
	return rs5c372_calendar_to_time(calendar,(time_t[1]){0});
}

static int rs5c372_read_time(device*dev,timespec*time){
	rs5c372*data=dev?dev->data:NULL;
	rs5c372_calendar calendar;
	int r;
	if(!data||!time)return EINVAL;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	r=rs5c372_read_calendar_locked(data,&calendar);
	if(!r)r=rs5c372_calendar_to_time(&calendar,&time->tv_sec);
	mutex_unlock(&data->op_lock);
	if(!r)time->tv_nsec=0;
	return r;
}

static int rs5c372_set_time(device*dev,const timespec*time){
	rs5c372*data=dev?dev->data:NULL;
	rs5c372_calendar calendar;
	uint8_t regs[7];
	int r;
	if(!data||!time||time->tv_nsec<0||time->tv_nsec>=1000000000L)return EINVAL;
	if((r=rs5c372_time_to_calendar(time->tv_sec,&calendar))!=0)return r;
	if(calendar.year<2000||calendar.year>2099)return ERANGE;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	regs[0]=rs5c372_bcd(calendar.second),regs[1]=rs5c372_bcd(calendar.minute);
	regs[2]=rs5c372_hour2reg(data,calendar.hour),regs[3]=rs5c372_bcd(calendar.wday);
	regs[4]=rs5c372_bcd(calendar.day),regs[5]=rs5c372_bcd(calendar.month);
	regs[6]=rs5c372_bcd(calendar.year-2000U);
	r=rs5c372_write_block(data,RS5C372_REG_SECS,regs,sizeof(regs));
	if(!r){
		uint8_t control=data->regs[RS5C_REG_CTRL2];
		if(data->type==RS5C_R2025SD)control|=RS5C_CTRL2_XSTP;
		else control&=(uint8_t)~RS5C_CTRL2_XSTP;
		r=i2c_smbus_write_byte_data(data->client,RS5C_ADDR(RS5C_REG_CTRL2),control);
	}
	mutex_unlock(&data->op_lock);
	return r;
}

static int rs5c372_alarm_enable(device*dev,bool enable){
	rs5c372*data=dev?dev->data:NULL;
	uint8_t value;
	int r;
	if(!data)return EINVAL;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	r=rs5c372_read_regs(data);
	if(!r){
		value=enable?data->regs[RS5C_REG_CTRL1]|RS5C_CTRL1_AALE:data->regs[RS5C_REG_CTRL1]&~RS5C_CTRL1_AALE;
		r=i2c_smbus_write_byte_data(data->client,RS5C_ADDR(RS5C_REG_CTRL1),value);
		if(!r)data->regs[RS5C_REG_CTRL1]=value;
	}
	mutex_unlock(&data->op_lock);
	return r;
}

static int rs5c372_read_alarm(device*dev,rtc_alarm*alarm){
	rs5c372*data=dev?dev->data:NULL;
	rs5c372_calendar calendar;
	time_t now,candidate;
	int r;
	if(!data||!alarm)return EINVAL;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	r=rs5c372_read_calendar_locked(data,&calendar);
	if(!r)r=rs5c372_calendar_to_time(&calendar,&now);
	if(!r){
		calendar.minute=rs5c372_bin(data->regs[RS5C_REG_ALARM_A_MIN]&0x7fU);
		calendar.hour=rs5c372_reg2hour(data,data->regs[RS5C_REG_ALARM_A_HOURS]);
		calendar.second=0;
		if((r=rs5c372_calendar_to_time(&calendar,&candidate))==0&&candidate<=now){
			calendar.day++;
			if(calendar.day>rs5c372_month_days(calendar.year,calendar.month))
				calendar.day=1,calendar.month++;
			if(calendar.month>12)calendar.month=1,calendar.year++;
			r=rs5c372_calendar_to_time(&calendar,&candidate);
		}
	}
	if(!r){
		alarm->time=(timespec){.tv_sec=candidate};
		alarm->enabled=!!(data->regs[RS5C_REG_CTRL1]&RS5C_CTRL1_AALE);
		alarm->pending=!!(data->regs[RS5C_REG_CTRL2]&RS5C_CTRL2_AAFG);
	}
	mutex_unlock(&data->op_lock);
	return r;
}

static int rs5c372_set_alarm(device*dev,const rtc_alarm*alarm){
	rs5c372*data=dev?dev->data:NULL;
	rs5c372_calendar calendar;
	uint8_t regs[3],control;
	int r;
	if(!data||!alarm)return EINVAL;
	if((r=rs5c372_time_to_calendar(alarm->time.tv_sec,&calendar))!=0)return r;
	if((r=mutex_lock(&data->op_lock))!=0)return r;
	regs[0]=rs5c372_bcd(calendar.minute),regs[1]=rs5c372_hour2reg(data,calendar.hour),regs[2]=0x7fU;
	r=rs5c372_write_block(data,RS5C_REG_ALARM_A_MIN,regs,sizeof(regs));
	if(!r){
		control=alarm->enabled?data->regs[RS5C_REG_CTRL1]|RS5C_CTRL1_AALE:data->regs[RS5C_REG_CTRL1]&~RS5C_CTRL1_AALE;
		r=i2c_smbus_write_byte_data(data->client,RS5C_ADDR(RS5C_REG_CTRL1),control);
		if(!r)data->regs[RS5C_REG_CTRL1]=control;
	}
	mutex_unlock(&data->op_lock);
	return r;
}

static int rs5c372_init_device(rs5c372*data){
	uint8_t control1,control2;
	bool stopped;
	int r;
	if((r=rs5c372_read_regs(data))!=0)return r;
	control1=data->regs[RS5C_REG_CTRL1],control2=data->regs[RS5C_REG_CTRL2];
	switch(data->type){
		case RS5C_RS5C372A:case RS5C_RS5C372B:
			data->time24=!!(control2&RS5C372_CTRL2_24);
			stopped=!!(control2&RS5C_CTRL2_XSTP);
			break;
		case RS5C_R2025SD:
			data->time24=!!(control1&RV5C387_CTRL1_24);
			stopped=!(control2&RS5C_CTRL2_XSTP);
			break;
		default:
			data->time24=!!(control1&RV5C387_CTRL1_24);
			stopped=!!(control2&RS5C_CTRL2_XSTP);
			break;
	}
	if(stopped)switch(data->type){
		case RS5C_RS5C372A:case RS5C_RS5C372B:
			control2|=RS5C372_CTRL2_24,data->time24=true;
			break;
		default:
			control1|=RV5C387_CTRL1_24,data->time24=true;
			break;
	}
	if(control1!=data->regs[RS5C_REG_CTRL1])
		if((r=i2c_smbus_write_byte_data(data->client,RS5C_ADDR(RS5C_REG_CTRL1),control1))!=0)return r;
	if(control2!=data->regs[RS5C_REG_CTRL2])
		if((r=i2c_smbus_write_byte_data(data->client,RS5C_ADDR(RS5C_REG_CTRL2),control2))!=0)return r;
	data->regs[RS5C_REG_CTRL1]=control1,data->regs[RS5C_REG_CTRL2]=control2;
	return 0;
}

int rs5c372_probe(i2c_client*client,const i2c_device_id*id){
	rs5c372*data;
	uintptr_t match_data;
	int r;
	if(!client||client->data||!client->adapter)return EINVAL;
	if(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C))return ENOTSUP;
	match_data=client->of_match?(uintptr_t)client->of_match->data:id?id->driver_data:0;
	if(match_data>RS5C_RV5C387A)return ENODEV;
	if(!(data=zalloc(sizeof(*data))))return ENOMEM;
	data->client=client,data->type=(rs5c372_type)match_data;
	mutex_init(&data->op_lock,"rs5c372-ops");
	strlcpy(data->rtc_dev.id,"rs5c372-rtc",sizeof(data->rtc_dev.id));
	data->rtc_dev.data=data,data->rtc_dev.status=DEVICE_STARTED;
	if((r=mutex_lock(&data->op_lock))!=0)goto fail;
	r=rs5c372_init_device(data);
	mutex_unlock(&data->op_lock);
	if(r)goto fail;
	data->rtc_ops=(rtc_ops){
		.read_time=rs5c372_read_time,
		.set_time=rs5c372_set_time,
		.read_alarm=rs5c372_read_alarm,
		.set_alarm=rs5c372_set_alarm,
		.alarm_enable=rs5c372_alarm_enable,
		.alarm_granularity_sec=60,
		.alarm_range_min_sec=946684800LL,
		.alarm_range_max_sec=4102444799LL,
		.alarm_horizon_sec=RTC_ALARM_HORIZON_DAILY,
	};
	client->data=data;
	r=rtc_register_ops(&data->rtc_dev,&data->rtc_ops);
	if(r&&r!=EEXIST)goto fail_data;
	data->rtc_registered=!r;
	log_info("RS5C372 RTC registered for %s",client->name);
	return 0;
fail_data:
	client->data=NULL;
fail:
	free(data);
	return r;
}

int rs5c372_remove(i2c_client*client){
	rs5c372*data=client?client->data:NULL;
	if(!data)return 0;
	if(data->rtc_registered)(void)rtc_unregister(&data->rtc_dev);
	client->data=NULL;
	free(data);
	return 0;
}
