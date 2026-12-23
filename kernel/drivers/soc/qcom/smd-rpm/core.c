/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM-SMD client, adapted from Linux drivers/soc/qcom/smd-rpm.c.
 */

#define TAG "qcom-smd-rpm"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/cmdline.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include"../../../power/regulator/qcom/qcom-smd-regulator/smd-regulator.h"
#include"../../../power/pmdomain/qcom-rpmpd/rpmpd.h"
#include"smd-rpm.h"

#define RPM_REQUEST_TIMEOUT_MS 5000U
#define RPM_MAX_PACKET 256U
#define RPM_SERVICE_TYPE_REQUEST 0x00716572U
#define RPM_MSG_TYPE_ERR 0x00727265U
#define RPM_MSG_TYPE_MSG_ID 0x2367736dU
#define RPM_ALIGN(value) (((size_t)(value)+3U)&~(size_t)3U)
#define RPM_RESOURCE_SMPE 0x65706d73U
#define RPM_RESOURCE_LDOE 0x656f646cU

typedef struct __attribute__((packed)) qcom_rpm_header{
	uint32_t service_type;
	uint32_t length;
}qcom_rpm_header;

typedef struct __attribute__((packed)) qcom_rpm_request{
	uint32_t msg_id;
	uint32_t flags;
	uint32_t type;
	uint32_t id;
	uint32_t data_len;
}qcom_rpm_request;

typedef struct __attribute__((packed)) qcom_rpm_message{
	uint32_t msg_type;
	uint32_t length;
	uint32_t msg_id;
}qcom_rpm_message;

struct qcom_smd_rpm{
	device*owner;
	const qcom_smd_rpm_transport_ops*ops;
	void*private;
	mutex lock;
	completion ack;
	uint32_t pending_msg_id;
	int ack_status;
	uint64_t timeout_ms;
	unsigned refs;
	unsigned fail_claim_alloc_countdown;
	bool online;
	bool regulator_read_only;
	bool fail_claim_alloc;
	struct qcom_smd_rpm*next;
};

static spinlock rpm_lock=spinlock_initiator;
static struct qcom_smd_rpm*rpms;
static unsigned rpm_live_count;
static uint32_t rpm_next_msg_id=1;
static bool rpm_regulator_read_only;

REGISTER_EARLY_CMDLINE(rpm_regulator_read_only){
	.key="qcom_smd_rpm.regulator_read_only=",
	.type=cmd_cb_bool,
	.target.boolean=&rpm_regulator_read_only,
	.val_len=sizeof(rpm_regulator_read_only),
};

static bool rpm_regulator_resource(uint32_t type){
	switch(type){
		case SMD_REG_RESOURCE_SMPA:
		case SMD_REG_RESOURCE_SMPB:
		case RPM_RESOURCE_SMPE:
		case SMD_REG_RESOURCE_LDOA:
		case SMD_REG_RESOURCE_LDOB:
		case RPM_RESOURCE_LDOE:
		case SMD_REG_RESOURCE_VSA:
		case SMD_REG_RESOURCE_BOBB:
		case SMD_REG_RESOURCE_RWCX:
		case SMD_REG_RESOURCE_RWMX:
		case SMD_REG_RESOURCE_RWLC:
		case SMD_REG_RESOURCE_RWLM:
		case RPMPD_RWSC:
		case RPMPD_RWSM:
		case RPMPD_RWGX:
			return true;
		default:return false;
	}
}

typedef struct rpm_claim{
	struct qcom_smd_rpm*rpm;
	uint32_t type;
	uint32_t id;
	uint32_t key;
	void*owner;
	struct rpm_claim*next;
}rpm_claim;

static spinlock rpm_claim_lock=spinlock_initiator;
static rpm_claim*rpm_claims;
static unsigned rpm_claim_count;

static void rpm_claim_free(rpm_claim*claim){
	if(!claim)return;
	free(claim);
	__atomic_sub_fetch(&rpm_claim_count,1,__ATOMIC_RELAXED);
}

static void rpm_release_claims(struct qcom_smd_rpm*rpm,void*owner){
	rpm_claim*released=NULL;
	spinlock_lock(&rpm_claim_lock);
	for(rpm_claim**at=&rpm_claims;*at;){
		rpm_claim*claim=*at;
		if(claim->rpm!=rpm||(owner&&claim->owner!=owner)){
			at=&claim->next;
			continue;
		}
		*at=claim->next;
		claim->next=released;
		released=claim;
	}
	spinlock_unlock(&rpm_claim_lock);
	while(released){
		rpm_claim*claim=released;
		released=claim->next;
		rpm_claim_free(claim);
	}
}

static uint32_t rpm_le32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static bool rpm_service_node(fdt tree,int node){
	return fdt_stringlist_search(tree,node,"qcom,smd-channels","rpm_requests")>=0||
		fdt_stringlist_search(tree,node,"qcom,glink-channels","rpm_requests")>=0||
		(fdt_stringlist_search(tree,node,"rpm-channel-name","rpm_requests")>=0&&
		fdt_stringlist_search(tree,node,"qcom,glink-edge","rpm")>=0);
}

static bool rpm_owner_match(device*child,device*owner){
	fdt tree=of_node_get_fdt(&child->of);
	if(tree&&tree==of_node_get_fdt(&owner->of)&&owner->of.node>=0){
		for(int node=child->of.node;node>=0;node=fdt_parent_offset(tree,node)){
			if(node==owner->of.node)return true;
			if(rpm_service_node(tree,node))return false;
		}
		if(!rpm_service_node(tree,owner->of.node))return false;
		for(int node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
			if(node==owner->of.node||!rpm_service_node(tree,node))continue;
			int ancestor=node;
			for(;ancestor>=0;ancestor=fdt_parent_offset(tree,ancestor)){
				of_node candidate={.fdt=&tree,.node=ancestor};
				if(!of_is_enabled(&candidate))break;
			}
			if(ancestor<0)return false;
		}
		return true;
	}
	for(device*dev=child;dev;dev=dev->parent)
		if(dev==owner)return true;
	return false;
}

struct qcom_smd_rpm *qcom_smd_rpm_create(
	device*owner,const qcom_smd_rpm_transport_ops*ops,void*private
){
	struct qcom_smd_rpm*rpm;

	if(unlikely(!owner||!ops||!ops->send))return NULL;
	if(!(rpm=zalloc(sizeof(*rpm))))return NULL;
	rpm->owner=owner;
	rpm->ops=ops;
	rpm->private=private;
	rpm->timeout_ms=RPM_REQUEST_TIMEOUT_MS;
	rpm->refs=1;
	rpm->online=true;
	rpm->regulator_read_only=rpm_regulator_read_only;
	if(rpm->regulator_read_only)
		dev_warn(owner,"RPM regulator writes blocked by command line");
	mutex_init(&rpm->lock,"qcom-smd-rpm");
	completion_init(&rpm->ack,"qcom-smd-rpm-ack");
	spinlock_lock(&rpm_lock);
	rpm->next=rpms;
	rpms=rpm;
	rpm_live_count++;
	spinlock_unlock(&rpm_lock);
	return rpm;
}

void qcom_smd_rpm_destroy(struct qcom_smd_rpm*rpm){
	struct qcom_smd_rpm**at;

	if(unlikely(!rpm))return;
	spinlock_lock(&rpm_lock);
	for(at=&rpms;*at&&*at!=rpm;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&rpm_lock);
		return;
	}
	*at=rpm->next;
	spinlock_lock(&rpm->ack.lock);
	rpm->online=false;
	rpm->ack_status=ENODEV;
	spinlock_unlock(&rpm->ack.lock);
	spinlock_unlock(&rpm_lock);
	/* A destroyed transport must not leave claims behind for a reused handle. */
	rpm_release_claims(rpm,NULL);
	complete_all(&rpm->ack);
	(void)mutex_lock_uninterruptible(&rpm->lock);
	rpm->private=NULL;
	rpm->ops=NULL;
	mutex_unlock(&rpm->lock);
	qcom_smd_rpm_put(rpm);
}

unsigned qcom_smd_rpm_test_live_count(void){
	unsigned count;
	spinlock_lock(&rpm_lock);
	count=rpm_live_count;
	spinlock_unlock(&rpm_lock);
	return count;
}

unsigned qcom_smd_rpm_test_claim_count(void){
	return __atomic_load_n(&rpm_claim_count,__ATOMIC_RELAXED);
}

/* Call at quiescent test boundaries, after pending allocations/frees finish. */
bool qcom_smd_rpm_test_claim_invariant(void){
	unsigned count=0,allocated;
	bool valid=true;
	spinlock_lock(&rpm_lock);
	spinlock_lock(&rpm_claim_lock);
	allocated=qcom_smd_rpm_test_claim_count();
	for(rpm_claim*claim=rpm_claims;claim;claim=claim->next){
		struct qcom_smd_rpm*rpm;
		for(rpm=rpms;rpm&&rpm!=claim->rpm;rpm=rpm->next);
		if(!claim->owner||!rpm||++count>allocated){
			valid=false;
			break;
		}
	}
	spinlock_unlock(&rpm_claim_lock);
	spinlock_unlock(&rpm_lock);
	return valid&&count==allocated;
}

void qcom_smd_rpm_test_fail_claim_alloc(struct qcom_smd_rpm*rpm){
	if(rpm)__atomic_store_n(&rpm->fail_claim_alloc,true,__ATOMIC_RELAXED);
}

void qcom_smd_rpm_test_fail_claim_alloc_after(
	struct qcom_smd_rpm*rpm,unsigned successful_allocations
){
	if(rpm)__atomic_store_n(&rpm->fail_claim_alloc_countdown,
		successful_allocations+1U,__ATOMIC_RELAXED);
}

static bool rpm_claim_alloc_should_fail(struct qcom_smd_rpm*rpm){
	unsigned count=__atomic_load_n(&rpm->fail_claim_alloc_countdown,__ATOMIC_RELAXED);
	while(count){
		unsigned remaining=count-1U;
		if(__atomic_compare_exchange_n(&rpm->fail_claim_alloc_countdown,
			&count,remaining,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))
			return remaining==0;
	}
	return false;
}

void *qcom_smd_rpm_private(struct qcom_smd_rpm*rpm){
	return rpm?rpm->private:NULL;
}

void qcom_smd_rpm_test_set_timeout(struct qcom_smd_rpm*rpm,uint64_t timeout_ms){
	if(rpm&&timeout_ms)rpm->timeout_ms=timeout_ms;
}

void qcom_smd_rpm_test_set_regulator_read_only(struct qcom_smd_rpm*rpm,bool enabled){
	if(rpm)rpm->regulator_read_only=enabled;
}

uint32_t qcom_smd_rpm_test_pending(struct qcom_smd_rpm*rpm){
	return rpm?rpm->pending_msg_id:0;
}

/* Returns the on-wire message size, or 0 when the message does not fit. */
static size_t rpm_message_size(const uint8_t*buf,const uint8_t*end){
	const qcom_rpm_message*msg=(const qcom_rpm_message*)buf;
	size_t available=(size_t)(end-buf);
	size_t size;

	if(available<sizeof(*msg))return 0;
	size=sizeof(uint32_t)*2U+(size_t)rpm_le32(msg->length);
	if(size>available)return 0;
	return RPM_ALIGN(size);
}

static int rpm_message_status(const qcom_rpm_message*msg,size_t size,uint32_t*pending){
	uint32_t length=rpm_le32(msg->length);
	char text[32];

	if(rpm_le32(msg->msg_type)==RPM_MSG_TYPE_MSG_ID){
		if(length<sizeof(uint32_t)||size<sizeof(*msg))return -1;
		if(rpm_le32(msg->msg_id)!=*pending)return -1;
		return 0;
	}
	if(rpm_le32(msg->msg_type)!=RPM_MSG_TYPE_ERR)return -1;
	memzero(text,sizeof(text));
	memcpy(text,(const uint8_t*)msg+sizeof(uint32_t)*2U,
	       MIN((size_t)length,sizeof(text)-1U));
	return !strcmp(text,"resource does not exist")?ENXIO:EINVAL;
}

void qcom_smd_rpm_test_receive(struct qcom_smd_rpm*rpm,const void*data,size_t length){
	const qcom_rpm_header*hdr=data;
	const uint8_t*buf,*end;
	size_t header_length,message_size;
	uint32_t pending;
	int status;

	if(unlikely(!rpm||!data||length<sizeof(*hdr)))return;
	if(rpm_le32(hdr->service_type)!=RPM_SERVICE_TYPE_REQUEST)return;
	header_length=rpm_le32(hdr->length);
	if(header_length<sizeof(qcom_rpm_message)||
	   length<sizeof(*hdr)+header_length)return;
	buf=(const uint8_t*)data+sizeof(*hdr);
	end=buf+header_length;
	spinlock_lock(&rpm->ack.lock);
	pending=rpm->pending_msg_id;
	spinlock_unlock(&rpm->ack.lock);
	if(!pending)return;
	while(buf<end){
		const qcom_rpm_message*msg=(const qcom_rpm_message*)buf;
		if(!(message_size=rpm_message_size(buf,end)))return;
		status=rpm_message_status(msg,message_size,&pending);
		if(status>=0){
			spinlock_lock(&rpm->ack.lock);
			if(rpm->online&&rpm->pending_msg_id==pending){
				rpm->ack_status=status;
				spinlock_unlock(&rpm->ack.lock);
				complete(&rpm->ack);
				return;
			}
			spinlock_unlock(&rpm->ack.lock);
			return;
		}
		buf+=message_size;
	}
}

int qcom_rpm_smd_write(
	struct qcom_smd_rpm*rpm,int state,
	uint32_t resource_type,uint32_t resource_id,
	const void*buf,size_t count
){
	qcom_rpm_header*hdr;
	qcom_rpm_request*req;
	uint8_t packet[RPM_MAX_PACKET];
	size_t size=sizeof(*hdr)+sizeof(*req)+count;
	uint32_t msg_id;
	uint32_t key=0,value=0;
	int r;

	if(unlikely(!rpm||(!buf&&count)))return EINVAL;
	if(state!=QCOM_SMD_RPM_ACTIVE_STATE&&state!=QCOM_SMD_RPM_SLEEP_STATE)
		return EINVAL;
	/* SMD packets to the RPM may not exceed 256 bytes. */
	if(size>=RPM_MAX_PACKET)return EMSGSIZE;
	if(rpm->regulator_read_only&&rpm_regulator_resource(resource_type))return EROFS;
	spinlock_lock(&rpm_lock);
	rpm->refs++;
	spinlock_unlock(&rpm_lock);
	if((r=mutex_lock(&rpm->lock))!=0){
		qcom_smd_rpm_put(rpm);
		return r;
	}
	msg_id=__atomic_fetch_add(&rpm_next_msg_id,1,__ATOMIC_RELAXED);
	if(!msg_id)msg_id=__atomic_fetch_add(&rpm_next_msg_id,1,__ATOMIC_RELAXED);
	spinlock_lock(&rpm->ack.lock);
	if(!rpm->online){
		spinlock_unlock(&rpm->ack.lock);
		r=ENODEV;
		goto out;
	}
	rpm->pending_msg_id=msg_id;
	rpm->ack_status=0;
	rpm->ack.done=0;
	rpm->ack.all=false;
	spinlock_unlock(&rpm->ack.lock);
	hdr=(qcom_rpm_header*)packet;
	req=(qcom_rpm_request*)(packet+sizeof(*hdr));
	hdr->service_type=rpm_le32(RPM_SERVICE_TYPE_REQUEST);
	hdr->length=rpm_le32((uint32_t)sizeof(*req)+count);
	req->msg_id=rpm_le32(msg_id);
	req->flags=rpm_le32((uint32_t)state);
	req->type=rpm_le32(resource_type);
	req->id=rpm_le32(resource_id);
	req->data_len=rpm_le32((uint32_t)count);
	if(count)memcpy(packet+sizeof(*hdr)+sizeof(*req),buf,count);
	if(count>=3U*sizeof(uint32_t)){
		memcpy(&key,buf,sizeof(key));
		memcpy(&value,(const uint8_t*)buf+2U*sizeof(uint32_t),sizeof(value));
	}
	device_trace_probe_printf(rpm->owner,
		"RPM request %u: type=%#x id=%u state=%d bytes=%zu key=%#x value=%u send begin",
		msg_id,resource_type,resource_id,state,count,rpm_le32(key),rpm_le32(value));
	if((r=rpm->ops->send(rpm,packet,size))==0){
		device_trace_probe_printf(rpm->owner,
			"RPM request %u: send complete, waiting for ACK",msg_id);
		r=wait_for_completion_timeout(&rpm->ack,rpm->timeout_ms);
		if(!r){
			spinlock_lock(&rpm->ack.lock);
			r=rpm->ack_status;
			spinlock_unlock(&rpm->ack.lock);
		}
	}
	device_trace_probe_printf(rpm->owner,"RPM request %u: result %d",msg_id,r);
	spinlock_lock(&rpm->ack.lock);
	rpm->pending_msg_id=0;
	spinlock_unlock(&rpm->ack.lock);
out:
	mutex_unlock(&rpm->lock);
	qcom_smd_rpm_put(rpm);
	return r;
}

struct qcom_smd_rpm *qcom_smd_rpm_get(device*child){
	struct qcom_smd_rpm*rpm;

	if(unlikely(!child)){
		errno=EINVAL;
		return NULL;
	}
	spinlock_lock(&rpm_lock);
	for(rpm=rpms;rpm;rpm=rpm->next)
		if(rpm->online&&rpm_owner_match(child,rpm->owner))break;
	if(rpm)rpm->refs++;
	spinlock_unlock(&rpm_lock);
	if(!rpm)errno=ENODEV;
	return rpm;
}

void qcom_smd_rpm_put(struct qcom_smd_rpm*rpm){
	bool release=false;
	if(unlikely(!rpm))return;
	spinlock_lock(&rpm_lock);
	if(rpm->refs&&!--rpm->refs){
		rpm_live_count--;
		release=true;
	}
	spinlock_unlock(&rpm_lock);
	if(release)free(rpm);
}

/* Kernel providers claim DT resource keys, so the DT bounds this set, not user input. */
int qcom_smd_rpm_claim_key(
	struct qcom_smd_rpm*rpm,uint32_t type,uint32_t id,uint32_t key,void*owner
){
	rpm_claim*new_claim;
	int r=0;

	if(unlikely(!rpm||!owner))RET(EINVAL);
	if(__atomic_exchange_n(&rpm->fail_claim_alloc,false,__ATOMIC_RELAXED)||
	   rpm_claim_alloc_should_fail(rpm))RET(ENOMEM);
	if(!(new_claim=zalloc(sizeof(*new_claim))))RET(ENOMEM);
	__atomic_add_fetch(&rpm_claim_count,1,__ATOMIC_RELAXED);
	spinlock_lock(&rpm_lock);
	if(!rpm->online){
		spinlock_unlock(&rpm_lock);
		rpm_claim_free(new_claim);
		return ENODEV;
	}
	spinlock_lock(&rpm_claim_lock);
	for(rpm_claim*claim=rpm_claims;claim;claim=claim->next){
		if(claim->rpm!=rpm||claim->type!=type||claim->id!=id||
		   claim->key!=key)continue;
		/* A provider registering two voters on its own key is fine. */
		r=claim->owner==owner?0:EEXIST;
		goto out;
	}
	*new_claim=(rpm_claim){
		.rpm=rpm,.type=type,.id=id,.key=key,.owner=owner,.next=rpm_claims,
	};
	rpm_claims=new_claim;
	new_claim=NULL;
out:
	spinlock_unlock(&rpm_claim_lock);
	spinlock_unlock(&rpm_lock);
	rpm_claim_free(new_claim);
	if(r==EEXIST)log_error(
		"RPM resource %08x/%u key %08x is already owned",
		type,id,key
	);
	return r;
}

void qcom_smd_rpm_release_key(
	struct qcom_smd_rpm*rpm,uint32_t type,uint32_t id,uint32_t key,void*owner
){
	rpm_claim*released=NULL;
	if(unlikely(!rpm||!owner))return;
	spinlock_lock(&rpm_claim_lock);
	for(rpm_claim**at=&rpm_claims;*at;at=&(*at)->next){
		rpm_claim*claim=*at;
		if(claim->owner!=owner||claim->rpm!=rpm||claim->type!=type||
		   claim->id!=id||claim->key!=key)continue;
		*at=claim->next;
		released=claim;
		break;
	}
	spinlock_unlock(&rpm_claim_lock);
	rpm_claim_free(released);
}

void qcom_smd_rpm_release_owner(struct qcom_smd_rpm*rpm,void*owner){
	if(unlikely(!rpm||!owner))return;
	rpm_release_claims(rpm,owner);
}
