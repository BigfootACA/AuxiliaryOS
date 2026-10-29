/* SPDX-License-Identifier: GPL-2.0-only */
#include"qcom-lpg.h"

static mutex lpg_lut_lock=mutex_initiator("lpg-lut");
static lpg_channel*lpg_lut_users;

int lpg_pattern_clear(lpg_channel*channel){
	lpg_channel**at;
	int r=0;
	mutex_lock_uninterruptible(&lpg_lut_lock);
	if(!channel->lut_count)goto out;
	if((r=lpg_write_byte(channel->lpg,channel->base+0x46,LPG_BUFFER_TRISTATE))!=0)goto out;
	for(at=&lpg_lut_users;*at&&*at!=channel;at=&(*at)->lut_next);
	if(*at)*at=channel->lut_next;
	channel->lut_next=NULL;
	channel->lut_count=0;
	channel->enabled=false;
out:
	mutex_unlock(&lpg_lut_lock);
	return r;
}

int lpg_pwm_pattern(
	pwm_chip*chip,pwm_device*pwm,const pwm_state*state,
	const pwm_pattern_entry*pattern,unsigned count,unsigned flags
){
	qcom_lpg*lpg=chip->dev->data;
	lpg_channel*channel=&lpg->channels[pwm->hwpwm];
	unsigned tick=pattern[1].duration_ms,lo_pause,hi_pause,start;
	uint64_t used=0,mask;
	int r;
	if(!lpg->desc->lut_base||lpg->desc->lut_size>64||count>lpg->desc->lut_size)return ENOTSUP;
	if(channel->subtype!=LPG_SUBTYPE_LPG&&channel->subtype!=LPG_SUBTYPE_LPG_LITE)return ENOTSUP;
	if(!tick||tick>=512||state->period_ns>384000000000ULL)return ERANGE;
	for(unsigned i=1;i+1<count;i++)if(pattern[i].duration_ms!=tick)return EINVAL;
	lo_pause=(pattern[0].duration_ms+tick-1)/tick;
	hi_pause=(pattern[count-1].duration_ms+tick-1)/tick;
	if(!lo_pause||!hi_pause||lo_pause>255||hi_pause>255)return ERANGE;
	mutex_lock_uninterruptible(&lpg->lock);
	if((r=lpg_pattern_clear(channel))!=0)goto unlock;
	mutex_lock_uninterruptible(&lpg_lut_lock);
	for(lpg_channel*c=lpg_lut_users;c;c=c->lut_next){
		if(c->lpg->spmi.controller!=lpg->spmi.controller||c->lpg->spmi.sid!=lpg->spmi.sid||
			c->lpg->desc->lut_base!=lpg->desc->lut_base)continue;
		used|=(UINT64_MAX>>(64-c->lut_count))<<c->lut_lo;
	}
	mask=UINT64_MAX>>(64-count);
	for(start=lpg->lut_first;start+count<=lpg->lut_first+lpg->desc->lut_size;start++)
		if(!(used&(mask<<start)))break;
	if(start+count>lpg->lut_first+lpg->desc->lut_size){r=ENOSPC;goto out;}
	if((r=lpg_calculate_period(channel,state->period_ns))!=0)goto out;
	channel->lut_lo=start;channel->lut_count=count;
	channel->lut_next=lpg_lut_users;lpg_lut_users=channel;
	channel->enabled=false;
	if((r=lpg_apply_channel(channel))!=0)goto out;
	if(!(flags&PWM_PATTERN_NO_TABLE))
		for(unsigned i=0;i<count;i++){
			unsigned value;
			uint8_t raw[2];
			if(flags&PWM_PATTERN_RAW){
				value=pattern[i].raw_value;
				if(value>511){r=ERANGE;goto out;}
			}else value=pattern[i].duty_cycle_ns*511/state->period_ns;
			raw[0]=value&255;raw[1]=value>>8;
			r=spmi_write(&lpg->spmi,lpg->desc->lut_base+0x40+2*(start+i),raw,sizeof(raw));
			if(r)goto out;
		}
	const struct{unsigned offset,value;}regs[]={
		{0x40,((flags&PWM_PATTERN_RAMP_UP)?BIT(4):0)|
			((flags&PWM_PATTERN_LOOP)?BIT(3):0)|
			((flags&PWM_PATTERN_REVERSE)?BIT(2):0)|
			((flags&PWM_PATTERN_PAUSE_HI)?BIT(1):0)|
			((flags&PWM_PATTERN_PAUSE_LO)?BIT(0):0)},
		{0x56,start+count-1},{0x57,start},{0x50,tick&255},{0x51,tick>>8},
		{0x52,hi_pause},{0x54,lo_pause},
	};
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++)
		if((r=lpg_write_byte(lpg,channel->base+regs[i].offset,regs[i].value))!=0)goto out;
	channel->enabled=true;
	if((r=lpg_apply_channel(channel))!=0)goto out;
	if((r=lpg_write_byte(lpg,channel->base+0x46,LPG_ENABLE_OUTPUT|LPG_BUFFER_TRISTATE|BIT(1)))!=0)goto out;
	r=lpg_write_byte(lpg,lpg->desc->lut_base+0xc8,BIT(lpg->single_channel.base?lpg->ramp_index:pwm->hwpwm));
out:
	mutex_unlock(&lpg_lut_lock);
	if(r)(void)lpg_pattern_clear(channel);
unlock:
	mutex_unlock(&lpg->lock);
	return r;
}
