/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-host.h"
#include<errno.h>
#include<kernel/task/task-api.h>

typedef struct qcom_dsi_rate_private{
	qcom_dsi*dsi;
	const display_refresh_mode*from;
	const display_refresh_mode*to;
	display_frame_state before;
	uint64_t transfer_sequence;
	int transfer_result;
	qcom_dsi_error_snapshot transfer_error;
	bool send_completed;
	bool recovering;
}qcom_dsi_rate_private;

static const display_refresh_mode*dsi_rate_mode(qcom_dsi*d,uint32_t rate){
	display_refresh_modes*modes;
	display_refresh_mode*found=NULL;
	if(!d||!rate)return NULL;
	modes=d->output.rate_modes;
	if(modes)for(size_t i=0;i<modes->count;i++)
			if(modes->modes[i].refresh_millihz==rate){
				found=malloc(sizeof(*found));
				if(found)*found=modes->modes[i];
				break;
			}
	return found;
}

static const display_refresh_mode*dsi_refresh_mode(const display_refresh_modes*modes,
	uint32_t rate){
	if(!modes||!rate)return NULL;
	for(size_t i=0;i<modes->count;i++)
		if(modes->modes[i].refresh_millihz==rate)return &modes->modes[i];
	return NULL;
}

static int dsi_rate_check(display_output*output,uint32_t current,uint32_t target){
	qcom_dsi*d=output?(qcom_dsi*)output->rate_private:NULL;
	const display_refresh_mode*from,*to;
	if(!d||!d->downstream_te_external||current==target)return ENOTSUP;
	from=dsi_rate_mode(d,current),to=dsi_rate_mode(d,target);
	bool valid=from&&to&&from->command.length&&to->command.length;
	free((void*)from),free((void*)to);
	return valid?0:ENOTSUP;
}

static int dsi_rate_prepare(display_output*output,display_rate_transaction*t){
	qcom_dsi*d=output?(qcom_dsi*)output->rate_private:NULL;
	qcom_dsi_rate_private*p;
	if(!d||!t)return EINVAL;
	if(!(p=calloc(1,sizeof(*p))))return ENOMEM;
	p->dsi=d;
	p->from=dsi_rate_mode(d,t->previous_rate_millihz);
	p->to=dsi_rate_mode(d,t->target_rate_millihz);
	if(!p->from||!p->to||!p->to->command.length){
		free((void*)p->from);free((void*)p->to);free(p);
		return ENOTSUP;
	}
	t->private=p;
	return 0;
}

static int dsi_rate_send(qcom_dsi_rate_private*p,const display_refresh_mode*mode,
	uint64_t deadline){
	const uint8_t*blob;
	size_t offset=0;
	int r;
	uint64_t saved_deadline;
	if(!p||!p->dsi||!mode||!mode->command.data)return EINVAL;
	p->send_completed=false;
	p->transfer_sequence=0;
	p->transfer_result=0;
	p->transfer_error=(qcom_dsi_error_snapshot){0};
	if(!deadline||display_frame_now_ns()>=deadline)return ETIMEDOUT;
	{
		uintn_t flags=spinlock_lock_irqsave(&p->dsi->irq_lock);
		if(p->dsi->transfer_active){
			spinlock_unlock_irqrestore(&p->dsi->irq_lock,flags);
			return EBUSY;
		}
		spinlock_unlock_irqrestore(&p->dsi->irq_lock,flags);
	}
	blob=mode->command.data;
	saved_deadline=p->dsi->command_deadline_ns;
	p->dsi->command_deadline_ns=deadline;
	while(offset<mode->command.length){
		if(display_frame_now_ns()>=deadline){
			p->dsi->command_deadline_ns=saved_deadline;
			return ETIMEDOUT;
		}
		if((size_t)mode->command.length-offset<7U){
			p->dsi->command_deadline_ns=saved_deadline;
			return EINVAL;
		}
		uint16_t length=(uint16_t)(((uint16_t)blob[offset+5U]<<8)|blob[offset+6U]);
		const uint8_t*payload=&blob[offset+7U];
		r=p->dsi->host.ops->transfer_flags(&p->dsi->host,blob[offset+2U],blob[offset],
			payload,length,NULL,0,mode->command.low_power?MIPI_DSI_MSG_USE_LPM:0);
		p->dsi->command_deadline_ns=saved_deadline;
		if(r!=(int)length)return r<0?-r:EIO;
		p->transfer_sequence=p->dsi->transfer_sequence;
		p->transfer_result=p->dsi->transfer_result;
		p->transfer_error=p->dsi->transfer_error;
		p->send_completed=true;
		if(display_frame_now_ns()>=deadline)return ETIMEDOUT;
		if(p->dsi->transfer_result||p->dsi->transfer_error.ack||
			p->dsi->transfer_error.timeout||p->dsi->transfer_error.phy||
			p->dsi->transfer_error.clock||p->dsi->transfer_error.status||
			(p->dsi->transfer_error.fifo&DSI_FIFO_FATAL_ERROR_MASK))return EIO;
		offset+=7U+length;
		if(offset<mode->command.length)
			p->dsi->command_deadline_ns=deadline;
	}
	if(!p->transfer_sequence||p->transfer_result||
		p->transfer_error.ack||p->transfer_error.timeout||p->transfer_error.phy||
		p->transfer_error.clock||p->transfer_error.status||
		(p->transfer_error.fifo&DSI_FIFO_FATAL_ERROR_MASK))return EIO;
	return 0;
}

static int dsi_rate_commit_at_boundary(display_output*output,display_rate_transaction*t){
	qcom_dsi_rate_private*p=t?t->private:NULL;
	display_frame_state boundary;
	(void)output;
	if(!p||!t||!p->dsi->downstream_te_external||
		t->boundary!=DISPLAY_RATE_BOUNDARY_TE)return ENOTSUP;
	if(display_frame_get(p->dsi->dev,&p->before))return ENODEV;
	for(;;){
		if(!p->recovering&&t->cancel_requested&&*t->cancel_requested)return ECANCELED;
		if(display_frame_now_ns()>=t->deadline_ns)return ETIMEDOUT;
		usleep(1000);
		if(display_frame_get(p->dsi->dev,&boundary))return ENODEV;
		if(boundary.source==DISPLAY_FRAME_TE&&
			boundary.sequence>p->before.sequence)break;
	}
	p->before=boundary;
	/* The host's external TE trigger is armed by the command transfer path. */
	int r=dsi_rate_send(p,p->to,t->deadline_ns);
	if(p->send_completed)t->started=true;
	return r;
}

static int dsi_rate_wait_mode(display_rate_transaction *t,
	const display_refresh_mode *mode, uint64_t deadline)
{
	qcom_dsi_rate_private*p=t?t->private:NULL;
	display_frame_state before,current;
	uint64_t previous=0,expected,tolerance,delta;
	unsigned intervals=0;
	if (!p || !mode || !mode->refresh_millihz)
		return EINVAL;
	if(display_frame_get(p->dsi->dev,&before))return ENODEV;
	if(p->transfer_result||p->transfer_error.ack||p->transfer_error.timeout||
		p->transfer_error.phy||p->transfer_error.clock||p->transfer_error.status||
		(p->transfer_error.fifo&DSI_FIFO_FATAL_ERROR_MASK))return EIO;
	if(p->transfer_sequence==0)return EIO;
	expected = 1000000000000ULL / mode->refresh_millihz;
	tolerance=MAX(1ULL,expected/20U);
	while(display_frame_now_ns()<deadline){
		if(!p->recovering&&t->cancel_requested&&*t->cancel_requested)return ECANCELED;
		if(!display_frame_get(p->dsi->dev,&current)&&
			current.source==DISPLAY_FRAME_TE&&current.sequence>before.sequence&&
			current.timestamp_ns>before.timestamp_ns){
			if(previous){
				delta=current.timestamp_ns-previous;
				if(delta<expected-tolerance||delta>expected+tolerance)return EIO;
				if(++intervals>=2)break;
			}
			previous=current.timestamp_ns;
			before=current;
		}
		task_msleep(1);
	}
	if(intervals<2)return ETIMEDOUT;
	/* Require both panel response and the selected controller timing. */
	{
		uint8_t command=0x0aU,status=0;
		int r=p->dsi->host.ops->transfer_flags(&p->dsi->host,p->dsi->channel,
			MIPI_DSI_DCS_READ,&command,1,&status,1,MIPI_DSI_MSG_USE_LPM);
		if(r!=1||!(status&BIT(2)))return EIO;
	}
	if(p->dsi->mode_flags&MIPI_DSI_MODE_VIDEO){
		uint32_t divider=p->dsi->bonded?2U:1U;
		const display_timing *timing = &mode->timing;
		uint32_t expected_h = timing->htotal / divider -
			timing->hdisplay / divider + dsi_timing_hdisplay(p->dsi, timing);
		uint32_t expected_v = timing->vtotal;
		uint32_t total=dsi_read(p->dsi,DSI_TOTAL);
		if(!expected_h||!expected_v||
			(total&0xffffU)!=expected_h-1U||
			(total>>16)!=expected_v-1U)return EIO;
	}
	return 0;
}

static int dsi_rate_wait(display_output *output, display_rate_transaction *t,
	uint64_t deadline)
{
	qcom_dsi_rate_private *p = t ? t->private : NULL;

	(void)output;
	return p ? dsi_rate_wait_mode(t, p->to, deadline) : EINVAL;
}

static int dsi_rate_cancel(display_output*output,display_rate_transaction*t,uint64_t deadline){
	qcom_dsi_rate_private*p=t?t->private:NULL;
	(void)output;
	if(!p||!deadline)return EINVAL;
	if(p->dsi->transfer_active||p->dsi->dma_dirty){
		int r=dsi_quiesce_commands(p->dsi);
		if(r)return r;
	}
	if(display_frame_now_ns()>=deadline)return ETIMEDOUT;
	return 0;
}

static int dsi_rate_rollback(display_output*output,display_rate_transaction*t,uint64_t deadline){
	qcom_dsi_rate_private*p=t?t->private:NULL;
	int r;
	(void)output;
	if(!p||!t||!deadline)return EINVAL;
	p->recovering=true;
	r=dsi_rate_send(p,p->from,deadline);
	if (!r)
		r = dsi_rate_wait_mode(t, p->from, deadline);
	p->recovering=false;
	return r;
}

static void dsi_rate_release(display_output*output,display_rate_transaction*t){
	qcom_dsi_rate_private*p=t?t->private:NULL;
	(void)output;
	if(!p)return;
	free((void*)p->from);free((void*)p->to);free(p);
	t->private=NULL;
}

static const display_rate_ops qcom_dsi_rate_ops __attribute__((unused))={
	.check=dsi_rate_check,
	.prepare=dsi_rate_prepare,
	.commit_at_boundary=dsi_rate_commit_at_boundary,
	.wait=dsi_rate_wait,
	.cancel=dsi_rate_cancel,
	.rollback=dsi_rate_rollback,
	.release=dsi_rate_release,
};

int qcom_dsi_refresh_init(qcom_dsi*d){
	display_refresh_modes*modes;
	int r;
	if(!d||!d->output_initialized)return EINVAL;
	modes=malloc(sizeof(*modes));
	if(!modes)return ENOMEM;
	r=display_refresh_get(d->dev,modes);
	if(!r){
		for(size_t i=0;i<modes->capability_count;i++)
			if(modes->capabilities[i].kind==DISPLAY_REFRESH_DISCRETE){
				const display_refresh_mode*mode=dsi_refresh_mode(modes,
					modes->capabilities[i].bounds.min_millihz);
				modes->capabilities[i].transition_supported=mode&&
					mode->command.length&&d->downstream_te_external;
			}
		d->output.rate_ops=&qcom_dsi_rate_ops;
		d->output.rate_private=d;
		(void)display_refresh_intersect(modes,modes->sink_bounds,
			modes->controller_bounds,modes->link_bounds);
		/* Controller/link bounds are only known after the host is configured. */
		modes->capability_count=MIN(modes->capability_count,
			(size_t)DISPLAY_REFRESH_MAX_CAPABILITIES);
		r=display_output_rate_set_capabilities(&d->output,modes);
	}
	free(modes);
	return r;
}
