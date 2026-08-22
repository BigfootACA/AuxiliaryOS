/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Small PMBus transaction and conversion core. */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<kernel/sensors/pmbus.h>

static int pmbus_check(pmbus_device*pmbus){
	if(unlikely(!pmbus||!pmbus->client||!pmbus->client->adapter))return EINVAL;
	if(unlikely(!pmbus->client->registered))return ENODEV;
	return 0;
}

int pmbus_init(pmbus_device*pmbus,i2c_client*client){
	if(unlikely(!pmbus||!client||!client->adapter))return EINVAL;
	pmbus->client=client;
	pmbus->page=0xff;
	pmbus->page_valid=false;
	mutex_init(&pmbus->lock,"pmbus");
	return 0;
}

int pmbus_set_page(pmbus_device*pmbus,uint8_t page){
	int r;
	if((r=pmbus_check(pmbus))!=0)return r;
	if(pmbus->page_valid&&pmbus->page==page)return 0;
	if((r=i2c_smbus_write_byte_data(pmbus->client,PMBUS_PAGE,page))!=0)return r;
	pmbus->page=page;
	pmbus->page_valid=true;
	return 0;
}

int pmbus_read_byte(pmbus_device*pmbus,uint8_t command,uint8_t*value){
	int r;
	if(!value)return EINVAL;
	if((r=pmbus_check(pmbus))!=0)return r;
	return i2c_smbus_read_byte_data(pmbus->client,command,value);
}

int pmbus_write_byte(pmbus_device*pmbus,uint8_t command,uint8_t value){
	int r;
	if((r=pmbus_check(pmbus))!=0)return r;
	return i2c_smbus_write_byte_data(pmbus->client,command,value);
}

int pmbus_read_word(pmbus_device*pmbus,uint8_t command,uint16_t*value){
	int r;
	if(!value)return EINVAL;
	if((r=pmbus_check(pmbus))!=0)return r;
	return i2c_smbus_read_word_data(pmbus->client,command,value);
}

int pmbus_write_word(pmbus_device*pmbus,uint8_t command,uint16_t value){
	int r;
	if((r=pmbus_check(pmbus))!=0)return r;
	return i2c_smbus_write_word_data(pmbus->client,command,value);
}

int64_t pmbus_scale_decimal(int64_t value,int exponent){
	while(exponent>0){
		if(value>INT64_MAX/10)return INT64_MAX;
		if(value<INT64_MIN/10)return INT64_MIN;
		value*=10,exponent--;
	}
	while(exponent<0)value/=10,exponent++;
	return value;
}

int64_t pmbus_scale_binary(int64_t value,int exponent){
	uint64_t magnitude;
	uint64_t limit;
	bool negative=value<0;
	if(exponent<0){
		unsigned shift=(unsigned)-exponent;
		if(shift>=64)return 0;
		magnitude=negative?(uint64_t)(-(value+1))+1U:(uint64_t)value;
		magnitude>>=shift;
		if(negative&&magnitude==(uint64_t)INT64_MAX+1U)return INT64_MIN;
		return negative?-(int64_t)magnitude:(int64_t)magnitude;
	}
	if(exponent>=64)return value?negative?INT64_MIN:INT64_MAX:0;
	magnitude=negative?(uint64_t)(-(value+1))+1U:(uint64_t)value;
	limit=negative?((uint64_t)INT64_MAX+1U):(uint64_t)INT64_MAX;
	if(magnitude>(limit>>exponent))return negative?INT64_MIN:INT64_MAX;
	magnitude<<=(unsigned)exponent;
	if(negative&&magnitude==(uint64_t)INT64_MAX+1U)return INT64_MIN;
	return negative?-(int64_t)magnitude:(int64_t)magnitude;
}

int pmbus_linear11_to_micro(uint16_t raw,int64_t*value){
	int exponent=(int)(raw>>11);
	int mantissa=(int)(raw&0x7ffU);
	int64_t scaled;
	if(!value)return EINVAL;
	if(exponent&0x10)exponent|=~0x1f;
	if(mantissa&0x400)mantissa|=~0x7ff;
	scaled=(int64_t)mantissa*1000000;
	*value=pmbus_scale_binary(scaled,exponent);
	return 0;
}

int pmbus_linear16_to_micro(uint16_t raw,int exponent,int64_t*value){
	int64_t scaled;
	if(!value||exponent<-31||exponent>31)return EINVAL;
	scaled=(int64_t)(int16_t)raw*1000000;
	*value=pmbus_scale_binary(scaled,exponent);
	return 0;
}
