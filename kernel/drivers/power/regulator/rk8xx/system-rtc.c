#define TAG "rk8xx-system-rtc"
#include "rk8xx-private.h"

typedef struct rk8xx_irq_bank {
	uint16_t status;
	uint16_t mask;
} rk8xx_irq_bank;

static const rk8xx_irq_bank rk801_irq_banks[]={
	{0x1e,0x1f},
};
static const rk8xx_irq_bank rk805_irq_banks[]={
	{0x4c,0x4d},
};
static const rk8xx_irq_bank rk806_irq_banks[]={
	{0x77,0x78},
	{0x79,0x7a},
};
static const rk8xx_irq_bank rk808_irq_banks[]={
	{0x4c,0x4d},
	{0x4e,0x4f},
};
static const rk8xx_irq_bank rk816_irq_banks[]={
	{0x49,0x4a},
	{0x4c,0x4d},
	{0x4e,0x4f},
};
static const rk8xx_irq_bank rk817_irq_banks[]={
	{0xf8,0xf9},
	{0xfa,0xfb},
	{0xfc,0xfd},
};

static const rk8xx_pwrkey_irq rk801_pwrkey_irq={0x1e,0x1f,BIT(0),BIT(1)};
static const rk8xx_pwrkey_irq rk805_pwrkey_irq={0x4c,0x4d,BIT(7),BIT(0)};
static const rk8xx_pwrkey_irq rk806_pwrkey_irq={0x77,0x78,BIT(0),BIT(1)};
static const rk8xx_pwrkey_irq rk816_pwrkey_irq={0x49,0x4a,BIT(5),BIT(6)};
static const rk8xx_pwrkey_irq rk817_pwrkey_irq={0xf8,0xf9,BIT(0),BIT(1)};

const rk8xx_pwrkey_irq*rk8xx_get_pwrkey_irq(enum rk8xx_variant variant){
	switch(variant){
		case RK801:return &rk801_pwrkey_irq;
		case RK805:return &rk805_pwrkey_irq;
		case RK806:return &rk806_pwrkey_irq;
		case RK809:case RK817:return &rk817_pwrkey_irq;
		case RK816:return &rk816_pwrkey_irq;
		default:return NULL;
	}
}

static void rk8xx_get_irq_banks(enum rk8xx_variant variant,const rk8xx_irq_bank**banks,unsigned*count){
	switch(variant){
		case RK801:*banks=rk801_irq_banks,*count=ARRAY_SIZE(rk801_irq_banks);break;
		case RK805:*banks=rk805_irq_banks,*count=ARRAY_SIZE(rk805_irq_banks);break;
		case RK806:*banks=rk806_irq_banks,*count=ARRAY_SIZE(rk806_irq_banks);break;
		case RK808:*banks=rk808_irq_banks,*count=ARRAY_SIZE(rk808_irq_banks);break;
		case RK809:case RK817:
			*banks=rk817_irq_banks,*count=ARRAY_SIZE(rk817_irq_banks);break;
		case RK816:*banks=rk816_irq_banks,*count=ARRAY_SIZE(rk816_irq_banks);break;
		case RK818:*banks=rk808_irq_banks,*count=ARRAY_SIZE(rk808_irq_banks);break;
		default:*banks=NULL,*count=0;break;
	}
}

/*
 * Linux's regmap-irq setup starts with every source masked and acknowledges
 * stale masked status.  We currently consume the alarm source directly, so
 * mirror that initialization before selectively unmasking it.  In particular,
 * this prevents an unhandled power-key/charger source from holding the shared
 * parent GPIO IRQ asserted forever.
 */
static int rk8xx_init_irq_banks(rk8xx_data*data){
	const rk8xx_irq_bank*banks;
	unsigned count;
	int r;
	if(unlikely(!data))return EINVAL;
	rk8xx_get_irq_banks(data->variant,&banks,&count);
	if(!banks||!count)return EINVAL;
	for(unsigned i=0;i<count;i++){
		r=rk8xx_write(data,banks[i].mask,0xff);
		if(r)return r;
		r=rk8xx_write(data,banks[i].status,0xff);
		if(r)return r;
	}
	return 0;
}

typedef struct rk8xx_reg_patch {
	uint16_t reg;
	uint8_t mask;
	uint8_t value;
} rk8xx_reg_patch;

static const rk8xx_reg_patch rk801_pre_init[]={
	{0x1a,0x03,0x00}, /* sleep pin: no function */
	{0x17,0x30,0x20}, /* restart register and RESETB */
	{0x20,BIT(1),0x00},
	{0x06,BIT(6),BIT(6)},
	{0x33,0xff,0x54},
	{0x21,0xff,0x18},
};
static const rk8xx_reg_patch rk805_pre_init[]={
	{0x2e,0xc0,0x03},
	{0x32,0xc0,0x03},
	{0x36,0x18,0x03},
	{0x37,0x18,0x03},
	{0x37,0x07,0x07},
	{0x22,0x0c,0x0c},
};
static const rk8xx_reg_patch rk806_pre_init[]={
	{0x7b,BIT(1),0x00},
	{0x72,BIT(1),BIT(1)},
	{0x61,BIT(1),BIT(1)},
};
static const rk8xx_reg_patch rk808_pre_init[]={
	{0x36,0x07,0x02},
	{0x37,0x07,0x03},
	{0x3a,0x07,0x01},
	{0x2e,0x18,0x03},
	{0x32,0x18,0x03},
	{0x28,0x0f,0x00},
	{0x21,0xff,0x17},
};
static const rk8xx_reg_patch rk816_pre_init[]={
	{0x2e,0xc0,0x80},
	{0x32,0xc0,0x80},
	{0x37,0x07,0x04},
	{0x22,0x0c,0x08},
	{0x21,0x17,0x02},
};
/* RK817 codec register initialization is intentionally excluded. */
static const rk8xx_reg_patch rk817_pre_init[]={
	{0x0d,BIT(0),BIT(0)},
	{0xfe,BIT(1),0x00},
	{0xf2,0x70,0x20},
};
static const rk8xx_reg_patch rk818_pre_init[]={
	{0x32,0x18,0x04},
	{0x37,0x07,0x04},
	{0x3a,0x07,0x01},
	{0xa1,0x0f,0x07},
	{0xa1,0x70,0x70},
	{0x52,BIT(1),BIT(1)},
	{0x52,BIT(0),BIT(0)},
	{0x21,0xff,0x17},
};

static void rk8xx_get_pre_init(enum rk8xx_variant variant,const rk8xx_reg_patch**patches,unsigned*count){
	switch(variant){
		case RK801:*patches=rk801_pre_init,*count=ARRAY_SIZE(rk801_pre_init);break;
		case RK805:*patches=rk805_pre_init,*count=ARRAY_SIZE(rk805_pre_init);break;
		case RK806:*patches=rk806_pre_init,*count=ARRAY_SIZE(rk806_pre_init);break;
		case RK808:*patches=rk808_pre_init,*count=ARRAY_SIZE(rk808_pre_init);break;
		case RK809:case RK817:
			*patches=rk817_pre_init,*count=ARRAY_SIZE(rk817_pre_init);break;
		case RK816:*patches=rk816_pre_init,*count=ARRAY_SIZE(rk816_pre_init);break;
		case RK818:*patches=rk818_pre_init,*count=ARRAY_SIZE(rk818_pre_init);break;
		default:*patches=NULL,*count=0;break;
	}
}

/* Mainline core initialization, excluding the explicitly skipped audio cell. */
int rk8xx_pre_init(rk8xx_data*data){
	const rk8xx_reg_patch*patches;
	unsigned count;
	uint32_t reset_mode;
	int r;
	if(unlikely(!data))return EINVAL;
	rk8xx_get_pre_init(data->variant,&patches,&count);
	if(!patches||!count)return EINVAL;
	for(unsigned i=0;i<count;i++){
		r=rk8xx_update_bits(data,patches[i].reg,patches[i].mask,patches[i].value);
		if(r)return r;
	}
	if(data->variant==RK806&&of_read_u32(&data->node,"rockchip,reset-mode",&reset_mode)==0){
		if(reset_mode>3)return EINVAL;
		r=rk8xx_update_bits(data,0x72,0xc0,(uint8_t)(reset_mode<<6));
		if(r)return r;
	}
	return rk8xx_init_irq_banks(data);
}

static int rk8xx_power_control(rk8xx_data*data,bool restart){
	uint16_t reg;
	uint8_t bit;
	if(unlikely(!data))return EINVAL;
	if(restart){
		if(data->variant!=RK809&&data->variant!=RK817)return ENOTSUP;
		reg=0xf4;
		bit=BIT(2);
	}else switch(data->variant){
		case RK801:reg=0x17;bit=BIT(0);break;
		case RK805:reg=0x4b;bit=BIT(0);break;
		case RK806:reg=0x72;bit=BIT(0);break;
		case RK808:reg=0x4b;bit=BIT(3);break;
		case RK809:case RK817:reg=0xf4;bit=BIT(0);break;
		case RK816:case RK818:reg=0x4b;bit=BIT(0);break;
		default:return ENOTSUP;
	}
	return rk8xx_update_bits(data,reg,bit,bit);
}

static void rk8xx_reboot_notify(kern_reboot_notify_data*notify){
	rk8xx_data*data=notify?notify->data:NULL;
	bool restart;
	int r;
	if(!data)return;
	switch(notify->mode){
		case REBOOT_POWER_OFF:restart=false;break;
		case REBOOT_REBOOT_COLD:case REBOOT_REBOOT_WARM:restart=true;break;
		default:return;
	}
	r=rk8xx_power_control(data,restart);
	if(r&&r!=ENOTSUP)
		dev_err(data->dev,"PMIC %s request failed: %s",restart?"restart":"power-off",strerror(r));
}

static bool rk8xx_is_system_controller(rk8xx_data*data){
	return data&&(of_count_u8(&data->node,"system-power-controller")>=0||
		of_count_u8(&data->node,"rockchip,system-power-controller")>=0);
}

int rk8xx_register_system_controller(rk8xx_data*data){
	int r;
	if(!rk8xx_is_system_controller(data))return 0;
	r=kern_reboot_notify_register(REBOOT_PRIO_ACTION,rk8xx_reboot_notify,data);
	if(r)return r;
	data->reboot_registered=true;
	return 0;
}

int rk8xx_unregister_system_controller(rk8xx_data*data){
	int r;
	if(!data||!data->reboot_registered)return 0;
	r=kern_reboot_notify_unregister(REBOOT_PRIO_ACTION,rk8xx_reboot_notify,data);
	if(r&&r!=ENOENT)return r;
	data->reboot_registered=false;
	return 0;
}

static bool rk8xx_rtc_leap(unsigned year){
	return year%4U==0&&(year%100U!=0||year%400U==0);
}

static unsigned rk8xx_rtc_month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1||month>12)return 0;
	return month==2&&rk8xx_rtc_leap(year)?29:days[month-1];
}

static int rk8xx_calendar_to_time(const rk8xx_calendar*calendar,time_t*out){
	uint64_t days=0,seconds;
	if(
		!calendar||!out||calendar->year<1970||calendar->month<1||
		calendar->month>12||calendar->day<1||
		calendar->day>rk8xx_rtc_month_days(calendar->year,calendar->month)||
		calendar->hour>23||calendar->minute>59||calendar->second>59
	)return EINVAL;
	for(unsigned year=1970;year<calendar->year;year++)
		days+=rk8xx_rtc_leap(year)?366:365;
	for(unsigned month=1;month<calendar->month;month++)
		days+=rk8xx_rtc_month_days(calendar->year,month);
	days+=calendar->day-1U;
	seconds=days*86400U+calendar->hour*3600U+
		calendar->minute*60U+calendar->second;
	if(seconds>(uint64_t)INT64_MAX)return ERANGE;
	*out=(time_t)seconds;
	return 0;
}

static int rk8xx_time_to_calendar(time_t value,rk8xx_calendar*calendar){
	uint64_t seconds,days;
	unsigned year=1970,month=1,year_days,month_days;
	if(!calendar||value<0)return EINVAL;
	seconds=(uint64_t)value;
	days=seconds/86400U;
	calendar->wday=(unsigned)((days+4U)%7U);
	while(days>=(year_days=rk8xx_rtc_leap(year)?366U:365U))
		days-=year_days,year++;
	while(days>=(month_days=rk8xx_rtc_month_days(year,month)))
		days-=month_days,month++;
	calendar->year=year;
	calendar->month=month;
	calendar->day=(unsigned)days+1U;
	seconds%=86400U;
	calendar->hour=(unsigned)(seconds/3600U);
	seconds%=3600U;
	calendar->minute=(unsigned)(seconds/60U);
	calendar->second=(unsigned)(seconds%60U);
	return 0;
}

static uint8_t rk8xx_bcd(unsigned value){
	return (uint8_t)(((value/10U)<<4)|(value%10U));
}

static unsigned rk8xx_bin(uint8_t value){
	return (value>>4)*10U+(value&0x0fU);
}

static bool rk8xx_valid_bcd(uint8_t value){
	return (value&0x0fU)<=9U&&((value>>4)&0x0fU)<=9U;
}

static int rk8xx_rtc_transitions(const rk8xx_calendar*calendar){
	return (int)calendar->year-2016+(calendar->month>11?1:0);
}

int rk8xx_raw_to_time(const rk8xx_calendar*raw,time_t*out){
	rk8xx_calendar calendar=*raw;
	time_t value;
	int transitions,r;
	if(calendar.month==11&&calendar.day==31){
		calendar.day=30;
		if((r=rk8xx_calendar_to_time(&calendar,&value))!=0)
			return r==EINVAL?ENODATA:r;
		value+=86400;
	}else if((r=rk8xx_calendar_to_time(&calendar,&value))!=0)
		return r==EINVAL?ENODATA:r;
	transitions=rk8xx_rtc_transitions(raw);
	if((transitions<0&&value<(time_t)(-transitions)*86400)||(transitions>0&&value>INT64_MAX-(time_t)transitions*86400))return ERANGE;
	*out=value+(time_t)transitions*86400;
	return 0;
}

int rk8xx_time_to_raw(time_t value,rk8xx_calendar*raw){
	rk8xx_calendar gregorian;
	time_t shifted;
	int extra,r;
	if((r=rk8xx_time_to_calendar(value,&gregorian))!=0)return r;
	extra=rk8xx_rtc_transitions(&gregorian);
	shifted=value-(time_t)extra*86400;
	if((r=rk8xx_time_to_calendar(shifted,raw))!=0)return r;
	if(rk8xx_rtc_transitions(raw)<extra){
		if(raw->month==11)raw->day++;
		else return rk8xx_time_to_calendar(value-(time_t)(extra-1)*86400,raw);
	}
	return 0;
}

int rk8xx_decode_calendar(const uint8_t*data,bool weekday,rk8xx_calendar*calendar){
	static const uint8_t masks[]={0x7f,0x7f,0x3f,0x3f,0x1f,0xff,0x07};
	unsigned count=weekday?7U:6U;
	for(unsigned i=0;i<count;i++)if(!rk8xx_valid_bcd(data[i]&masks[i]))
		return ENODATA;
	calendar->second=rk8xx_bin(data[0]&masks[0]);
	calendar->minute=rk8xx_bin(data[1]&masks[1]);
	calendar->hour=rk8xx_bin(data[2]&masks[2]);
	calendar->day=rk8xx_bin(data[3]&masks[3]);
	calendar->month=rk8xx_bin(data[4]&masks[4]);
	calendar->year=rk8xx_bin(data[5]&masks[5])+2000U;
	calendar->wday=weekday?rk8xx_bin(data[6]&masks[6]):0;
	if(calendar->wday>6)return ENODATA;
	return 0;
}

void rk8xx_encode_calendar(const rk8xx_calendar*calendar,uint8_t*data,bool weekday){
	data[0]=rk8xx_bcd(calendar->second);
	data[1]=rk8xx_bcd(calendar->minute);
	data[2]=rk8xx_bcd(calendar->hour);
	data[3]=rk8xx_bcd(calendar->day);
	data[4]=rk8xx_bcd(calendar->month);
	data[5]=rk8xx_bcd(calendar->year-2000U);
	if(weekday)data[6]=rk8xx_bcd(calendar->wday);
}

int rk8xx_rtc_read_time(device*dev,timespec*time){
	rk8xx_data*data=dev?dev->data:NULL;
	rk8xx_calendar calendar;
	uint8_t values[7];
	int r;
	if(unlikely(!data||!data->rtc_regs||!time))return EINVAL;
	r=rk8xx_update_bits(data,data->rtc_regs->control,BIT(6),BIT(6));
	if(r)return r;
	r=rk8xx_update_bits(data,data->rtc_regs->control,BIT(6),0);
	if(r)return r;
	r=rk8xx_bulk_read(data,data->rtc_regs->seconds,values,sizeof(values));
	if(r)return r;
	r=rk8xx_decode_calendar(values,true,&calendar);
	if(r)return r;
	r=rk8xx_raw_to_time(&calendar,&time->tv_sec);
	if(r)return r;
	time->tv_nsec=0;
	return 0;
}

int rk8xx_rtc_set_time(device*dev,const timespec*time){
	rk8xx_data*data=dev?dev->data:NULL;
	rk8xx_calendar calendar;
	uint8_t values[7];
	int r,restart;
	if(unlikely(!data||!data->rtc_regs||!time||time->tv_nsec<0||time->tv_nsec>=1000000000L))return EINVAL;
	if((r=rk8xx_time_to_raw(time->tv_sec,&calendar))!=0)return r;
	if(calendar.year<2000||calendar.year>=2100)return ERANGE;
	rk8xx_encode_calendar(&calendar,values,true);
	if((r=rk8xx_update_bits(data,data->rtc_regs->control,BIT(0),BIT(0)))!=0)
		return r;
	r=rk8xx_bulk_write(data,data->rtc_regs->seconds,values,sizeof(values));
	restart=rk8xx_update_bits(data,data->rtc_regs->control,BIT(0),0);
	return r?:restart;
}

int rk8xx_rtc_alarm_enable(device*dev,bool enable){
	rk8xx_data*data=dev?dev->data:NULL;
	if(unlikely(!data||!data->rtc_regs))return EINVAL;
	return rk8xx_update_bits(data,data->rtc_regs->interrupt,BIT(3),enable?BIT(3):0);
}
