// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-smd-rpm-fake"

#include<errno.h>
#include<string.h>
#include"../../drivers/soc/qcom/smd-rpm/smd-rpm.h"
#include"qcom-smd-rpm-fake.h"

#define FAKE_REGISTRY 8U
#define FAKE_HEADER_SIZE 8U
#define FAKE_REQUEST_SIZE 20U
#define FAKE_PAYLOAD_OFFSET (FAKE_HEADER_SIZE+FAKE_REQUEST_SIZE)
#define FAKE_SERVICE_TYPE 0x00716572U
#define FAKE_MSG_TYPE_MSG_ID 0x2367736dU

static qcom_smd_rpm_fake *registry[FAKE_REGISTRY];

static uint32_t fake_le32(const uint8_t *p)
{
	uint32_t v;

	memcpy(&v,p,sizeof(v));
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	v=__builtin_bswap32(v);
#endif
	return v;
}

static void fake_put32(uint8_t *p,uint32_t v)
{
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	v=__builtin_bswap32(v);
#endif
	memcpy(p,&v,sizeof(v));
}

static qcom_smd_rpm_fake *fake_from_rpm(struct qcom_smd_rpm *rpm)
{
	for(unsigned int i=0;i<FAKE_REGISTRY;i++)
		if(registry[i]&&registry[i]->rpm==rpm)
			return registry[i];
	return NULL;
}

static int fake_send(struct qcom_smd_rpm *rpm,const void *data,size_t length)
{
	qcom_smd_rpm_fake *fake=fake_from_rpm(rpm);
	qcom_smd_rpm_fake_transfer *transfer;
	uint8_t reply[FAKE_HEADER_SIZE+sizeof(uint32_t)*3];
	const uint8_t *packet=data;
	size_t count;

	if(!fake||!packet)return EINVAL;
	fake->calls++;
	if(fake->error)return fake->error;
	if(fake->fail_at&&fake->calls==fake->fail_at){
		fake->fail_at=0;
		return fake->fail_error;
	}
	if(length<FAKE_PAYLOAD_OFFSET)return EINVAL;
	count=fake_le32(packet+FAKE_HEADER_SIZE+16);
	if(count>QCOM_SMD_RPM_FAKE_MAX_BYTES)return EMSGSIZE;
	if(FAKE_PAYLOAD_OFFSET+count>length)return EINVAL;
	if(fake->count>=QCOM_SMD_RPM_FAKE_MAX_TRANSFERS)return ENOSPC;
	transfer=&fake->transfers[fake->count];
	if(count)memcpy(fake->data[fake->count],
		packet+FAKE_PAYLOAD_OFFSET,count);
	transfer->state=(int)fake_le32(packet+FAKE_HEADER_SIZE+4);
	transfer->resource_type=fake_le32(packet+FAKE_HEADER_SIZE+8);
	transfer->resource_id=fake_le32(packet+FAKE_HEADER_SIZE+12);
	transfer->count=count;
	transfer->data=fake->data[fake->count];
	fake->count++;
	/* The RPM replies with a single MSG_ID acknowledgement. */
	fake_put32(reply+0,FAKE_SERVICE_TYPE);
	fake_put32(reply+4,sizeof(uint32_t)*3);
	fake_put32(reply+8,FAKE_MSG_TYPE_MSG_ID);
	fake_put32(reply+12,sizeof(uint32_t));
	fake_put32(reply+16,fake_le32(packet+FAKE_HEADER_SIZE));
	qcom_smd_rpm_test_receive(rpm,reply,sizeof(reply));
	return 0;
}

static const qcom_smd_rpm_transport_ops fake_transport_ops={
	.send=fake_send,
};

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
	fake->rpm=qcom_smd_rpm_create(&fake->provider,&fake_transport_ops,fake);
	if(!fake->rpm)return ENOMEM;
	registry[slot]=fake;
	return 0;
}

void qcom_smd_rpm_fake_cleanup(qcom_smd_rpm_fake *fake)
{
	if(!fake)return;
	for(unsigned int i=0;i<FAKE_REGISTRY;i++)
		if(registry[i]==fake)registry[i]=NULL;
	qcom_smd_rpm_destroy(fake->rpm);
	fake->rpm=NULL;
}

void qcom_smd_rpm_fake_reset(qcom_smd_rpm_fake *fake)
{
	if(!fake)return;
	fake->error=0;
	fake->count=0;
	fake->calls=0;
	fake->fail_at=0;
	fake->fail_error=0;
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

void qcom_smd_rpm_fake_fail_once(qcom_smd_rpm_fake *fake,
	unsigned int call,int error)
{
	if(!fake)return;
	fake->calls=0;
	fake->fail_at=call;
	fake->fail_error=error;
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
