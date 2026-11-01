#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"qcom-ssr.h"

static mutex ssr_lock=mutex_initiator("qcom-ssr");
static qcom_ssr_notifier*notifiers;

int qcom_register_ssr_notifier(qcom_ssr_notifier*notifier){
	if(!notifier||!notifier->notify)return EINVAL;
	(void)mutex_lock_uninterruptible(&ssr_lock);
	if(notifier->registered){mutex_unlock(&ssr_lock);return EEXIST;}
	if(notifier->draining){mutex_unlock(&ssr_lock);return EBUSY;}
	completion_init(&notifier->drained,"qcom-ssr-drain");
	notifier->active=0,notifier->registered=true;
	notifier->next=notifiers,notifiers=notifier;
	mutex_unlock(&ssr_lock);
	return 0;
}

int qcom_unregister_ssr_notifier(qcom_ssr_notifier*notifier){
	qcom_ssr_notifier**at;
	if(!notifier)return EINVAL;
	(void)mutex_lock_uninterruptible(&ssr_lock);
	for(at=&notifiers;*at&&*at!=notifier;at=&(*at)->next){}
	if(!*at){mutex_unlock(&ssr_lock);return ENOENT;}
	*at=notifier->next;
	notifier->registered=false,notifier->draining=true,notifier->next=NULL;
	if(!notifier->active)complete_all(&notifier->drained);
	mutex_unlock(&ssr_lock);
	(void)wait_for_completion_uninterruptible(&notifier->drained);
	(void)mutex_lock_uninterruptible(&ssr_lock);
	notifier->draining=false;
	mutex_unlock(&ssr_lock);
	return 0;
}

static int ssr_notify(qcom_rproc_ssr*ssr,qcom_ssr_event event,bool crashed){
	qcom_ssr_notifier**snapshot;
	size_t count=0,index=0;
	(void)mutex_lock_uninterruptible(&ssr_lock);
	for(qcom_ssr_notifier*entry=notifiers;entry;entry=entry->next)
		if(!entry->name||!strcmp(entry->name,ssr->name))count++;
	if(!count){mutex_unlock(&ssr_lock);return 0;}
	if(!(snapshot=calloc(count,sizeof(*snapshot)))){
		mutex_unlock(&ssr_lock);
		return ENOMEM;
	}
	for(qcom_ssr_notifier*entry=notifiers;entry;entry=entry->next)
		if(!entry->name||!strcmp(entry->name,ssr->name)){
			entry->active++;
			snapshot[index++]=entry;
		}
	mutex_unlock(&ssr_lock);
	for(index=0;index<count;index++){
		qcom_ssr_notifier*entry=snapshot[index];
		entry->notify(entry->private,ssr->name,event,crashed);
		(void)mutex_lock_uninterruptible(&ssr_lock);
		entry->active--;
		if(!entry->registered&&!entry->active)complete_all(&entry->drained);
		mutex_unlock(&ssr_lock);
	}
	free(snapshot);
	return 0;
}

static int ssr_prepare(remoteproc_subdev*subdev){
	return ssr_notify(container_of(subdev,qcom_rproc_ssr,subdev),QCOM_SSR_BEFORE_POWERUP,false);
}

static int ssr_start(remoteproc_subdev*subdev){
	return ssr_notify(container_of(subdev,qcom_rproc_ssr,subdev),QCOM_SSR_AFTER_POWERUP,false);
}

static int ssr_stop(remoteproc_subdev*subdev,bool crashed){
	return ssr_notify(container_of(subdev,qcom_rproc_ssr,subdev),QCOM_SSR_BEFORE_SHUTDOWN,crashed);
}

static void ssr_unprepare(remoteproc_subdev*subdev){
	(void)ssr_notify(container_of(subdev,qcom_rproc_ssr,subdev),QCOM_SSR_AFTER_SHUTDOWN,false);
}

int qcom_ssr_remoteproc_init(remoteproc*rproc,qcom_rproc_ssr*ssr,const char*name){
	int result;
	if(!rproc||!ssr)return EINVAL;
	if(!name)return 0;
	if(!name[0]||strlen(name)>=32)return EINVAL;
	if(ssr->subdev.added)return EEXIST;
	ssr->name=name;
	ssr->subdev=(remoteproc_subdev){
		.prepare=ssr_prepare,.start=ssr_start,.stop=ssr_stop,.unprepare=ssr_unprepare,
	};
	result=remoteproc_add_subdev(rproc,&ssr->subdev);
	return result;
}

int qcom_ssr_remoteproc_deinit(remoteproc*rproc,qcom_rproc_ssr*ssr){
	if(!rproc||!ssr)return EINVAL;
	return ssr->subdev.added?remoteproc_remove_subdev(rproc,&ssr->subdev):0;
}
