/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Dallas DS13xx and register-compatible RTCs, adapted from Linux. */

#define TAG "rtc-ds1307"
#include"ds1307-internal.h"

static bool ds_leap(unsigned year){
	return year%4U==0&&(year%100U!=0||year%400U==0);
}

unsigned ds_month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1||month>12)return 0;
	return month==2&&ds_leap(year)?29:days[month-1];
}

int ds_calendar_to_time(const ds_calendar*calendar,time_t*out){
	uint64_t days=0,seconds;
	if(
		!calendar||!out||calendar->year<1970||calendar->month<1||
		calendar->month>12||calendar->day<1||
		calendar->day>ds_month_days(calendar->year,calendar->month)||
		calendar->hour>23||calendar->minute>59||calendar->second>59
	)
		return EINVAL;
	for(unsigned year=1970;year<calendar->year;year++)days+=ds_leap(year)?366:365;
	for(unsigned month=1;month<calendar->month;month++)
		days+=ds_month_days(calendar->year,month);
	days+=calendar->day-1U;
	seconds=days*86400U+calendar->hour*3600U+
		calendar->minute*60U+calendar->second;
	if(seconds>(uint64_t)INT64_MAX)return ERANGE;
	*out=(time_t)seconds;
	return 0;
}

int ds_time_to_calendar(time_t value,ds_calendar*calendar){
	uint64_t seconds,days;
	unsigned year=1970,month=1,year_days,month_days;
	if(!calendar||value<0)return EINVAL;
	seconds=(uint64_t)value,days=seconds/86400U;
	calendar->wday=(unsigned)((days+4U)%7U);
	while(days>=(year_days=ds_leap(year)?366U:365U))days-=year_days,year++;
	while(days>=(month_days=ds_month_days(year,month)))days-=month_days,month++;
	calendar->year=year,calendar->month=month,calendar->day=(unsigned)days+1U;
	seconds%=86400U;
	calendar->hour=(unsigned)(seconds/3600U),seconds%=3600U;
	calendar->minute=(unsigned)(seconds/60U),calendar->second=(unsigned)(seconds%60U);
	return 0;
}

uint8_t ds_bcd(unsigned value){
	return (uint8_t)(((value/10U)<<4)|(value%10U));
}

unsigned ds_bin(uint8_t value){
	return (value>>4)*10U+(value&0x0fU);
}

static bool ds_valid_bcd(uint8_t value){
	return (value&0x0fU)<=9U&&((value>>4)&0x0fU)<=9U;
}

int ds_read_block(ds1307*ds,uint8_t reg,void*buffer,size_t length){
	uint8_t command=reg;
	int done=0,r;
	i2c_msg messages[2];
	if(unlikely(!ds||!ds->client||!buffer||!length||length>UINT16_MAX))
		return EINVAL;
	messages[0]=(i2c_msg){
		.addr=ds->client->addr,
		.flags=ds->client->flags&I2C_M_TEN,
		.len=1,
		.buf=&command,
	};
	messages[1]=(i2c_msg){
		.addr=ds->client->addr,
		.flags=(ds->client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=(uint16_t)length,
		.buf=buffer,
	};
	r=i2c_transfer(ds->client->adapter,messages,ARRAY_SIZE(messages),&done);
	return r?:done==2?0:EIO;
}

int ds_write_block(ds1307*ds,uint8_t reg,const void*buffer,size_t length){
	uint8_t payload[66];
	int done=0,r;
	i2c_msg message;
	if(unlikely(!ds||!ds->client||!buffer||!length||length>sizeof(payload)-1U))
		return EINVAL;
	payload[0]=reg,memcpy(payload+1,buffer,length);
	message=(i2c_msg){
		.addr=ds->client->addr,
		.flags=ds->client->flags&I2C_M_TEN,
		.len=(uint16_t)(length+1U),
		.buf=payload,
	};
	r=i2c_transfer(ds->client->adapter,&message,1,&done);
	return r?:done==1?0:EIO;
}

int ds_read_byte(ds1307*ds,uint8_t reg,uint8_t*value){
	if(unlikely(!ds||!ds->client||!value))return EINVAL;
	return i2c_smbus_read_byte_data(ds->client,reg,value);
}

int ds_write_byte(ds1307*ds,uint8_t reg,uint8_t value){
	if(unlikely(!ds||!ds->client))return ENODEV;
	return i2c_smbus_write_byte_data(ds->client,reg,value);
}

int ds_update_bits_locked(ds1307*ds,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t old,new_value;
	int r;
	if((r=ds_read_byte(ds,reg,&old))!=0)return r;
	new_value=(old&~mask)|(value&mask);
	if(new_value==old)return 0;
	return ds_write_byte(ds,reg,new_value);
}

int ds_read_calendar_locked(ds1307*ds,ds_calendar*calendar){
	uint8_t regs[7],flag,hour;
	unsigned year;
	int r;
	if(unlikely(!ds||!calendar||!ds->client))return ENODEV;
	if(ds->type==RX8130){
		if((r=ds_read_byte(ds,RX8130_REG_FLAG,&flag))!=0)return r;
		if(flag&RX8130_BIT_VLF)return ENODATA;
	}
	if((r=ds_read_block(ds,ds->desc->offset,regs,sizeof(regs)))!=0)return r;
	switch(ds->type){
		case DS_1307:case M41T0:case M41T00:case M41T11:
			if(regs[DS_REG_SECS]&DS_BIT_CH)return ENODATA;
			break;
		case DS_1308:case DS_1338:
			if(regs[DS_REG_SECS]&DS_BIT_CH)return ENODATA;
			if((r=ds_read_byte(ds,DS_REG_CONTROL,&flag))!=0)return r;
			if(flag&DS1338_BIT_OSF)return ENODATA;
			break;
		case DS_1340:
			if(regs[DS_REG_SECS]&DS1340_BIT_NEOSC)return ENODATA;
			if((r=ds_read_byte(ds,DS1340_REG_FLAG,&flag))!=0)return r;
			if(flag&DS1340_BIT_OSF)return ENODATA;
			break;
		case DS_1341:
			if((r=ds_read_byte(ds,DS1337_REG_STATUS,&flag))!=0)return r;
			if(flag&DS1337_BIT_OSF)return ENODATA;
			break;
		case DS_1388:
			if((r=ds_read_byte(ds,DS1388_REG_FLAG,&flag))!=0)return r;
			if(flag&DS1388_BIT_OSF)return ENODATA;
			break;
		case MCP794XX:
			if(!(regs[DS_REG_SECS]&MCP_BIT_ST)||!(regs[DS_REG_WDAY]&MCP_BIT_OSCRUN))return ENODATA;
			break;
		default:break;
	}
	if(ds->type==M41T0&&(regs[DS_REG_MIN]&M41T0_BIT_OF))return ENODATA;
	if(
		!ds_valid_bcd(regs[DS_REG_SECS]&0x7fU)||
		!ds_valid_bcd(regs[DS_REG_MIN]&0x7fU)||
		!ds_valid_bcd(regs[DS_REG_MDAY]&0x3fU)||
		!ds_valid_bcd(regs[DS_REG_MONTH]&0x1fU)||
		!ds_valid_bcd(regs[DS_REG_YEAR])
	)return ENODATA;
	hour=regs[DS_REG_HOUR];
	if(ds->type!=DS_1340&&ds->type!=M41T0&&ds->type!=M41T00&&ds->type!=M41T11&&ds->type!=RX8025&&(hour&DS_BIT_12HR)){
		if(!ds_valid_bcd(hour&0x1fU))return ENODATA;
		calendar->hour=ds_bin(hour&0x1fU);
		if(calendar->hour<1||calendar->hour>12)return ENODATA;
		if(calendar->hour==12)calendar->hour=0;
		if(hour&DS_BIT_PM)calendar->hour+=12;
	}else{
		if(!ds_valid_bcd(hour&0x3fU))return ENODATA;
		calendar->hour=ds_bin(hour&0x3fU);
	}
	calendar->second=ds_bin(regs[DS_REG_SECS]&0x7fU);
	calendar->minute=ds_bin(regs[DS_REG_MIN]&0x7fU);
	calendar->day=ds_bin(regs[DS_REG_MDAY]&0x3fU);
	calendar->month=ds_bin(regs[DS_REG_MONTH]&0x1fU);
	year=2000U+ds_bin(regs[DS_REG_YEAR]);
	if(ds->desc->century_bit&&(regs[ds->desc->century_reg]&ds->desc->century_bit))year+=100U;
	calendar->year=year;
	if(ds->type==RX8130){
		uint8_t bits=regs[DS_REG_WDAY]&0x7fU;
		if(!bits)return ENODATA;
		for(calendar->wday=0;calendar->wday<7;calendar->wday++)
			if(bits&BIT(calendar->wday))break;
	}else{
		if(!ds_valid_bcd(regs[DS_REG_WDAY]&0x07U))return ENODATA;
		calendar->wday=ds_bin(regs[DS_REG_WDAY]&0x07U);
		if(calendar->wday<1||calendar->wday>7)return ENODATA;
		calendar->wday--;
	}
	return ds_calendar_to_time(calendar,(time_t[1]){0})==0?0:ENODATA;
}

int ds_rtc_read_time(device*dev,timespec*time){
	ds1307*ds=dev?dev->data:NULL;
	ds_calendar calendar;
	int r;
	if(unlikely(!ds||!time))return EINVAL;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_read_calendar_locked(ds,&calendar);
	if(!r)r=ds_calendar_to_time(&calendar,&time->tv_sec);
	mutex_unlock(&ds->op_lock);
	if(!r)time->tv_nsec=0;
	return r;
}

static int ds_clear_fault_locked(ds1307*ds){
	int r=0;
	switch(ds->type){
		case DS_1308:case DS_1338:
			r=ds_update_bits_locked(ds,DS_REG_CONTROL,DS1338_BIT_OSF,0);break;
		case DS_1340:
			r=ds_update_bits_locked(ds,DS1340_REG_FLAG,DS1340_BIT_OSF,0);break;
		case DS_1341:
			r=ds_update_bits_locked(ds,DS1337_REG_STATUS,DS1337_BIT_OSF,0);break;
		case DS_1388:
			r=ds_update_bits_locked(ds,DS1388_REG_FLAG,DS1388_BIT_OSF,0);break;
		default:break;
	}
	return r;
}

int ds_rtc_set_time(device*dev,const timespec*time){
	ds1307*ds=dev?dev->data:NULL;
	ds_calendar calendar;
	uint8_t regs[7];
	unsigned year;
	int r;
	if(unlikely(!ds||!time||time->tv_nsec<0||time->tv_nsec>=1000000000L))
		return EINVAL;
	CHKRET(ds_time_to_calendar(time->tv_sec,&calendar));
	if(calendar.year<2000||calendar.year>(ds->desc->century_bit?2199U:2099U))
		return ERANGE;
	memzero(regs,sizeof(regs));
	regs[DS_REG_SECS]=ds_bcd(calendar.second);
	regs[DS_REG_MIN]=ds_bcd(calendar.minute);
	regs[DS_REG_HOUR]=ds_bcd(calendar.hour);
	regs[DS_REG_WDAY]=ds->type==RX8130?(uint8_t)BIT(calendar.wday):
		ds_bcd(calendar.wday+1U);
	regs[DS_REG_MDAY]=ds_bcd(calendar.day);
	regs[DS_REG_MONTH]=ds_bcd(calendar.month);
	year=calendar.year-2000U;
	regs[DS_REG_YEAR]=ds_bcd(year%100U);
	if(ds->desc->century_enable)
		regs[ds->desc->century_reg]|=ds->desc->century_enable;
	if(year>=100U&&ds->desc->century_bit)
		regs[ds->desc->century_reg]|=ds->desc->century_bit;
	if(ds->type==MCP794XX){
		regs[DS_REG_SECS]|=MCP_BIT_ST;
		regs[DS_REG_WDAY]|=MCP_BIT_VBATEN;
	}
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	if((r=ds_clear_fault_locked(ds))==0)
		r=ds_write_block(ds,ds->desc->offset,regs,sizeof(regs));
	if(!r&&ds->type==RX8130)
		r=ds_update_bits_locked(ds,RX8130_REG_FLAG,RX8130_BIT_VLF,0);
	mutex_unlock(&ds->op_lock);
	return r;
}
