// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm TSENS calibration point decoding and conversion helpers. */

#define TAG "qcom-tsens-v2"
#include"tsens.h"

static int tsens_read_cell_u32(device*dev,const char*name,uint32_t*value){
	int r;
	if((r=nvmem_cell_read_variable_le_u32(dev,name,value))!=0)return r;
	return 0;
}

static int tsens_read_blob(device*dev,const char*name,uint32_t*buffer,size_t bytes){
	nvmem_cell*cell;
	uint8_t*data;
	size_t length;
	int r=0;
	memzero(buffer,bytes);
	if(!(cell=nvmem_cell_get(dev,name)))return errno?:ENODEV;
	data=nvmem_cell_read(cell,&length);
	nvmem_cell_put(cell);
	if(!data)return errno?:EIO;
	if(!length)r=ERANGE;
	else if(length>bytes)length=bytes;
	if(!r)memcpy(buffer,data,length);
	free(data);
	return r;
}

static uint32_t tsens_legacy_read(
	const tsens_legacy_value*cell,unsigned length,
	const uint32_t*first,const uint32_t*second
){
	const uint32_t*data=cell->second?second:first;
	uint32_t value;
	if(cell->shift+length<=32U)value=data[cell->index]>>cell->shift;
	else{
		unsigned part=32U-cell->shift;
		value=(data[cell->index]>>cell->shift)|
			(data[cell->index+1U]<<part);
	}
	return value&(((uint32_t)BIT(length))-1U);
}

int tsens_calibrate_compute(
	qcom_tsens*tsens,const uint32_t*p1,const uint32_t*p2,unsigned mode
){
	bool two_point=mode==TSENS_CALIB_TWO_POINT||mode==TSENS_CALIB_TWO_POINT_NO_OFFSET;
	if(unlikely(!tsens||!p1||!p2))return EINVAL;
	for(unsigned i=0;i<tsens->sensor_count;i++){
		unsigned id=tsens->sensor_ids[i];
		int slope=TSENS_SLOPE_DEFAULT;
		if(two_point){
			int64_t numerator=((int64_t)p2[i]-(int64_t)p1[i])*TSENS_SLOPE_FACTOR;
			if(numerator<=0)return ERANGE;
			slope=(int)(numerator/(TSENS_CAL_DEGC_PT2-TSENS_CAL_DEGC_PT1));
			if(slope<=0)return ERANGE;
		}
		tsens->slope[id]=slope;
		tsens->offset[id]=(int)((int64_t)p1[i]*TSENS_SLOPE_FACTOR-
			TSENS_CAL_DEGC_PT1*slope);
	}
	return 0;
}

int tsens_calibrate_named(qcom_tsens*tsens,unsigned shift){
	uint32_t p1[TSENS_MAX_SENSORS],p2[TSENS_MAX_SENSORS];
	uint32_t mode,base1,base2;
	char name[24];
	int r;
	if(unlikely(!tsens||shift>8U))return EINVAL;
	if((r=tsens_read_cell_u32(tsens->dev,"mode",&mode))!=0)return r;
	if((r=tsens_read_cell_u32(tsens->dev,"base1",&base1))!=0)return r;
	if((r=tsens_read_cell_u32(tsens->dev,"base2",&base2))!=0)return r;
	for(unsigned i=0;i<tsens->sensor_count;i++){
		unsigned id=tsens->sensor_ids[i];
		snprintf(name,sizeof(name),"s%u_p1",id);
		if((r=tsens_read_cell_u32(tsens->dev,name,&p1[i]))!=0)return r;
		snprintf(name,sizeof(name),"s%u_p2",id);
		if((r=tsens_read_cell_u32(tsens->dev,name,&p2[i]))!=0)return r;
	}
	switch(mode){
	case TSENS_CALIB_ONE_POINT:
		for(unsigned i=0;i<tsens->sensor_count;i++)p1[i]+=base1<<shift;
		break;
	case TSENS_CALIB_TWO_POINT:
	case TSENS_CALIB_TWO_POINT_NO_OFFSET:
		for(unsigned i=0;i<tsens->sensor_count;i++)p2[i]=(p2[i]+base2)<<shift;
		/* fall through */
	case TSENS_CALIB_ONE_POINT_2:
	case TSENS_CALIB_ONE_POINT_2_NO_OFFSET:
		for(unsigned i=0;i<tsens->sensor_count;i++)p1[i]=(p1[i]+base1)<<shift;
		break;
	default:
		for(unsigned i=0;i<tsens->sensor_count;i++)p1[i]=500,p2[i]=780;
		break;
	}
	return tsens_calibrate_compute(tsens,p1,p2,mode);
}

int tsens_calibrate_legacy(qcom_tsens*tsens,const tsens_legacy_format*format){
	uint32_t p1[TSENS_MAX_SENSORS],p2[TSENS_MAX_SENSORS];
	uint32_t first[8],second[8],mode,invalid,base1,base2;
	int r;
	if(unlikely(!tsens||!format))return EINVAL;
	if((r=tsens_read_blob(tsens->dev,"calib",first,sizeof(first)))!=0)return r;
	if((r=tsens_read_blob(tsens->dev,"calib_sel",second,sizeof(second)))!=0)return r;
	mode=tsens_legacy_read(&format->mode,2,first,second);
	invalid=tsens_legacy_read(&format->invalid,1,first,second);
	if(invalid)mode=TSENS_CALIB_NONE;
	base1=tsens_legacy_read(&format->base[0],format->base_len,first,second);
	base2=tsens_legacy_read(&format->base[1],format->base_len,first,second);
	for(unsigned i=0;i<tsens->sensor_count;i++){
		p1[i]=tsens_legacy_read(&format->sp[i][0],format->sp_len,first,second);
		p2[i]=tsens_legacy_read(&format->sp[i][1],format->sp_len,first,second);
	}
	switch(mode){
	case TSENS_CALIB_ONE_POINT:
		for(unsigned i=0;i<tsens->sensor_count;i++)
			p1[i]+=base1<<format->base_shift;
		break;
	case TSENS_CALIB_TWO_POINT:
		for(unsigned i=0;i<tsens->sensor_count;i++)
			p2[i]=(p2[i]+base2)<<format->base_shift;
		/* fall through */
	case TSENS_CALIB_ONE_POINT_2:
		for(unsigned i=0;i<tsens->sensor_count;i++)
			p1[i]=(p1[i]+base1)<<format->base_shift;
		break;
	default:
		for(unsigned i=0;i<tsens->sensor_count;i++)p1[i]=500,p2[i]=780;
		break;
	}
	return tsens_calibrate_compute(tsens,p1,p2,mode);
}

int tsens_code_to_millidegrees(
	const qcom_tsens*tsens,unsigned sensor,uint32_t code,int*millidegrees
){
	int64_t numerator;
	int denominator;
	if(unlikely(!tsens||!millidegrees||sensor>=TSENS_MAX_SENSORS||
		!(tsens->sensor_mask&BIT(sensor))))return EINVAL;
	denominator=tsens->slope[sensor];
	if(denominator<=0)return ERANGE;
	numerator=(int64_t)code*TSENS_SLOPE_FACTOR-tsens->offset[sensor];
	if(numerator>0)numerator+=denominator/2;
	else if(numerator<0)numerator-=denominator/2;
	*millidegrees=(int)(numerator/denominator)*1000;
	return 0;
}

int tsens_millidegrees_to_code(
	const qcom_tsens*tsens,unsigned sensor,int millidegrees,uint32_t*code
){
	int64_t value;
	if(unlikely(!tsens||!code||sensor>=TSENS_MAX_SENSORS||
		!(tsens->sensor_mask&BIT(sensor))))return EINVAL;
	if(tsens->slope[sensor]<=0)return ERANGE;
	value=(int64_t)(millidegrees/1000)*tsens->slope[sensor]+tsens->offset[sensor];
	value/=TSENS_SLOPE_FACTOR;
	if(value<0)value=0;
	if(value>0x3ff)value=0x3ff;
	*code=(uint32_t)value;
	return 0;
}
