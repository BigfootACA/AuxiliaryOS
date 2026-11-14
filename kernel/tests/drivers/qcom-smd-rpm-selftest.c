// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-smd-rpm-test"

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
#include<kernel/core/driver.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include"../../drivers/soc/qcom/smd-rpm/smd-rpm.h"
#include"../../drivers/power/pmdomain/qcom-rpmpd/rpmpd.h"
#include"qcom-smd-rpm-fake.h"

#define RPM_TEST_SERVICE_TYPE 0x00716572U
#define RPM_TEST_MSG_TYPE_ERR 0x00727265U
#define RPM_TEST_MSG_TYPE_MSG_ID 0x2367736dU
#define RPM_TEST_ALIGN(v) (((size_t)(v)+3U)&~(size_t)3U)
#define RPM_TEST_MAX 256U
#define RPM_TEST_TIMEOUT_MS 30U
#define RPM_TEST_MAX_PAYLOAD (RPM_TEST_MAX-sizeof(uint32_t)*7U-1U)

static unsigned int rpm_test_passed;
static unsigned int rpm_test_failed;

#define check(condition,what) do{ \
	if(condition)rpm_test_passed++; \
	else{ \
		rpm_test_failed++; \
		log_error("FAIL: %s",what); \
	} \
}while(0)

typedef enum rpm_test_ack{
	RPM_TEST_ACK_NONE,
	RPM_TEST_ACK_SUCCESS,
	RPM_TEST_ACK_STALE_FIRST,
}rpm_test_ack;

typedef struct rpm_test_fixture{
	device provider;
	device child;
	device unrelated;
	struct qcom_smd_rpm *rpm;
	uint8_t packet[RPM_TEST_MAX];
	size_t length;
	unsigned int sends;
	int send_error;
	rpm_test_ack ack;
	uint32_t stale_id;
	uint32_t last_id;
}rpm_test_fixture;

typedef struct rpm_test_call{
	struct qcom_smd_rpm *rpm;
	int state;
	uint32_t type;
	uint32_t id;
	const void *buf;
	size_t count;
	int result;
	bool done;
}rpm_test_call;

static uint32_t rpm_test_le32(const uint8_t *p){
	uint32_t v;
	memcpy(&v,p,sizeof(v));
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	v=__builtin_bswap32(v);
#endif
	return v;
}

static void rpm_test_put32(uint8_t *p,uint32_t v){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	v=__builtin_bswap32(v);
#endif
	memcpy(p,&v,sizeof(v));
}

static size_t rpm_test_reply(
	uint8_t *buf,size_t capacity,uint32_t msg_type,
	uint32_t msg_id,const char *text
){
	size_t length=text?strlen(text):0;
	size_t message=text?RPM_TEST_ALIGN(sizeof(uint32_t)*2U+length):
		sizeof(uint32_t)*3U;
	size_t total=sizeof(uint32_t)*2U+message;

	if(!buf||total>capacity)return 0;
	memset(buf,0,total);
	rpm_test_put32(buf+0,RPM_TEST_SERVICE_TYPE);
	rpm_test_put32(buf+4,(uint32_t)message);
	rpm_test_put32(buf+8,msg_type);
	if(text){
		rpm_test_put32(buf+12,(uint32_t)length);
		memcpy(buf+16,text,length);
	}else{
		rpm_test_put32(buf+12,sizeof(uint32_t));
		rpm_test_put32(buf+16,msg_id);
	}
	return total;
}

static void rpm_test_feed_error(
	struct qcom_smd_rpm *rpm,uint32_t msg_id,const char *text
){
	uint8_t reply[RPM_TEST_MAX];
	size_t length=rpm_test_reply(reply,sizeof(reply),
		RPM_TEST_MSG_TYPE_ERR,msg_id,text);
	if(length)qcom_smd_rpm_test_receive(rpm,reply,length);
}

static int rpm_test_send(struct qcom_smd_rpm *rpm,const void *data,size_t length){
	rpm_test_fixture *fixture=qcom_smd_rpm_private(rpm);
	uint8_t reply[32];
	size_t reply_length;
	uint32_t msg_id=0;

	__atomic_add_fetch(&fixture->sends,1,__ATOMIC_RELAXED);
	if(length<=sizeof(fixture->packet)){
		fixture->length=length;
		memcpy(fixture->packet,data,length);
	}else fixture->length=0;
	if(length>=sizeof(uint32_t)*3U)
		msg_id=rpm_test_le32(fixture->packet+sizeof(uint32_t)*2U);
	fixture->last_id=msg_id;
	if(fixture->send_error)return fixture->send_error;
	if(fixture->ack==RPM_TEST_ACK_STALE_FIRST&&fixture->stale_id)
		rpm_test_feed_error(rpm,fixture->stale_id,"stale error");
	if(fixture->ack==RPM_TEST_ACK_SUCCESS||
	   fixture->ack==RPM_TEST_ACK_STALE_FIRST){
		reply_length=rpm_test_reply(reply,sizeof(reply),
			RPM_TEST_MSG_TYPE_MSG_ID,msg_id,NULL);
		if(reply_length)qcom_smd_rpm_test_receive(rpm,reply,reply_length);
	}
	return 0;
}

static const qcom_smd_rpm_transport_ops rpm_test_transport_ops={
	.send=rpm_test_send,
};

static int rpm_test_create(rpm_test_fixture *fixture,const char *name){
	memset(fixture,0,sizeof(*fixture));
	strncpy(fixture->provider.id,name,sizeof(fixture->provider.id)-1);
	strncpy(fixture->child.id,"rpm-test-child",sizeof(fixture->child.id)-1);
	strncpy(fixture->unrelated.id,"rpm-test-unrelated",
		sizeof(fixture->unrelated.id)-1);
	fixture->child.parent=&fixture->provider;
	fixture->rpm=qcom_smd_rpm_create(
		&fixture->provider,&rpm_test_transport_ops,fixture);
	return fixture->rpm?0:ENOMEM;
}

static int rpm_test_call_worker(void *data){
	rpm_test_call *call=data;
	call->result=qcom_rpm_smd_write(call->rpm,call->state,
		call->type,call->id,call->buf,call->count);
	__atomic_store_n(&call->done,true,__ATOMIC_RELEASE);
	return 0;
}

static task *rpm_test_launch(rpm_test_fixture *fixture,rpm_test_call *call){
	task *worker;
	unsigned int before=__atomic_load_n(&fixture->sends,__ATOMIC_RELAXED);

	call->done=false;
	call->result=INT_MIN;
	worker=task_create_kernel_ex("smd-rpm-write",rpm_test_call_worker,
		call,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return NULL;
	if(task_start(worker)){
		task_free(worker);
		return NULL;
	}
	selftest_wait_loop_state("RPM worker sends a request or completes",
		"sends=%u before=%u done=%u",__atomic_load_n(&fixture->sends,__ATOMIC_RELAXED),
		before,(unsigned)__atomic_load_n(&call->done,__ATOMIC_ACQUIRE)){
		if(__atomic_load_n(&fixture->sends,__ATOMIC_RELAXED)!=before)break;
		if(__atomic_load_n(&call->done,__ATOMIC_ACQUIRE))break;
		task_msleep(1);
	}
	return worker;
}

static int rpm_test_join(task *worker,rpm_test_call *call,int *result){
	int code=-1;

	if(!worker)return -1;
	if(task_join(worker,&code))return -1;
	if(result)*result=call->result;
	return code;
}

static size_t rpm_test_kvp_count(const uint8_t *data,size_t length){
	size_t offset=0;
	unsigned int count=0;

	while(offset+sizeof(uint32_t)*2U<=length){
		uint32_t value_length=rpm_test_le32(data+offset+sizeof(uint32_t));
		if(offset+sizeof(uint32_t)*2U+value_length>length)return 0;
		offset+=sizeof(uint32_t)*2U+value_length;
		count++;
	}
	return offset==length?count:0;
}

static void rpm_test_addressing(void){
	rpm_test_fixture first,second;
	struct qcom_smd_rpm *rpm;

	memset(&first,0,sizeof(first));
	memset(&second,0,sizeof(second));
	strncpy(first.provider.id,"rpm-test-a",sizeof(first.provider.id)-1);
	strncpy(first.child.id,"rpm-test-a-child",sizeof(first.child.id)-1);
	first.child.parent=&first.provider;
	strncpy(second.provider.id,"rpm-test-b",sizeof(second.provider.id)-1);
	strncpy(second.child.id,"rpm-test-b-child",sizeof(second.child.id)-1);
	second.child.parent=&second.provider;
	errno=0;
	check(!qcom_smd_rpm_get(&first.child)&&errno==ENODEV,
		"a child defers until its RPM provider exists");
	check(!qcom_smd_rpm_get(NULL)&&errno==EINVAL,
		"a missing child is rejected");
	check(rpm_test_create(&first,"rpm-test-a")==0&&
	      rpm_test_create(&second,"rpm-test-b")==0,
		"create two independent RPM instances");
	rpm=qcom_smd_rpm_get(&first.child);
	check(rpm==first.rpm,"a descendant resolves its provider");
	if(rpm)qcom_smd_rpm_put(rpm);
	rpm=qcom_smd_rpm_get(&second.child);
	check(rpm==second.rpm&&rpm!=first.rpm,
		"a second endpoint has a distinct handle");
	if(rpm)qcom_smd_rpm_put(rpm);
	errno=0;
	check(!qcom_smd_rpm_get(&first.unrelated)&&errno==ENODEV,
		"an unrelated device does not resolve a provider");
	qcom_smd_rpm_destroy(second.rpm);
	second.rpm=NULL;
	qcom_smd_rpm_destroy(first.rpm);
	first.rpm=NULL;
	errno=0;
	check(!qcom_smd_rpm_get(&first.child)&&errno==ENODEV,
		"a destroyed provider stops resolving its children");
}

static void rpm_test_of_addressing(void){
	static rpm_test_fixture first,second;
	uint8_t blob[1024];
	fdt tree=blob;
	struct qcom_smd_rpm*rpm;
	int node;
	check(!fdt_create_empty_tree(tree,sizeof(blob)),"create the RPM topology");
	node=fdt_add_subnode(tree,0,"rpm-a");
	check(node>=0&&fdt_add_subnode(tree,node,"regulators")>=0,
		"create the first RPM resource subtree");
	node=fdt_add_subnode(tree,0,"rpm-b");
	check(node>=0&&fdt_add_subnode(tree,node,"regulators")>=0,
		"create a separate RPM resource subtree");
	check(!rpm_test_create(&first,"rpm-test-of-a")&&
		!rpm_test_create(&second,"rpm-test-of-b"),"create both OF transports");
	first.provider.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/rpm-a")};
	second.provider.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/rpm-b")};
	first.child.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/rpm-a/regulators")};
	second.child.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/rpm-b/regulators")};
	first.child.parent=second.child.parent=&first.unrelated;
	rpm=qcom_smd_rpm_get(&first.child);
	check(rpm&&rpm==first.rpm,"resolve an RPM child whose device parent skips the channel");
	qcom_smd_rpm_put(rpm);
	rpm=qcom_smd_rpm_get(&second.child);
	check(rpm&&rpm==second.rpm,"isolate sibling channels under the same device parent");
	qcom_smd_rpm_put(rpm);
	first.child.parent=&second.provider;
	rpm=qcom_smd_rpm_get(&first.child);
	check(rpm&&rpm==first.rpm,"OF ancestry takes precedence over an unrelated device parent");
	qcom_smd_rpm_put(rpm);
	qcom_smd_rpm_destroy(first.rpm);
	errno=0;
	rpm=qcom_smd_rpm_get(&first.child);
	check(!rpm&&errno==ENODEV,"a missing OF transport never resolves a sibling channel");
	qcom_smd_rpm_put(rpm);
	qcom_smd_rpm_destroy(second.rpm);
}

static void rpm_test_wire(void){
	static const uint8_t clock_payload[12]={
		0x63,0x6c,0x6b,0x00,0x04,0x00,0x00,0x00,0x06,0x00,0x00,0x00,
	};
	static const uint8_t empty[1]={0};
	rpm_test_fixture fixture;
	uint32_t first_id;
	int r;

	check(rpm_test_create(&fixture,"rpm-test-wire")==0,
		"create the protocol fixture");
	if(!fixture.rpm)return;
	qcom_smd_rpm_test_set_timeout(fixture.rpm,RPM_TEST_TIMEOUT_MS);
	fixture.ack=RPM_TEST_ACK_SUCCESS;
	check(qcom_rpm_smd_write(NULL,QCOM_SMD_RPM_ACTIVE_STATE,0,0,
	      empty,0)==EINVAL,
		"a missing handle is rejected");
	check(qcom_rpm_smd_write(fixture.rpm,2,0,0,empty,0)==EINVAL,
		"an invalid state is rejected");
	check(qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,0,0,
	      NULL,1)==EINVAL,
		"a missing payload is rejected");
	check(qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
	      0x636c6b00U,0,clock_payload,sizeof(clock_payload))==0,
		"an active clock vote is acknowledged");
	check(fixture.length==sizeof(uint32_t)*7U+sizeof(clock_payload),
		"the request carries an eight-byte header and twenty-byte body");
	check(rpm_test_le32(fixture.packet+0)==RPM_TEST_SERVICE_TYPE&&
	      rpm_test_le32(fixture.packet+4)==
		sizeof(uint32_t)*5U+sizeof(clock_payload),
		"the request header describes one clock KVP");
	check(fixture.last_id!=0&&
	      rpm_test_le32(fixture.packet+8)==fixture.last_id,
		"the request carries a message id");
	check(rpm_test_le32(fixture.packet+12)==QCOM_SMD_RPM_ACTIVE_STATE&&
	      rpm_test_le32(fixture.packet+16)==0x636c6b00U&&
	      rpm_test_le32(fixture.packet+20)==0&&
	      rpm_test_le32(fixture.packet+24)==sizeof(clock_payload),
		"the request carries state, type, id and length");
	check(!memcmp(fixture.packet+28,clock_payload,sizeof(clock_payload)),
		"the clock payload is copied byte for byte");
	check(rpm_test_kvp_count(fixture.packet+28,sizeof(clock_payload))==1,
		"a twelve-byte clock payload is one KVP, not twelve commands");
	first_id=fixture.last_id;
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_SLEEP_STATE,
		0x636c6b00U,1,clock_payload,sizeof(clock_payload));
	check(r==0&&rpm_test_le32(fixture.packet+12)==QCOM_SMD_RPM_SLEEP_STATE,
		"a sleep vote uses state one");
	check(fixture.last_id!=first_id,
		"each request takes a new message id");
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		0x636c6b00U,0,NULL,0);
	check(r==0&&rpm_test_le32(fixture.packet+24)==0,
		"an empty payload is allowed");
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		0x636c6b00U,0,clock_payload,RPM_TEST_MAX_PAYLOAD);
	check(r==0&&fixture.length==RPM_TEST_MAX-1U,
		"a 227-byte payload fits below the 256-byte limit");
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		0x636c6b00U,0,clock_payload,RPM_TEST_MAX_PAYLOAD+1U);
	check(r==EMSGSIZE,"a 256-byte packet is rejected");
	fixture.send_error=EIO;
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		0x636c6b00U,0,clock_payload,sizeof(clock_payload));
	check(r==EIO,"a transport send error is returned");
	fixture.send_error=0;
	qcom_smd_rpm_destroy(fixture.rpm);
}

static void rpm_test_timeouts(void){
	rpm_test_fixture fixture;
	rpm_test_call call={
		.state=QCOM_SMD_RPM_ACTIVE_STATE,.type=0x636c6b00U,
		.buf="x",.count=1,
	};
	uint8_t packet[32];
	task *worker;
	uint32_t stale_id;
	int r,code;

	check(rpm_test_create(&fixture,"rpm-test-timeout")==0,
		"create the timeout fixture");
	if(!fixture.rpm)return;
	qcom_smd_rpm_test_set_timeout(fixture.rpm,RPM_TEST_TIMEOUT_MS);
	fixture.ack=RPM_TEST_ACK_NONE;
	call.rpm=fixture.rpm;
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		0x636c6b00U,0,"x",1);
	check(r==ETIMEDOUT&&qcom_smd_rpm_test_pending(fixture.rpm)==0,
		"an unanswered request times out and clears its id");
	stale_id=fixture.last_id;
	fixture.ack=RPM_TEST_ACK_STALE_FIRST;
	fixture.stale_id=stale_id;
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		0x636c6b00U,0,"x",1);
	check(r==0,"an acknowledgement older than the request is ignored");
	fixture.ack=RPM_TEST_ACK_NONE;
	fixture.stale_id=0;
	rpm_test_feed_error(fixture.rpm,stale_id,"stale error");
	check(qcom_smd_rpm_test_pending(fixture.rpm)==0,
		"an acknowledgement with no request is ignored");
	fixture.ack=RPM_TEST_ACK_SUCCESS;
	r=qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		0x636c6b00U,0,"x",1);
	check(r==0,"a request after duplicate acknowledgements still completes");
	fixture.ack=RPM_TEST_ACK_NONE;

	/* Header shorter than the fixed message header. */
	memset(packet,0,sizeof(packet));
	rpm_test_put32(packet+0,RPM_TEST_SERVICE_TYPE);
	rpm_test_put32(packet+4,8);
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,packet,8);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==ETIMEDOUT,
		"a short message header is ignored");

	/* Header length exceeding the received buffer. */
	memset(packet,0,sizeof(packet));
	rpm_test_put32(packet+0,RPM_TEST_SERVICE_TYPE);
	rpm_test_put32(packet+4,64);
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,packet,20);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==ETIMEDOUT,
		"an oversized header length is ignored");

	/* Unknown service type. */
	memset(packet,0,sizeof(packet));
	rpm_test_put32(packet+0,0xdeadbeef);
	rpm_test_put32(packet+4,12);
	rpm_test_put32(packet+8,RPM_TEST_MSG_TYPE_MSG_ID);
	rpm_test_put32(packet+12,4);
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,packet,20);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==ETIMEDOUT,
		"a message for another service is ignored");

	/* Message length overflowing the received buffer. */
	memset(packet,0,sizeof(packet));
	rpm_test_put32(packet+0,RPM_TEST_SERVICE_TYPE);
	rpm_test_put32(packet+4,12);
	rpm_test_put32(packet+8,RPM_TEST_MSG_TYPE_MSG_ID);
	rpm_test_put32(packet+12,0xffffffffU);
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,packet,20);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==ETIMEDOUT,
		"an overflowing message length is ignored");

	/* Message length below the message-id payload. */
	memset(packet,0,sizeof(packet));
	rpm_test_put32(packet+0,RPM_TEST_SERVICE_TYPE);
	rpm_test_put32(packet+4,12);
	rpm_test_put32(packet+8,RPM_TEST_MSG_TYPE_MSG_ID);
	rpm_test_put32(packet+12,0);
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,packet,20);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==ETIMEDOUT,
		"a zero-length message id is ignored");

	/* Truncated receive buffer. */
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,packet,3);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==ETIMEDOUT,
		"a truncated receive buffer is ignored");

	qcom_smd_rpm_destroy(fixture.rpm);
}

static void rpm_test_errors(void){
	rpm_test_fixture fixture;
	rpm_test_call call={
		.state=QCOM_SMD_RPM_ACTIVE_STATE,.type=0x636c6b00U,
		.buf="x",.count=1,
	};
	uint8_t reply[RPM_TEST_MAX];
	size_t length;
	unsigned int before;
	task *worker;
	int r,code;

	check(rpm_test_create(&fixture,"rpm-test-errors")==0,
		"create the acknowledgement fixture");
	if(!fixture.rpm)return;
	qcom_smd_rpm_test_set_timeout(fixture.rpm,RPM_TEST_TIMEOUT_MS);
	call.rpm=fixture.rpm;
	fixture.ack=RPM_TEST_ACK_NONE;

	worker=rpm_test_launch(&fixture,&call);
	rpm_test_feed_error(fixture.rpm,fixture.last_id,
		"resource does not exist");
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==ENXIO,
		"an absent resource maps to ENXIO");

	worker=rpm_test_launch(&fixture,&call);
	rpm_test_feed_error(fixture.rpm,fixture.last_id,"invalid resource");
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==EINVAL,
		"another RPM error maps to EINVAL");

	/* The error text is not NUL-terminated inside its declared length. */
	memset(reply,0,sizeof(reply));
	length=RPM_TEST_ALIGN(sizeof(uint32_t)*2U+40U);
	rpm_test_put32(reply+0,RPM_TEST_SERVICE_TYPE);
	rpm_test_put32(reply+4,(uint32_t)length);
	rpm_test_put32(reply+8,RPM_TEST_MSG_TYPE_ERR);
	rpm_test_put32(reply+12,40);
	memset(reply+16,'x',40);
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,reply,8+length);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==EINVAL,
		"an unterminated error string cannot read past its message");

	/* A short error string is bounded by its declared length. */
	memset(reply,0,sizeof(reply));
	length=RPM_TEST_ALIGN(sizeof(uint32_t)*2U+3U);
	rpm_test_put32(reply+0,RPM_TEST_SERVICE_TYPE);
	rpm_test_put32(reply+4,(uint32_t)length);
	rpm_test_put32(reply+8,RPM_TEST_MSG_TYPE_ERR);
	rpm_test_put32(reply+12,3);
	memcpy(reply+16,"abc",3);
	worker=rpm_test_launch(&fixture,&call);
	qcom_smd_rpm_test_receive(fixture.rpm,reply,8+length);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==EINVAL,
		"a truncated error string cannot overrun its message");

	before=fixture.sends;
	check(qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
	      0x636c6b00U,0,"x",1)==ETIMEDOUT&&
	      fixture.sends==before+1,
		"an error-free request without an acknowledgement still times out");
	qcom_smd_rpm_destroy(fixture.rpm);
}

static void rpm_test_isolation(void){
	rpm_test_fixture first,second;
	rpm_test_call call={
		.state=QCOM_SMD_RPM_ACTIVE_STATE,.type=0x636c6b00U,
		.buf="x",.count=1,
	};
	uint8_t reply[32];
	size_t length;
	task *worker;
	int r,code;

	check(rpm_test_create(&first,"rpm-test-iso-a")==0&&
	      rpm_test_create(&second,"rpm-test-iso-b")==0,
		"create two endpoints for isolation");
	if(!first.rpm||!second.rpm)return;
	qcom_smd_rpm_test_set_timeout(first.rpm,RPM_TEST_TIMEOUT_MS);
	qcom_smd_rpm_test_set_timeout(second.rpm,RPM_TEST_TIMEOUT_MS);
	first.ack=RPM_TEST_ACK_NONE;
	second.ack=RPM_TEST_ACK_NONE;
	call.rpm=second.rpm;
	worker=rpm_test_launch(&second,&call);
	length=rpm_test_reply(reply,sizeof(reply),
		RPM_TEST_MSG_TYPE_MSG_ID,second.last_id,NULL);
	if(length)qcom_smd_rpm_test_receive(first.rpm,reply,length);
	task_msleep(5);
	check(!__atomic_load_n(&call.done,__ATOMIC_ACQUIRE),
		"an acknowledgement delivered to another endpoint does nothing");
	if(length)qcom_smd_rpm_test_receive(second.rpm,reply,length);
	code=rpm_test_join(worker,&call,&r);
	check(code==0&&r==0,
		"the owning endpoint completes from its own acknowledgement");
	qcom_smd_rpm_destroy(second.rpm);
	qcom_smd_rpm_destroy(first.rpm);
}

static void rpm_test_destroy_held(void){
	rpm_test_fixture fixture;
	struct qcom_smd_rpm*first,*second;
	rpm_test_call call={
		.state=QCOM_SMD_RPM_ACTIVE_STATE,.type=0x636c6b00U,
		.buf="x",.count=1,
	};
	unsigned baseline=qcom_smd_rpm_test_live_count();
	unsigned sends;
	task*worker;
	int result=INT_MIN;

	check(rpm_test_create(&fixture,"rpm-test-unbind")==0,
		"create the held-handle unbind fixture");
	if(!fixture.rpm)return;
	first=qcom_smd_rpm_get(&fixture.child);
	second=qcom_smd_rpm_get(&fixture.child);
	check(first&&second,"hold two client references across unbind");
	fixture.ack=RPM_TEST_ACK_NONE;
	call.rpm=fixture.rpm;
	worker=rpm_test_launch(&fixture,&call);
	check(worker&&fixture.sends==1&&
	      !__atomic_load_n(&call.done,__ATOMIC_ACQUIRE),
		"leave a request waiting for ACK during unbind");
	qcom_smd_rpm_destroy(fixture.rpm);
	fixture.rpm=NULL;
	check(rpm_test_join(worker,&call,&result)==0&&result==ENODEV,
		"unbind wakes the pending request with ENODEV");
	check(!qcom_smd_rpm_get(&fixture.child)&&errno==ENODEV&&
	      qcom_smd_rpm_test_live_count()==baseline+1,
		"unbind removes discovery while references keep the handle alive");
	sends=fixture.sends;
	check(first&&qcom_rpm_smd_write(first,QCOM_SMD_RPM_ACTIVE_STATE,
	      0x636c6b00U,0,NULL,0)==ENODEV&&fixture.sends==sends,
		"a detached client fails without touching the old transport");
	check(first&&qcom_smd_rpm_claim_key(first,0x636c6b00U,0,0,&fixture)==ENODEV,
		"a detached client cannot leave new claims behind");
	qcom_smd_rpm_put(first);
	check(qcom_smd_rpm_test_live_count()==baseline+1,
		"the remaining client still owns the detached handle");
	qcom_smd_rpm_put(second);
	check(qcom_smd_rpm_test_live_count()==baseline,
		"the final late put frees the detached handle");
}

static void rpm_test_fake(void){
	static qcom_smd_rpm_fake fake;
	struct qcom_smd_rpm *rpm;
	static const uint8_t payload[12]={
		0x63,0x6c,0x6b,0x00,0x04,0x00,0x00,0x00,0x06,0x00,0x00,0x00,
	};
	const qcom_smd_rpm_fake_transfer *transfer;
	device child={.parent=&fake.provider};

	check(qcom_smd_rpm_fake_init(&fake,"rpm-test-fake")==0,
		"register the shared test transport");
	if(!fake.rpm)return;
	qcom_smd_rpm_test_set_timeout(fake.rpm,RPM_TEST_TIMEOUT_MS);
	child.parent=&fake.provider;
	rpm=qcom_smd_rpm_get(&child);
	check(rpm==qcom_smd_rpm_fake_handle(&fake),
		"the shared transport uses the real RPM handle");
	if(rpm){
		unsigned int claims=0;
		for(unsigned int i=0;i<128U;i++){
			if(qcom_smd_rpm_claim_key(rpm,0x70000000U+i,i,i,
				(void*)(uintptr_t)(i+1U))!=0)break;
			claims++;
		}
		check(claims==128U,
			"claim capacity covers all active PM8998 and PMI8998 parameters");
		for(unsigned int i=0;i<claims;i++)
			qcom_smd_rpm_release_owner(rpm,(void*)(uintptr_t)(i+1U));
		check(qcom_rpm_smd_write(rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		      0x636c6b00U,3,payload,sizeof(payload))==0&&
		      qcom_smd_rpm_fake_count(&fake)==1,
			"the shared transport acknowledges a twelve-byte request");
		transfer=qcom_smd_rpm_fake_get(&fake,0);
		check(transfer&&transfer->state==QCOM_SMD_RPM_ACTIVE_STATE&&
		      transfer->resource_type==0x636c6b00U&&
		      transfer->resource_id==3&&
		      transfer->count==sizeof(payload)&&
		      !memcmp(transfer->data,payload,sizeof(payload)),
			"the shared transport exposes the decoded request");
		qcom_smd_rpm_fake_set_error(&fake,EBUSY);
		check(qcom_rpm_smd_write(rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		      0x636c6b00U,3,payload,sizeof(payload))==EBUSY&&
		      qcom_smd_rpm_fake_count(&fake)==1,
			"the shared transport injects a send error");
		qcom_smd_rpm_put(rpm);
	}
	qcom_smd_rpm_fake_cleanup(&fake);
	errno=0;
	check(!qcom_smd_rpm_get(&child)&&errno==ENODEV,
		"the shared transport unregisters its provider");
}

static int rpm_test_service(fdt tree,int node,unsigned binding){
	if(binding==0U)return fdt_setprop_string(tree,node,"qcom,smd-channels","rpm_requests");
	if(binding==1U)return fdt_setprop_string(tree,node,"qcom,glink-channels","rpm_requests");
	if(fdt_setprop_string(tree,node,"rpm-channel-name","rpm_requests"))return EIO;
	return fdt_setprop_string(tree,node,"qcom,glink-edge","rpm");
}

static void rpm_test_default_service(void){
	static rpm_test_fixture fixture;
	fdt tree=malloc(2048);
	struct qcom_smd_rpm*rpm;
	int node;
	check(tree,"allocate the default RPM service tree");
	if(!tree)return;
	for(unsigned binding=0;binding<3U;binding++){
		if(fdt_create_empty_tree(tree,2048)||
			(node=fdt_add_subnode(tree,0,"requests"))<0||
			rpm_test_service(tree,node,binding)||
			fdt_add_subnode(tree,node,"regulators")<0||
			fdt_add_subnode(tree,0,"client")<0){
			check(false,"create a default RPM service binding");
			break;
		}
		check(!rpm_test_create(&fixture,"rpm-test-default"),"publish a default RPM service");
		if(!fixture.rpm)break;
		fixture.provider.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/requests")};
		fixture.child.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/client")};
		fixture.child.parent=&fixture.unrelated;
		rpm=qcom_smd_rpm_get(&fixture.child);
		check(rpm==fixture.rpm,"resolve a client outside the sole RPM request subtree");
		qcom_smd_rpm_put(rpm);
		node=fdt_add_subnode(tree,0,"second");
		if(node<0||rpm_test_service(tree,node,binding)||fdt_add_subnode(tree,node,"regulators")<0){
			check(false,"create a second unpublished RPM service");
			qcom_smd_rpm_destroy(fixture.rpm);
			break;
		}
		fixture.provider.of.node=of_path_offset(tree,"/requests");
		fixture.child.of.node=of_path_offset(tree,"/client");
		rpm=qcom_smd_rpm_get(&fixture.child);
		check(!rpm&&errno==ENODEV,"refuse an ambiguous default even before the second service probes");
		qcom_smd_rpm_put(rpm);
		fixture.child.of.node=of_path_offset(tree,"/requests/regulators");
		rpm=qcom_smd_rpm_get(&fixture.child);
		check(rpm==fixture.rpm,"explicit firmware descendants retain their owner");
		qcom_smd_rpm_put(rpm);
		fixture.child.of.node=of_path_offset(tree,"/second/regulators");
		rpm=qcom_smd_rpm_get(&fixture.child);
		check(!rpm&&errno==ENODEV,"never redirect an unavailable request subtree to the default service");
		qcom_smd_rpm_put(rpm);
		check(!fdt_setprop_string(tree,of_path_offset(tree,"/second"),"status","disabled"),"disable the second RPM service");
		fixture.provider.of.node=of_path_offset(tree,"/requests");
		fixture.child.of.node=of_path_offset(tree,"/client");
		rpm=qcom_smd_rpm_get(&fixture.child);
		check(rpm==fixture.rpm,"disabled services do not make default ownership ambiguous");
		qcom_smd_rpm_put(rpm);
		qcom_smd_rpm_destroy(fixture.rpm);
		fixture.rpm=NULL;
	}
	free(tree);
}

static void rpm_test_claim_capacity(void){
	static rpm_test_fixture first,second;
	bool first_ok=true,second_ok=true,reused=true;
	check(!rpm_test_create(&first,"rpm-test-claims-a")&&
		!rpm_test_create(&second,"rpm-test-claims-b"),"create claim-capacity transports");
	if(!first.rpm||!second.rpm)goto out;
	for(uint32_t id=0;id<128;id++){
		if(qcom_smd_rpm_claim_key(first.rpm,0x616f646cU,id,1,&first))first_ok=false;
		if(qcom_smd_rpm_claim_key(second.rpm,0x616f646cU,id,1,&second))second_ok=false;
	}
	check(first_ok&&second_ok,"claims scale beyond 64 keys across independent transports");
	check(!qcom_smd_rpm_claim_key(first.rpm,0x616f646cU,127,1,&first),
		"reclaiming an owned key is idempotent");
	qcom_smd_rpm_release_key(first.rpm,0x616f646cU,127,1,&first);
	check(!qcom_smd_rpm_claim_key(first.rpm,0x616f646cU,127,1,&second),
		"release one key without exhausting or dropping other claims");
	qcom_smd_rpm_release_owner(first.rpm,&first);
	qcom_smd_rpm_release_owner(first.rpm,&second);
	for(uint32_t id=0;id<128;id++)
		if(qcom_smd_rpm_claim_key(first.rpm,0x616f646cU,id,1,&second))reused=false;
	check(reused,"released owner keys can all be acquired by a new owner");
out:
	qcom_smd_rpm_destroy(first.rpm);
	qcom_smd_rpm_destroy(second.rpm);
}

static void rpm_test_claim_alloc_failure(void){
	static rpm_test_fixture fixture;
	unsigned baseline=qcom_smd_rpm_test_claim_count();
	bool clean=true;
	check(!rpm_test_create(&fixture,"rpm-test-alloc"),"create the claim allocation fixture");
	if(!fixture.rpm)return;
	for(uint32_t id=0;id<128;id++){
		qcom_smd_rpm_test_fail_claim_alloc(fixture.rpm);
		if(qcom_smd_rpm_claim_key(fixture.rpm,1,id,1,&fixture)!=ENOMEM||
		   qcom_smd_rpm_test_claim_count()!=baseline+id||
		   !qcom_smd_rpm_test_claim_invariant())clean=false;
		if(qcom_smd_rpm_claim_key(fixture.rpm,1,id,1,&fixture)||
		   qcom_smd_rpm_test_claim_count()!=baseline+id+1U||
		   !qcom_smd_rpm_test_claim_invariant())clean=false;
	}
	check(clean,"allocation failures preserve existing claims and permit retry without leaks");
	qcom_smd_rpm_destroy(fixture.rpm);
	check(qcom_smd_rpm_test_claim_count()==baseline&&qcom_smd_rpm_test_claim_invariant(),
		"destroy frees every outstanding node after allocation-failure stress");
}

typedef struct rpm_claim_call{
	struct qcom_smd_rpm*rpm;
	completion checked,take,owned,release;
	bool conflicts,claimed;
}rpm_claim_call;

static int rpm_test_claim_worker(void*data){
	rpm_claim_call*call=data;
	call->conflicts=call->claimed=true;
	for(uint32_t id=0;id<128;id++){
		if(qcom_smd_rpm_claim_key(call->rpm,1,0x100+id,1,call))call->conflicts=false;
		qcom_smd_rpm_release_key(call->rpm,1,0x100+id,1,call);
		task_yield();
	}
	for(uint32_t id=0;id<8;id++){
		if(qcom_smd_rpm_claim_key(call->rpm,1,id,1,call)!=EEXIST)call->conflicts=false;
		qcom_smd_rpm_release_key(call->rpm,1,id,1,call);
	}
	complete(&call->checked);
	wait_for_completion(&call->take);
	for(uint32_t id=0;id<8;id++)
		if(qcom_smd_rpm_claim_key(call->rpm,1,id,1,call))call->claimed=false;
	complete(&call->owned);
	wait_for_completion(&call->release);
	qcom_smd_rpm_release_owner(call->rpm,call);
	return 0;
}

static void rpm_test_claim_concurrent(void){
	static rpm_test_fixture fixture;
	rpm_claim_call call={0};
	unsigned baseline=qcom_smd_rpm_test_claim_count();
	task*worker;
	bool conflicts=true;
	int result=-1;
	check(!rpm_test_create(&fixture,"rpm-test-concurrent"),"create the concurrent claim fixture");
	if(!fixture.rpm)return;
	call.rpm=fixture.rpm;
	completion_init(&call.checked,"rpm-claims-checked");
	completion_init(&call.take,"rpm-claims-take");
	completion_init(&call.owned,"rpm-claims-owned");
	completion_init(&call.release,"rpm-claims-release");
	for(uint32_t id=0;id<8;id++)
		if(qcom_smd_rpm_claim_key(fixture.rpm,1,id,1,&fixture))conflicts=false;
	worker=task_create_kernel_ex("rpm-claim",rpm_test_claim_worker,&call,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		if(worker)task_free(worker);
		check(false,"start the concurrent claim task");
		goto out;
	}
	for(uint32_t id=0;id<128;id++){
		if(qcom_smd_rpm_claim_key(fixture.rpm,1,0x200+id,1,&fixture))conflicts=false;
		qcom_smd_rpm_release_key(fixture.rpm,1,0x200+id,1,&fixture);
		task_yield();
	}
	wait_for_completion(&call.checked);
	check(conflicts&&call.conflicts&&qcom_smd_rpm_test_claim_count()==baseline+8U&&
		qcom_smd_rpm_test_claim_invariant(),
		"concurrent conflicts and wrong-owner releases retain the original nodes");
	qcom_smd_rpm_release_owner(fixture.rpm,&fixture);
	check(qcom_smd_rpm_test_claim_invariant(),"owner release preserves the claim list invariant");
	complete(&call.take);
	wait_for_completion(&call.owned);
	for(uint32_t id=0;id<8;id++)
		if(qcom_smd_rpm_claim_key(fixture.rpm,1,id,1,&fixture)!=EEXIST)conflicts=false;
	check(call.claimed&&conflicts&&qcom_smd_rpm_test_claim_count()==baseline+8U&&
		qcom_smd_rpm_test_claim_invariant(),
		"serialized ownership handoff rejects the old owner without allocating extra nodes");
	complete(&call.release);
	check(!task_join(worker,&result)&&!result&&qcom_smd_rpm_test_claim_count()==baseline&&
		qcom_smd_rpm_test_claim_invariant(),
		"concurrent owner release frees all handed-off nodes");
out:
	qcom_smd_rpm_destroy(fixture.rpm);
	check(qcom_smd_rpm_test_claim_count()==baseline&&qcom_smd_rpm_test_claim_invariant(),
		"concurrent fixture teardown leaves no claims");
}

static void rpm_test_regulator_read_only(void){
	rpm_test_fixture fixture;
	const uint32_t types[]={
		0x61706d73U,0x62706d73U,0x65706d73U,
		0x616f646cU,0x626f646cU,0x656f646cU,
		0x00617376U,0x62626f62U,0x78637772U,
		0x786d7772U,0x636c7772U,0x6d6c7772U,
		RPMPD_RWSC,RPMPD_RWSM,RPMPD_RWGX,
	};
	uint8_t payload[12];
	check(rpm_test_create(&fixture,"rpm-test-read-only")==0,
		"create the read-only rail fixture");
	if(!fixture.rpm)return;
	fixture.ack=RPM_TEST_ACK_SUCCESS;
	qcom_smd_rpm_test_set_regulator_read_only(fixture.rpm,true);
	rpm_test_put32(payload,0x6e726f63U);
	rpm_test_put32(payload+4,4);
	rpm_test_put32(payload+8,0);
	for(size_t index=0;index<ARRAY_SIZE(types);index++)
		for(int state=QCOM_SMD_RPM_ACTIVE_STATE;state<=QCOM_SMD_RPM_SLEEP_STATE;state++)
			check(qcom_rpm_smd_write(fixture.rpm,state,types[index],3,
			      payload,sizeof(payload))==EROFS&&!fixture.sends,
				"read-only mode blocks active and sleep rail votes before transport");
	check(qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
	      0x326b6c63U,0,payload,sizeof(payload))==0&&fixture.sends==1,
		"read-only rails leave RPM clock traffic enabled");
	qcom_smd_rpm_test_set_regulator_read_only(fixture.rpm,false);
	check(qcom_rpm_smd_write(fixture.rpm,QCOM_SMD_RPM_ACTIVE_STATE,
	      types[0],1,payload,sizeof(payload))==0&&fixture.sends==2,
		"normal mode still forwards rail votes");
	qcom_smd_rpm_destroy(fixture.rpm);
}

static int qcom_smd_rpm_selftest(void){
	unsigned baseline=qcom_smd_rpm_test_claim_count();
	rpm_test_addressing();
	rpm_test_of_addressing();
	rpm_test_default_service();
	rpm_test_wire();
	rpm_test_timeouts();
	rpm_test_errors();
	rpm_test_isolation();
	rpm_test_destroy_held();
	rpm_test_fake();
	rpm_test_claim_capacity();
	rpm_test_claim_alloc_failure();
	rpm_test_claim_concurrent();
	rpm_test_regulator_read_only();
	check(qcom_smd_rpm_test_claim_count()==baseline,
		"all RPM transport destruction paths release their claim allocations");
	log_info("Qualcomm RPM-SMD self test: %u passed, %u failed",
		rpm_test_passed,rpm_test_failed);
	return rpm_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smd_rpm,"qcom-smd-rpm",
	"Qualcomm RPM-SMD request encoding and acknowledgement handling",
	qcom_smd_rpm_selftest,SELFTEST_DEFAULT);
