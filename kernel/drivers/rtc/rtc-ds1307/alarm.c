#define TAG "rtc-ds1307"
#include"ds1307-internal.h"

static int ds_next_monthly(ds1307*ds,unsigned day,unsigned hour,unsigned minute,unsigned second,time_t*result){
	ds_calendar now,alarm;
	time_t now_time,candidate;
	int r;
	if((r=ds_read_calendar_locked(ds,&now))!=0||(r=ds_calendar_to_time(&now,&now_time))!=0)return r;
	alarm=now;
	alarm.day=day,alarm.hour=hour,alarm.minute=minute,alarm.second=second;
	for(unsigned i=0;i<25;i++){
		if(day<=ds_month_days(alarm.year,alarm.month)&&ds_calendar_to_time(&alarm,&candidate)==0&&candidate>now_time){
			*result=candidate;
			return 0;
		}
		if(++alarm.month>12)alarm.month=1,alarm.year++;
	}
	return ERANGE;
}

static int ds_next_yearly(ds1307*ds,unsigned month,unsigned day,unsigned hour,unsigned minute,unsigned second,time_t*result){
	ds_calendar now,alarm;
	time_t now_time,candidate;
	int r;
	if((r=ds_read_calendar_locked(ds,&now))!=0||(r=ds_calendar_to_time(&now,&now_time))!=0)return r;
	alarm=now,alarm.month=month,alarm.day=day;
	alarm.hour=hour,alarm.minute=minute,alarm.second=second;
	for(unsigned i=0;i<3;i++,alarm.year++)
		if(day<=ds_month_days(alarm.year,month)&&ds_calendar_to_time(&alarm,&candidate)==0&&candidate>now_time){
			*result=candidate;
			return 0;
		}
	return ERANGE;
}

static int ds_alarm_enable_locked(ds1307*ds,bool enable){
	switch(ds->desc->alarm){
		case DS_ALARM_1337:
			return ds_update_bits_locked(ds,DS1337_REG_CONTROL,DS1337_BIT_A1IE,enable?DS1337_BIT_A1IE:0);
		case DS_ALARM_MCP794XX:
			return ds_update_bits_locked(ds,MCP_REG_CONTROL,MCP_BIT_ALM0_EN,enable?MCP_BIT_ALM0_EN:0);
		case DS_ALARM_RX8130:
			return ds_update_bits_locked(ds,RX8130_REG_CONTROL0,RX8130_BIT_AIE,enable?RX8130_BIT_AIE:0);
		default:return ENOTSUP;
	}
}

int ds_alarm_enable(device*dev,bool enable){
	ds1307*ds=dev?dev->data:NULL;
	int r;
	if(unlikely(!ds))return EINVAL;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_alarm_enable_locked(ds,enable);
	mutex_unlock(&ds->op_lock);
	return r;
}

int ds_read_alarm(device*dev,rtc_alarm*alarm){
	ds1307*ds=dev?dev->data:NULL;
	uint8_t regs[10],control,status;
	unsigned month=0,day,hour,minute,second;
	time_t candidate;
	int r;
	if(unlikely(!ds||!alarm))return EINVAL;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	switch(ds->desc->alarm){
		case DS_ALARM_1337:
			r=ds_read_block(ds,DS1337_REG_ALARM1,regs,9);
			if(r)break;
			second=ds_bin(regs[0]&0x7fU),minute=ds_bin(regs[1]&0x7fU);
			hour=ds_bin(regs[2]&0x3fU),day=ds_bin(regs[3]&0x3fU);
			control=regs[7],status=regs[8];
			r=ds_next_monthly(ds,day,hour,minute,second,&candidate);
			alarm->enabled=!!(control&DS1337_BIT_A1IE);
			alarm->pending=!!(status&DS1337_BIT_A1F);
			break;
		case DS_ALARM_MCP794XX:
			r=ds_read_block(ds,MCP_REG_CONTROL,regs,10);
			if(r)break;
			second=ds_bin(regs[3]&0x7fU),minute=ds_bin(regs[4]&0x7fU);
			hour=ds_bin(regs[5]&0x3fU),day=ds_bin(regs[7]&0x3fU);
			month=ds_bin(regs[8]&0x1fU);
			r=ds_next_yearly(ds,month,day,hour,minute,second,&candidate);
			alarm->enabled=!!(regs[0]&MCP_BIT_ALM0_EN);
			alarm->pending=!!(regs[6]&MCP_BIT_ALM_IF);
			break;
		case DS_ALARM_RX8130:
			r=ds_read_block(ds,RX8130_REG_ALARM_MIN,regs,3);
			if(r||((r=ds_read_block(ds,RX8130_REG_EXTENSION,regs+3,3))!=0))break;
			minute=ds_bin(regs[0]&0x7fU),hour=ds_bin(regs[1]&0x3fU);
			day=ds_bin(regs[2]&0x3fU);
			r=ds_next_monthly(ds,day,hour,minute,0,&candidate);
			alarm->enabled=!!(regs[5]&RX8130_BIT_AIE);
			alarm->pending=!!(regs[4]&RX8130_BIT_AF);
			break;
		default:r=ENOTSUP;break;
	}
	mutex_unlock(&ds->op_lock);
	if(!r){
		alarm->time.tv_sec=candidate;
		alarm->time.tv_nsec=0;
	}
	return r;
}

int ds_set_alarm(device*dev,const rtc_alarm*alarm){
	ds1307*ds=dev?dev->data:NULL;
	ds_calendar calendar;
	uint8_t regs[10];
	int r;
	if(unlikely(!ds||!alarm||alarm->time.tv_nsec))return EINVAL;
	CHKRET(ds_time_to_calendar(alarm->time.tv_sec,&calendar));
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	switch(ds->desc->alarm){
		case DS_ALARM_1337:
			r=ds_read_block(ds,DS1337_REG_ALARM1,regs,9);
			if(r)break;
			regs[0]=ds_bcd(calendar.second),regs[1]=ds_bcd(calendar.minute);
			regs[2]=ds_bcd(calendar.hour),regs[3]=ds_bcd(calendar.day);
			regs[4]=regs[5]=regs[6]=0;
			regs[7]&=(uint8_t)~(DS1337_BIT_A1IE|DS1337_BIT_A2IE);
			regs[8]&=(uint8_t)~(DS1337_BIT_A1F|DS1337_BIT_A2F);
			r=ds_write_block(ds,DS1337_REG_ALARM1,regs,9);
			if(!r&&alarm->enabled)r=ds_alarm_enable_locked(ds,true);
			break;
		case DS_ALARM_MCP794XX:
		{
			ds_calendar now;
			time_t now_time;
			int64_t day_delta;
			r=ds_read_block(ds,MCP_REG_CONTROL,regs,10);
			if(r)break;
			if((r=ds_read_calendar_locked(ds,&now))!=0||(r=ds_calendar_to_time(&now,&now_time))!=0)break;
			day_delta=(int64_t)(alarm->time.tv_sec/86400)-
				(int64_t)(now_time/86400);
			regs[0]&=(uint8_t)~MCP_BIT_ALM0_EN;
			regs[3]=ds_bcd(calendar.second),regs[4]=ds_bcd(calendar.minute);
			regs[5]=ds_bcd(calendar.hour);
			day_delta=(day_delta%7+7)%7;
			regs[6]=(uint8_t)((now.wday+(unsigned)day_delta)%7U+1U)|
				MCP_ALARM_MATCH_ALL;
			regs[7]=ds_bcd(calendar.day),regs[8]=ds_bcd(calendar.month);
			r=ds_write_block(ds,MCP_REG_CONTROL,regs,10);
			if(!r&&alarm->enabled)r=ds_alarm_enable_locked(ds,true);
			break;
		}
		case DS_ALARM_RX8130:
			if(calendar.second){
				r=EINVAL;
				break;
			}
			r=ds_read_block(ds,RX8130_REG_EXTENSION,regs,3);
			if(r)break;
			regs[0]&=(uint8_t)~RX8130_BIT_WADA;
			regs[1]&=(uint8_t)~RX8130_BIT_AF;
			regs[2]&=(uint8_t)~RX8130_BIT_AIE;
			r=ds_write_block(ds,RX8130_REG_EXTENSION,regs,3);
			if(r)break;
			regs[0]=ds_bcd(calendar.minute),regs[1]=ds_bcd(calendar.hour);
			regs[2]=ds_bcd(calendar.day);
			r=ds_write_block(ds,RX8130_REG_ALARM_MIN,regs,3);
			if(!r&&alarm->enabled)r=ds_alarm_enable_locked(ds,true);
			break;
		default:r=ENOTSUP;break;
	}
	mutex_unlock(&ds->op_lock);
	return r;
}

static bool ds_irq_handler(unsigned irq,void*arg){
	ds1307*ds=arg;
	bool handled=false;
	uintn_t flags;
	if(!ds)return false;
	flags=spinlock_lock_irqsave(&ds->irq_lock);
	if(ds->irq_claimed&&!ds->irq_stopping&&irq==ds->irq){
		ds->irq_pending=true,irq_disable(irq);
		wait_queue_wake_all(&ds->irq_wait),handled=true;
	}
	spinlock_unlock_irqrestore(&ds->irq_lock,flags);
	return handled;
}

static int ds_process_alarm_locked(ds1307*ds,bool*alarm){
	uint8_t value;
	int r;
	*alarm=false;
	switch(ds->desc->alarm){
		case DS_ALARM_1337:
			if((r=ds_read_byte(ds,DS1337_REG_STATUS,&value))!=0)return r;
			if(!(value&DS1337_BIT_A1F))return 0;
			if((r=ds_write_byte(ds,DS1337_REG_STATUS,value&~DS1337_BIT_A1F))!=0)return r;
			if((r=ds_alarm_enable_locked(ds,false))!=0)return r;
			*alarm=true;return 0;
		case DS_ALARM_MCP794XX:
			if((r=ds_read_byte(ds,MCP_REG_ALARM0_CTRL,&value))!=0)return r;
			if(!(value&MCP_BIT_ALM_IF))return 0;
			if((r=ds_write_byte(ds,MCP_REG_ALARM0_CTRL,value&~MCP_BIT_ALM_IF))!=0)return r;
			if((r=ds_alarm_enable_locked(ds,false))!=0)return r;
			*alarm=true;return 0;
		case DS_ALARM_RX8130:
			if((r=ds_read_byte(ds,RX8130_REG_FLAG,&value))!=0)return r;
			if(!(value&RX8130_BIT_AF))return 0;
			if((r=ds_write_byte(ds,RX8130_REG_FLAG,value&~RX8130_BIT_AF))!=0)return r;
			if((r=ds_alarm_enable_locked(ds,false))!=0)return r;
			*alarm=true;return 0;
		default:return ENOTSUP;
	}
}

static int ds_irq_thread(void*arg){
	ds1307*ds=arg;
	for(;;){
		bool alarm=false;
		int r;
		uintn_t flags=spinlock_lock_irqsave(&ds->irq_lock);
		while(!ds->irq_stopping&&!ds->irq_pending){
			r=wait_queue_wait_guarded_irqsave(&ds->irq_wait,&ds->irq_lock,&flags);
			if(r){
				spinlock_unlock_irqrestore(&ds->irq_lock,flags);
				return r;
			}
		}
		if(ds->irq_stopping){
			spinlock_unlock_irqrestore(&ds->irq_lock,flags);break;
		}
		ds->irq_pending=false;
		spinlock_unlock_irqrestore(&ds->irq_lock,flags);
		r=mutex_lock(&ds->op_lock);
		if(!r){
			r=ds_process_alarm_locked(ds,&alarm);
			mutex_unlock(&ds->op_lock);
		}
		if(!r&&alarm)rtc_alarm_notify(&ds->rtc_dev);
		flags=spinlock_lock_irqsave(&ds->irq_lock);
		if(ds->irq_claimed&&!ds->irq_stopping)irq_enable(ds->irq);
		spinlock_unlock_irqrestore(&ds->irq_lock,flags);
	}
	return 0;
}

void ds_stop_irq(ds1307*ds){
	task*worker;
	bool claimed;
	uintn_t flags;
	if(!ds)return;
	flags=spinlock_lock_irqsave(&ds->irq_lock);
	claimed=ds->irq_claimed,ds->irq_claimed=false,ds->irq_stopping=true;
	worker=ds->irq_worker,wait_queue_wake_all(&ds->irq_wait);
	spinlock_unlock_irqrestore(&ds->irq_lock,flags);
	if(claimed)(void)irq_unregister_handler(ds->irq,ds_irq_handler,ds);
	if(worker)(void)task_join(worker,NULL);
	flags=spinlock_lock_irqsave(&ds->irq_lock);
	ds->irq_worker=NULL,ds->irq_pending=false;
	spinlock_unlock_irqrestore(&ds->irq_lock,flags);
}

int ds_start_irq(ds1307*ds){
	uintn_t flags;
	int r;
	ds->irq_worker=task_create_kernel_ex("ds1307-irq",ds_irq_thread,ds,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!ds->irq_worker))return errno?:ENOMEM;
	if((r=task_start(ds->irq_worker))!=0){
		task_free(ds->irq_worker);
		ds->irq_worker=NULL;
		return r;
	}
	flags=spinlock_lock_irqsave(&ds->irq_lock);
	ds->irq_stopping=false,ds->irq_claimed=true;
	spinlock_unlock_irqrestore(&ds->irq_lock,flags);
	if((r=irq_register(ds->irq,ds_irq_handler,ds,"rtc-ds1307"))!=0){
		ds_stop_irq(ds);
		return r;
	}
	return 0;
}
