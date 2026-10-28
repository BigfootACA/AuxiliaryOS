// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-smd-rpm-fake"

#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"qcom-smd-rpm-fake.h"

#define FAKE_MAGIC 0x52504d46U
#define FAKE_REGISTRY 8U

struct qcom_smd_rpm{
	uint32_t magic;
	qcom_smd_rpm_fake *fake;
	unsigned int refs;
};

static qcom_smd_rpm_fake *registry[FAKE_REGISTRY];

static qcom_smd_rpm_fake *fake_lookup(struct qcom_smd_rpm *rpm)
{
	if(!rpm||rpm->magic!=FAKE_MAGIC||!rpm->fake)return NULL;
	return rpm->fake;
}

static qcom_smd_rpm_fake *fake_from_device(device *child)
{
	device *dev=child;

	for(;dev;dev=dev->parent)
		for(unsigned int i=0;i<FAKE_REGISTRY;i++)
			if(registry[i]&&&registry[i]->provider==dev)
				return registry[i];
	return NULL;
}

int qcom_smd_rpm_fake_init(qcom_smd_rpm_fake *fake,const char *name)
{
	unsigned int slot=FAKE_REGISTRY;

	if(!fake||!name)return EINVAL;
	for(unsigned int i=0;i<FAKE_REGISTRY;i++)
		if(!registry[i]){
			slot=i;
			break;
		}
	if(slot==FAKE_REGISTRY)return ENOSPC;
	memset(fake,0,sizeof(*fake));
	strncpy(fake->provider.id,name,sizeof(fake->provider.id)-1);
	fake->rpm=zalloc(sizeof(*fake->rpm));
	if(!fake->rpm)return ENOMEM;
	fake->rpm->magic=FAKE_MAGIC;
	fake->rpm->fake=fake;
	registry[slot]=fake;
	return 0;
}

void qcom_smd_rpm_fake_cleanup(qcom_smd_rpm_fake *fake)
{
	if(!fake)return;
	for(unsigned int i=0;i<FAKE_REGISTRY;i++)
		if(registry[i]==fake)registry[i]=NULL;
	free(fake->rpm);
	fake->rpm=NULL;
}

void qcom_smd_rpm_fake_reset(qcom_smd_rpm_fake *fake)
{
	if(!fake)return;
	fake->error=0;
	fake->count=0;
	memset(fake->transfers,0,sizeof(fake->transfers));
}

struct qcom_smd_rpm *qcom_smd_rpm_fake_handle(qcom_smd_rpm_fake *fake)
{
	return fake?fake->rpm:NULL;
}

void qcom_smd_rpm_fake_set_error(qcom_smd_rpm_fake *fake,int error)
{
	if(fake)fake->error=error;
}

unsigned int qcom_smd_rpm_fake_count(qcom_smd_rpm_fake *fake)
{
	return fake?fake->count:0;
}

const qcom_smd_rpm_fake_transfer *qcom_smd_rpm_fake_get(
	qcom_smd_rpm_fake *fake,unsigned int index)
{
	if(!fake||index>=fake->count)return NULL;
	return &fake->transfers[index];
}

int qcom_rpm_smd_write(struct qcom_smd_rpm *rpm,int state,
	uint32_t resource_type,uint32_t resource_id,const void *buf,size_t count)
{
	qcom_smd_rpm_fake *fake=fake_lookup(rpm);
	qcom_smd_rpm_fake_transfer *transfer=NULL;

	if(!fake||!buf)return EINVAL;
	if(state!=QCOM_SMD_RPM_ACTIVE_STATE&&state!=QCOM_SMD_RPM_SLEEP_STATE)
		return EINVAL;
	if(count>QCOM_SMD_RPM_FAKE_MAX_BYTES)return EMSGSIZE;
	if(fake->error)return fake->error;
	if(fake->count>=QCOM_SMD_RPM_FAKE_MAX_TRANSFERS)return ENOSPC;
	transfer=&fake->transfers[fake->count];
	memcpy(fake->data[fake->count],buf,count);
	transfer->state=state;
	transfer->resource_type=resource_type;
	transfer->resource_id=resource_id;
	transfer->count=count;
	transfer->data=fake->data[fake->count];
	fake->count++;
	return 0;
}

struct qcom_smd_rpm *qcom_smd_rpm_get(device *child)
{
	qcom_smd_rpm_fake *fake=fake_from_device(child);

	if(!fake){
		errno=child?ENODEV:EINVAL;
		return NULL;
	}
	fake->rpm->refs++;
	return fake->rpm;
}

void qcom_smd_rpm_put(struct qcom_smd_rpm *rpm)
{
	if(!fake_lookup(rpm)||!rpm->refs)return;
	rpm->refs--;
}
