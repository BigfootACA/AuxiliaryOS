/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/storage/mmc.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<platform.h>

static spinlock mmc_pwrseq_lock=spinlock_initiator;
static mmc_pwrseq*mmc_pwrseqs;

int mmc_pwrseq_register(mmc_pwrseq*pwrseq){
	mmc_pwrseq*it;
	if(unlikely(!pwrseq||!pwrseq->dev||!pwrseq->ops))RET(EINVAL);
	spinlock_lock(&mmc_pwrseq_lock);
	for(it=mmc_pwrseqs;it;it=it->next)
		if(it==pwrseq||it->dev==pwrseq->dev)break;
	if(it){
		spinlock_unlock(&mmc_pwrseq_lock);
		RET(EEXIST);
	}
	pwrseq->next=mmc_pwrseqs,mmc_pwrseqs=pwrseq;
	pwrseq->registered=true;
	spinlock_unlock(&mmc_pwrseq_lock);
	return 0;
}

int mmc_pwrseq_unregister(mmc_pwrseq*pwrseq){
	mmc_pwrseq**at;
	if(unlikely(!pwrseq))RET(EINVAL);
	spinlock_lock(&mmc_pwrseq_lock);
	for(at=&mmc_pwrseqs;*at&&*at!=pwrseq;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&mmc_pwrseq_lock);
		RET(ENOENT);
	}
	if(pwrseq->users){
		spinlock_unlock(&mmc_pwrseq_lock);
		RET(EBUSY);
	}
	*at=pwrseq->next,pwrseq->next=NULL,pwrseq->registered=false;
	spinlock_unlock(&mmc_pwrseq_lock);
	return 0;
}

static int mmc_pwrseq_attach(mmc_host*host){
	of_phandle_args args;
	mmc_pwrseq*pwrseq;
	device*provider;
	fdt tree;
	int r;
	if(unlikely(!host||!host->dev))return EINVAL;
	if(host->pwrseq)return 0;
	r=of_parse_phandle_with_fixed_args(&host->dev->of,"mmc-pwrseq",0,0,&args);
	if(r==ENOENT)return 0;
	if(r)return r;
	tree=of_node_get_fdt(&args.node);
	provider=device_find_by_node(tree,args.node.node);
	if(!provider||provider->status!=DEVICE_STARTED)return EPROBE_DEFER;
	spinlock_lock(&mmc_pwrseq_lock);
	for(pwrseq=mmc_pwrseqs;pwrseq;pwrseq=pwrseq->next)
		if(pwrseq->registered&&pwrseq->dev==provider)break;
	if(!pwrseq){
		spinlock_unlock(&mmc_pwrseq_lock);
		return EPROBE_DEFER;
	}
	if(unlikely(pwrseq->users==UINT_MAX)){
		spinlock_unlock(&mmc_pwrseq_lock);
		return EOVERFLOW;
	}
	pwrseq->users++,host->pwrseq=pwrseq;
	spinlock_unlock(&mmc_pwrseq_lock);
	return 0;
}

static void mmc_pwrseq_detach(mmc_host*host){
	mmc_pwrseq*pwrseq;
	if(!host||(pwrseq=host->pwrseq)==NULL)return;
	spinlock_lock(&mmc_pwrseq_lock);
	if(unlikely(!pwrseq->users))WARN_ON(true);
	else pwrseq->users--;
	host->pwrseq=NULL;
	spinlock_unlock(&mmc_pwrseq_lock);
}

int mmc_add_host(mmc_host*host){
	int r;
	if(unlikely(!host||!host->name||!host->name[0]||!host->ops||!host->ops->request))RET(EINVAL);
	if(host->registered)RET(EEXIST);
	if((r=mmc_pwrseq_attach(host))!=0)return r;
	if(!host->max_blk_size)host->max_blk_size=512;
	if(!host->max_blk_count)host->max_blk_count=1;
	if(!host->bus_width)host->bus_width=1;
	spinlock_init(&host->lock);
	spinlock_lock(&host->lock);
	host->ios_bus_width=host->bus_width;
	host->signal_voltage=MMC_SIGNAL_VOLTAGE_330;
	host->timing=MMC_TIMING_LEGACY;
	host->registered=true,host->powered=false,host->removing=false;
	host->unregistering=false,host->reserved=NULL;
	host->ios_busy=false,host->resetting=false,host->sdio_irq_enabled=false;
	host->tuning=false;
	host->active_requests=0,host->completing_requests=0;
	host->sdio_irq_handler=NULL,host->sdio_irq_arg=NULL;
	host->sdio_irq_readers=0;
#ifdef CONFIG_FULL_SELFTEST
	host->test_alloc_failure=false;
	host->test_before_submit=NULL;
	host->test_after_done=NULL;
	host->test_before_cancel=NULL;
#endif
	spinlock_unlock(&host->lock);
	return 0;
}

static int mmc_apply_ios(
	mmc_host*host,unsigned clock,unsigned bus_width,bool power,bool removing
){
	mmc_pwrseq*pwrseq;
	unsigned old_clock,old_width;
	bool was_powered;
	int r,rollback=0;
	if(unlikely(!host||!host->ops||(bus_width!=1&&bus_width!=4&&bus_width!=8)))return EINVAL;
	for(;;){
		spinlock_lock(&host->lock);
		if(!host->ios_busy){
			host->ios_busy=true;
			spinlock_unlock(&host->lock);
			break;
		}
		spinlock_unlock(&host->lock);
		task_yield();
	}
	spinlock_lock(&host->lock);
	if(!host->registered||(!removing&&host->removing))r=ENODEV;
	else if(host->reserved||host->resetting||host->tuning||
		host->active_requests||host->completing_requests)r=EBUSY;
	else r=0;
	was_powered=host->powered,old_clock=host->ios_clock;
	old_width=host->ios_bus_width?:host->bus_width;
	pwrseq=host->pwrseq;
	spinlock_unlock(&host->lock);
	if(r)goto out;
	if(power&&!was_powered){
		if(pwrseq&&pwrseq->ops->pre_power_on&&(r=pwrseq->ops->pre_power_on(pwrseq,host))!=0)goto out;
		if(host->ops->set_ios&&(r=host->ops->set_ios(host,clock,bus_width,true))!=0)goto pre_off;
		if(pwrseq&&pwrseq->ops->post_power_on&&(r=pwrseq->ops->post_power_on(pwrseq,host))!=0)goto host_off;
	}else if(!power&&was_powered){
		if(host->ops->set_ios&&(r=host->ops->set_ios(host,clock,bus_width,false))!=0)goto out;
		if(pwrseq&&pwrseq->ops->power_off&&(r=pwrseq->ops->power_off(pwrseq,host))!=0){
			if(host->ops->set_ios)
				rollback=host->ops->set_ios(host,old_clock,old_width,true);
			if(rollback)r=rollback;
			goto out;
		}
	}else if(host->ops->set_ios&&(r=host->ops->set_ios(host,clock,bus_width,power))!=0)goto out;
	spinlock_lock(&host->lock);
	host->powered=power,host->ios_clock=clock,host->ios_bus_width=bus_width;
	spinlock_unlock(&host->lock);
	goto out;
	host_off:
	if(host->ops->set_ios)
		rollback=host->ops->set_ios(host,old_clock,old_width,false);
	pre_off:
	if(pwrseq&&pwrseq->ops->power_off){
		int off=pwrseq->ops->power_off(pwrseq,host);
		if(!rollback)rollback=off;
	}
	if(rollback)r=rollback;
	out:
	spinlock_lock(&host->lock);
	host->ios_busy=false;
	spinlock_unlock(&host->lock);
	return r;
}

int mmc_remove_host(mmc_host*host){
	int r;
	if(unlikely(!host))RET(EINVAL);
	spinlock_lock(&host->lock);
	if(!host->registered){
		spinlock_unlock(&host->lock);
		RET(ENOENT);
	}
	if(host->unregistering||host->reserved||host->card||host->active_requests||
		host->completing_requests||host->ios_busy||host->resetting||host->tuning||
		host->sdio_irq_handler||host->sdio_irq_readers){
		spinlock_unlock(&host->lock);
		RET(EBUSY);
	}
	host->unregistering=true,host->removing=true;
	spinlock_unlock(&host->lock);
	if(host->powered&&(r=mmc_apply_ios(host,0,host->ios_bus_width?:host->bus_width,false,true))!=0){
		spinlock_lock(&host->lock),host->unregistering=false;
		spinlock_unlock(&host->lock);
		return r;
	}
	spinlock_lock(&host->lock);
	host->registered=false,host->removing=false,host->unregistering=false;
	spinlock_unlock(&host->lock);
	mmc_pwrseq_detach(host);
	return 0;
}

int mmc_close_host(mmc_host*host){
	int r=0;
	uintn_t flags;
	if(unlikely(!host))RET(EINVAL);
	flags=spinlock_lock_irqsave(&host->lock);
	if(!host->registered)r=ENOENT;
	else if(host->reserved)r=EBUSY;
	else host->removing=true;
	spinlock_unlock_irqrestore(&host->lock,flags);
	return r;
}

int mmc_host_check_idle(mmc_host*host){
	uintn_t flags;
	int r=0;
	if(unlikely(!host))RET(EINVAL);
	flags=spinlock_lock_irqsave(&host->lock);
	if(host->unregistering||host->reserved||host->active_requests||
		host->completing_requests||host->ios_busy||host->resetting||
		host->tuning||host->sdio_irq_handler||host->sdio_irq_readers)r=EBUSY;
	spinlock_unlock_irqrestore(&host->lock,flags);
	return r;
}

int mmc_reserve_host(mmc_host*host,mmc_request*mrq){
	int r=0;
	uintn_t flags;
	if(unlikely(!host||!mrq))RET(EINVAL);
	flags=spinlock_lock_irqsave(&host->lock);
	if(unlikely(!host->registered||host->removing))r=ENODEV;
	else if(unlikely(host->reserved||host->active_requests||
		host->completing_requests||host->resetting||host->ios_busy))r=EBUSY;
	else host->reserved=mrq;
	spinlock_unlock_irqrestore(&host->lock,flags);
	return r;
}

void mmc_release_host(mmc_host*host,mmc_request*mrq){
	uintn_t flags;
	if(unlikely(!host||!mrq))return;
	flags=spinlock_lock_irqsave(&host->lock);
	if(host->reserved==mrq)host->reserved=NULL;
	spinlock_unlock_irqrestore(&host->lock,flags);
}

static void mmc_request_done(mmc_request*mrq){
	mmc_host*host;
	void(*done)(mmc_request*mrq);
	void*private;
	completion*release;
	void(*release_fn)(mmc_request*mrq);
	int cancel_error;
	bool cancelled;
	uintn_t flags;
	if(unlikely(!mrq||(host=mrq->core_host)==NULL||!mrq->core_active))return;
	flags=spinlock_lock_irqsave(&host->lock);
	if(unlikely(!mrq->core_active||mrq->core_host!=host)){
		spinlock_unlock_irqrestore(&host->lock,flags);
		return;
	}
	done=mrq->core_done,private=mrq->core_private,release=mrq->core_release;
	release_fn=mrq->core_release_fn;
	cancelled=mrq->core_cancelled,cancel_error=mrq->core_cancel_error;
	mrq->done=done,mrq->private=private;
	mrq->core_done=NULL,mrq->core_private=NULL;
	mrq->core_active=false,mrq->core_completing=true;
	if(unlikely(!host->active_requests))WARN_ON(true);
	else host->active_requests--;
	if(unlikely(host->completing_requests==UINT_MAX))WARN_ON(true);
	else host->completing_requests++;
	spinlock_unlock_irqrestore(&host->lock,flags);
	if(cancelled&&cancel_error){
		if(mrq->cmd&&!mrq->cmd->error)mrq->cmd->error=cancel_error;
		if(mrq->data&&!mrq->data->error)mrq->data->error=cancel_error;
		if(mrq->stop&&!mrq->stop->error)mrq->stop->error=cancel_error;
	}
	if(done)done(mrq);
#ifdef CONFIG_FULL_SELFTEST
	if(host->test_after_done)host->test_after_done(host,mrq);
#endif
	flags=spinlock_lock_irqsave(&host->lock);
	mrq->core_host=NULL,mrq->core_release=NULL,mrq->core_release_fn=NULL;
	mrq->core_completing=false,mrq->core_cancelled=false;
	if(unlikely(!host->completing_requests))WARN_ON(true);
	else host->completing_requests--;
	complete(&mrq->core_complete);
	spinlock_unlock_irqrestore(&host->lock,flags);
	complete(release);
	if(release_fn)release_fn(mrq);
}

static void mmc_request_reject(mmc_host*host,mmc_request*mrq){
	void(*release_fn)(mmc_request*mrq)=NULL;
	uintn_t flags=spinlock_lock_irqsave(&host->lock);
	if(mrq->core_active&&mrq->core_host==host){
		mrq->done=mrq->core_done,mrq->private=mrq->core_private;
		mrq->core_host=NULL,mrq->core_done=NULL,mrq->core_private=NULL;
		mrq->core_release=NULL;
		release_fn=mrq->core_release_fn,mrq->core_release_fn=NULL;
		mrq->core_active=false,mrq->core_completing=false;
		mrq->core_cancelled=false,mrq->core_cancel_error=0;
		if(host->reserved==mrq)host->reserved=NULL;
		if(unlikely(!host->active_requests))WARN_ON(true);
		else host->active_requests--;
	}
	spinlock_unlock_irqrestore(&host->lock,flags);
	if(release_fn)release_fn(mrq);
}

int mmc_submit_request(mmc_host*host,mmc_request*mrq){
	uintn_t flags;
	int r;
	if(unlikely(!host||!mrq||!host->ops||!host->ops->request))RET(EINVAL);
	if(mrq->data&&(!mrq->data->buf||!mrq->data->blocks||!mrq->data->blksz))RET(EINVAL);
	flags=spinlock_lock_irqsave(&host->lock);
	if(unlikely(!host->registered||host->removing))r=ENODEV;
	else if(unlikely(host->reserved&&host->reserved!=mrq))r=EBUSY;
	else if(unlikely(mrq->core_active||mrq->core_completing||host->resetting||host->ios_busy))r=EBUSY;
	else if(unlikely(host->active_requests==UINT_MAX))r=EOVERFLOW;
	else{
		r=0;
		if(host->reserved==mrq)host->reserved=NULL;
		mrq->core_host=host,mrq->core_done=mrq->done;
		mrq->core_private=mrq->private,mrq->core_active=true;
		mrq->core_completing=false,mrq->core_cancelled=false;
		mrq->core_cancel_error=0;
		completion_init(&mrq->core_complete,"mmc-request");
		mrq->done=mmc_request_done;
		host->active_requests++;
	}
	spinlock_unlock_irqrestore(&host->lock,flags);
	if(r)return r;
	r=host->ops->request(host,mrq);
	if(r)mmc_request_reject(host,mrq);
	return r;
}

int mmc_cancel_request(mmc_host*host,mmc_request*mrq,int error){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+MMC_CANCEL_TIMEOUT_MS:0;
	bool need_abort=false,completion_won=false,timed_out=false;
	int r=0;
	if(unlikely(!host||!mrq||!error))return EINVAL;
#ifdef CONFIG_FULL_SELFTEST
	if(host->test_before_cancel)host->test_before_cancel(host,mrq);
#endif
	uintn_t flags=spinlock_lock_irqsave(&host->lock);
	if(mrq->core_host!=host||(!mrq->core_active&&!mrq->core_completing)){
		spinlock_unlock_irqrestore(&host->lock,flags);
		return 0;
	}
	if(mrq->core_active){
		mrq->core_cancelled=true;
		mrq->core_cancel_error=error;
		need_abort=true;
	}else completion_won=true;
	spinlock_unlock_irqrestore(&host->lock,flags);
	if(need_abort){
		if(host->ops->cancel_request)r=host->ops->cancel_request(host,mrq);
		else r=ENOTSUP;
		if(r==ENOENT)r=0;
	}
	if(timer_is_initialized()){
		for(;;){
			uint64_t now;
			bool busy;
			int wait;
			flags=spinlock_lock_irqsave(&host->lock);
			busy=mrq->core_active||mrq->core_completing;
			spinlock_unlock_irqrestore(&host->lock,flags);
			if(!busy)break;
			now=timer_read_milliseconds();
			if(now>=deadline){
				timed_out=true;
				break;
			}
			if(sched_is_enabled())
				wait=wait_for_completion_handoff_timeout(
					&mrq->core_complete,deadline-now);
			else
				wait=wait_for_completion_timeout(
					&mrq->core_complete,deadline-now);
			if(!wait)continue;
			if(wait==ETIMEDOUT){
				timed_out=true;
				break;
			}
		}
	}else{
		unsigned spins=MMC_CANCEL_FALLBACK_SPINS;
		for(;;){
			bool busy;
			flags=spinlock_lock_irqsave(&host->lock);
			busy=mrq->core_active||mrq->core_completing;
			spinlock_unlock_irqrestore(&host->lock,flags);
			if(!busy)break;
			if(!spins--){
				timed_out=true;
				break;
			}
			cpu_relax();
		}
	}
	if(!timed_out){
		if(completion_won)return 0;
		return r?:error;
	}
	log_warn("mmc: request abort exceeded timeout; retaining driver handoff");
	return ETIMEDOUT;
}

int mmc_set_ios(mmc_host*host,unsigned clock,unsigned bus_width,bool power){
	return mmc_apply_ios(host,clock,bus_width,power,false);
}

int mmc_get_cd(mmc_host*host){
	if(unlikely(!host||!host->registered||!host->ops))return -EINVAL;
	if(host->ops->get_cd)return host->ops->get_cd(host);
	return 1;
}

int mmc_get_ro(mmc_host*host){
	if(unlikely(!host||!host->registered||!host->ops))return -EINVAL;
	if(host->ops->get_ro)return host->ops->get_ro(host);
	return 0;
}

int mmc_card_busy(mmc_host*host){
	if(unlikely(!host||!host->registered||!host->ops))return -EINVAL;
	if(host->ops->card_busy)return host->ops->card_busy(host);
	return 0;
}

int mmc_hw_reset(mmc_host*host){
	int r;
	if(unlikely(!host||!host->ops||!host->ops->hw_reset))RET(ENOTSUP);
	spinlock_lock(&host->lock);
	if(!host->registered||host->removing)r=ENODEV;
	else if(host->reserved||host->active_requests||host->completing_requests||
		host->ios_busy||host->resetting||host->tuning)r=EBUSY;
	else host->resetting=true,r=0;
	spinlock_unlock(&host->lock);
	if(r)return r;
	r=host->ops->hw_reset(host);
	spinlock_lock(&host->lock);
	host->resetting=false;
	spinlock_unlock(&host->lock);
	return r;
}

int mmc_set_signal_voltage(mmc_host*host,mmc_signal_voltage voltage){
	int r;
	if(unlikely(!host||!host->ops||(unsigned)voltage>MMC_SIGNAL_VOLTAGE_120))RET(EINVAL);
	for(;;){
		spinlock_lock(&host->lock);
		if(host->ios_busy){
			spinlock_unlock(&host->lock);
			task_yield();
			continue;
		}
		if(!host->registered||host->removing)r=ENODEV;
		else if(host->reserved||host->resetting||host->tuning||
			host->active_requests||host->completing_requests)r=EBUSY;
		else host->ios_busy=true,r=0;
		spinlock_unlock(&host->lock);
		break;
	}
	if(r)return r;
	if(host->ops->set_signal_voltage)
		r=host->ops->set_signal_voltage(host,voltage);
	else r=voltage==MMC_SIGNAL_VOLTAGE_330?0:ENOTSUP;
	spinlock_lock(&host->lock);
	if(!r)host->signal_voltage=voltage;
	host->ios_busy=false;
	spinlock_unlock(&host->lock);
	return r;
}

static unsigned mmc_timing_capability(mmc_timing timing){
	switch(timing){
	case MMC_TIMING_MMC_HS:return MMC_CAP_MMC_HIGHSPEED;
	case MMC_TIMING_SD_HS:return MMC_CAP_SD_HIGHSPEED;
	case MMC_TIMING_UHS_SDR12:return MMC_CAP_UHS_SDR12;
	case MMC_TIMING_UHS_SDR25:return MMC_CAP_UHS_SDR25;
	case MMC_TIMING_UHS_SDR50:return MMC_CAP_UHS_SDR50;
	case MMC_TIMING_UHS_SDR104:return MMC_CAP_UHS_SDR104;
	case MMC_TIMING_UHS_DDR50:return MMC_CAP_UHS_DDR50;
	case MMC_TIMING_MMC_DDR52:return MMC_CAP_MMC_DDR52;
	case MMC_TIMING_MMC_HS200:return MMC_CAP_MMC_HS200;
	case MMC_TIMING_MMC_HS400:return MMC_CAP_MMC_HS400|MMC_CAP_MMC_HS400ES;
	default:return 0;
	}
}

bool mmc_host_supports_timing(mmc_host*host,mmc_timing timing){
	if(unlikely(!host||!host->ops||(unsigned)timing>=MMC_TIMING_MAX))return false;
	if(timing==MMC_TIMING_LEGACY)return true;
	return host->ops->set_timing&&(host->caps&mmc_timing_capability(timing));
}

int mmc_set_timing(mmc_host*host,mmc_timing timing){
	int r;
	if(unlikely(!host||!host->ops||(unsigned)timing>=MMC_TIMING_MAX))RET(EINVAL);
	if(!mmc_host_supports_timing(host,timing))RET(ENOTSUP);
	for(;;){
		spinlock_lock(&host->lock);
		if(host->ios_busy||host->tuning){
			spinlock_unlock(&host->lock);
			task_yield();
			continue;
		}
		if(!host->registered||host->removing)r=ENODEV;
		else if(host->reserved||host->resetting||host->active_requests||
			host->completing_requests)r=EBUSY;
		else host->ios_busy=true,r=0;
		spinlock_unlock(&host->lock);
		break;
	}
	if(r)return r;
	if(host->ops->set_timing)r=host->ops->set_timing(host,timing);
	else r=0;
	spinlock_lock(&host->lock);
	if(!r)host->timing=timing;
	host->ios_busy=false;
	spinlock_unlock(&host->lock);
	return r;
}

int mmc_execute_tuning(mmc_host*host,uint32_t opcode){
	int r;
	if(unlikely(!host||!host->ops||!host->ops->execute_tuning))RET(ENOTSUP);
	for(;;){
		spinlock_lock(&host->lock);
		if(host->ios_busy||host->tuning){
			spinlock_unlock(&host->lock);
			task_yield();
			continue;
		}
		if(!host->registered||host->removing)r=ENODEV;
		else if(host->reserved||host->resetting||host->active_requests||
			host->completing_requests)r=EBUSY;
		else host->tuning=true,r=0;
		spinlock_unlock(&host->lock);
		break;
	}
	if(r)return r;
	r=host->ops->execute_tuning(host,opcode);
	spinlock_lock(&host->lock);
	host->tuning=false;
	spinlock_unlock(&host->lock);
	return r;
}

int mmc_claim_sdio_irq(mmc_host*host,mmc_sdio_irq_handler handler,void*arg){
	int r;
	if(unlikely(!host||!handler||!host->ops||!host->ops->enable_sdio_irq))RET(ENOTSUP);
	spinlock_lock(&host->lock);
	if(!host->registered||host->removing)r=ENODEV;
	else if(host->reserved||host->sdio_irq_handler)r=EBUSY;
	else{
		r=0;
		host->sdio_irq_handler=handler;
		host->sdio_irq_arg=arg;
		host->sdio_irq_enabled=true;
	}
	spinlock_unlock(&host->lock);
	if(r)return r;
	if((r=host->ops->enable_sdio_irq(host,true))!=0){
		spinlock_lock(&host->lock);
		host->sdio_irq_enabled=false;
		host->sdio_irq_handler=NULL;
		host->sdio_irq_arg=NULL;
		spinlock_unlock(&host->lock);
	}
	return r;
}

int mmc_release_sdio_irq(mmc_host*host,mmc_sdio_irq_handler handler,void*arg){
	int r;
	if(unlikely(!host||!handler||!host->ops||!host->ops->enable_sdio_irq))RET(EINVAL);
	spinlock_lock(&host->lock);
	if(host->sdio_irq_handler!=handler||host->sdio_irq_arg!=arg)r=ENOENT;
	else host->sdio_irq_enabled=false,r=0;
	spinlock_unlock(&host->lock);
	if(r)return r;
	if((r=host->ops->enable_sdio_irq(host,false))!=0){
		spinlock_lock(&host->lock);
		if(host->sdio_irq_handler==handler&&host->sdio_irq_arg==arg)
			host->sdio_irq_enabled=true;
		spinlock_unlock(&host->lock);
		return r;
	}
	for(;;){
		spinlock_lock(&host->lock);
		if(!host->sdio_irq_readers)break;
		spinlock_unlock(&host->lock);
		task_yield();
	}
	host->sdio_irq_handler=NULL;
	host->sdio_irq_arg=NULL;
	spinlock_unlock(&host->lock);
	return 0;
}

void mmc_signal_sdio_irq(mmc_host*host){
	mmc_sdio_irq_handler handler;
	void*arg;
	if(!host)return;
	spinlock_lock(&host->lock);
	handler=host->sdio_irq_enabled?host->sdio_irq_handler:NULL;
	arg=host->sdio_irq_arg;
	if(handler&&host->sdio_irq_readers==UINT_MAX)handler=NULL;
	else if(handler)host->sdio_irq_readers++;
	spinlock_unlock(&host->lock);
	if(!handler)return;
	handler(host,arg);
	spinlock_lock(&host->lock);
	if(unlikely(!host->sdio_irq_readers))WARN_ON(true);
	else host->sdio_irq_readers--;
	spinlock_unlock(&host->lock);
}

mmc_card*mmc_alloc_card(mmc_host*host){
	mmc_card*card;
	if(unlikely(!host))return NULL;
	if(unlikely(!(card=zalloc(sizeof(*card)))))return NULL;
	card->host=host,card->block_size=512;
	spinlock_lock(&host->lock);
	if(!host->registered||host->removing||host->card){
		spinlock_unlock(&host->lock);
		free(card);
		return NULL;
	}
	host->card=card;
	spinlock_unlock(&host->lock);
	return card;
}

void mmc_free_card(mmc_card*card){
	mmc_host*host;
	if(!card)return;
	if((host=card->host)!=NULL){
		spinlock_lock(&host->lock);
		if(host->card==card)host->card=NULL;
		spinlock_unlock(&host->lock);
	}
	free(card->ext_csd);
	free(card);
}
