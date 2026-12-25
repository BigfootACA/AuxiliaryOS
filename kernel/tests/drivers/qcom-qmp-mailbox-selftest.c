/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qmp-mailbox-test"
#include"../../drivers/soc/qcom/qcom-aoss-soc/qcom-aoss-soc.h"
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

struct mailbox_fixture{
	qmp target,handle;
	device dev;
	completion entered,release,notified;
	unsigned notifications;
	bool block;
	char message[QMP_MSG_LEN];
};

static struct mailbox_fixture*retained;
static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
}

static int fake_send(qmp*target,const char*message){
	struct mailbox_fixture*fixture=container_of(target,struct mailbox_fixture,target);
	strlcpy(fixture->message,message,sizeof(fixture->message));
	if(fixture->block){
		complete(&fixture->entered);
		return selftest_wait_completion(&fixture->release);
	}
	return 0;
}

static void tx_done(mbox_client*client,void*message,int status){
	struct mailbox_fixture*fixture=client->con_priv;
	(void)message;
	(void)status;
	__atomic_add_fetch(&fixture->notifications,1,__ATOMIC_RELEASE);
	complete(&fixture->notified);
}

static bool wait_notifications(struct mailbox_fixture*fixture,unsigned count){
	selftest_wait_while(__atomic_load_n(&fixture->notifications,__ATOMIC_ACQUIRE)<count){
		if(selftest_wait_completion(&fixture->notified))return false;
	}
	return true;
}

struct signal_fixture{
	qmp handle;
	device dev;
	uint32_t ram[1U+QMP_MSG_LEN/sizeof(uint32_t)],kick;
	int result;
};

static int signalled_sender(void*arg){
	struct signal_fixture*fixture=arg;
	fixture->result=qmp_send(&fixture->handle,"{class: test}");
	return 0;
}

/* The message RAM and the doorbell are memory here: this function is AOSS. */
static void signal_test(void){
	struct signal_fixture*fixture=zalloc(sizeof(*fixture));
	task*worker=NULL;
	bool sent=false,kept=false;
	check(fixture!=NULL,"allocate a message RAM");
	if(!fixture)return;
	strlcpy(fixture->dev.id,"qmp-signal-test",sizeof(fixture->dev.id));
	fixture->result=-1;
	fixture->handle=(qmp){.dev=&fixture->dev,.msgram=(uint8_t*)fixture->ram,.msgram_size=sizeof(fixture->ram),
		.irq_reg=(uint8_t*)&fixture->kick,.irq_mask=1,.direct_kick=true,.ready=true};
	completion_init(&fixture->handle.event,"qmp-signal-event");
	mutex_init(&fixture->handle.tx_lock,"qmp-signal-tx");
	spinlock_init(&fixture->handle.state_lock);
	worker=task_create_kernel_ex("qmp-signal-send",signalled_sender,fixture,TASK_PRIORITY_DEFAULT,false);
	if(!worker||!(worker->signals=signal_state_new())||task_start(worker)){
		check(false,"start a sender that takes signals");
		if(worker)task_free(worker);
		free(fixture);
		return;
	}
	for(unsigned i=0;i<500&&!sent;i++){
		sent=__atomic_load_n(&fixture->kick,__ATOMIC_ACQUIRE)==1;
		if(!sent)task_msleep(1);
	}
	sent=sent&&!signal_send(worker,SIGUSR1,SI_KERNEL,0);
	task_msleep(20);
	kept=__atomic_load_n(&fixture->ram[0],__ATOMIC_ACQUIRE)==QMP_MSG_LEN;
	__atomic_store_n(&fixture->ram[0],0,__ATOMIC_RELEASE);
	complete_all(&fixture->handle.event);
	(void)task_join(worker,NULL);
	check(sent&&kept,"a signal does not take back a message AOSS has yet to read");
	check(!fixture->result,"and its sender still learns that AOSS read it");
	free(fixture);
}

static int selftest(void){
	struct mailbox_fixture*fixture;
	mbox_client client[3]={0};
	mbox_spec spec={.args_count=1,.args={0}};
	char oversized[QMP_MSG_LEN+1U];
	int old,current,r;
	if(retained)return EBUSY;
	if(!(fixture=zalloc(sizeof(*fixture))))return ENOMEM;
	passed=failed=0;
	signal_test();
	strlcpy(fixture->dev.id,"qmp-mailbox-test",sizeof(fixture->dev.id));
	fixture->handle.dev=&fixture->dev;
	fixture->target.users=1;
	spinlock_init(&fixture->target.state_lock);
	completion_init(&fixture->entered,"qmp-mailbox-enter");
	completion_init(&fixture->release,"qmp-mailbox-release");
	completion_init(&fixture->notified,"qmp-mailbox-notified");
	r=qmp_mailbox_register(&fixture->handle,&fixture->target,2,fake_send);
	check(!r,"register a forwarding mailbox over an existing QMP transport");
	if(r)goto out;
	spec.controller=mbox_controller_find(fixture->dev.id);
	for(unsigned i=0;i<2;i++){
		client[i].con_priv=fixture;
		client[i].tx_done=tx_done;
		check(mbox_request_channel_by_spec(&client[i],&spec)!=NULL,
			"allocate independent channels for clients with the same priority argument");
	}
	if(!client[0].chan||!client[1].chan)goto cleanup;
	check(client[0].chan!=client[1].chan&&
	      !mbox_request_channel_by_spec(&client[2],&spec),
		"a full mailbox pool cannot alias an already owned channel");
	check(qmp_mailbox_remove(&fixture->handle)==EBUSY,
		"removing the shim retains its transport reference while clients are attached");
	old=mbox_send_message(client[0].chan,"first",sizeof("first"));
	check(old>0&&wait_notifications(fixture,1)&&!strcmp(fixture->message,"first"),
		"forward copied message data from the native mailbox workqueue");
	fixture->block=true;
	current=mbox_send_message(client[0].chan,"second",sizeof("second"));
	check(current>old&&!selftest_wait_completion(&fixture->entered),
		"hold the next real transfer while injecting an old completion");
	check(mbox_chan_txdone_cookie(client[0].chan,(uint64_t)old,0)==-ENOENT&&
	      __atomic_load_n(&fixture->notifications,__ATOMIC_ACQUIRE)==1,
		"a late completion cookie cannot retire the newly queued request");
	fixture->block=false;
	complete(&fixture->release);
	check(wait_notifications(fixture,2),"the current transfer completes with its own cookie");
	check(!mbox_send_message_wait(client[1].chan,"other",sizeof("other"),1000),
		"a second client uses the same serialized QMP transport");
	memset(oversized,'x',sizeof(oversized));
	check(mbox_send_message(client[1].chan,oversized,sizeof(oversized))==-EMSGSIZE,
		"reject oversized mailbox messages before submitting work");
	mbox_free_channel(client[0].chan);
	check(!client[0].chan&&mbox_request_channel_by_spec(&client[0],&spec)!=NULL,
		"reuse a freed priority channel without consuming a new pool slot");
cleanup:
	complete_all(&fixture->release);
	for(unsigned i=0;i<ARRAY_SIZE(client);i++)
		if(client[i].chan)mbox_free_channel(client[i].chan);
	r=qmp_mailbox_remove(&fixture->handle);
	check(!r&&!fixture->target.users,"remove the shim and release its QMP reference");
	if(r){retained=fixture;return r;}
out:
	free(fixture);
	log_info("QMP mailbox self test: %u passed, %u failed",passed,failed);
	return r?r:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qmp_mailbox,"qcom-qmp-mailbox","QMP mailbox forwarding and completion ownership",selftest,SELFTEST_DEFAULT);
