#define TAG "remoteproc-lifecycle-test"
#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../drivers/remoteproc/qcom-ssr.h"

typedef struct lifecycle_fixture lifecycle_fixture;

typedef struct lifecycle_subdev{
	remoteproc_subdev subdev;
	lifecycle_fixture*fixture;
	unsigned index;
}lifecycle_subdev;

struct lifecycle_fixture{
	device dev;
	remoteproc rproc;
	lifecycle_subdev children[2];
	char trace[128];
	size_t length;
	char fail;
	bool stop_busy,child_busy,resources,processor,crashed;
	bool block_start,block_stop,operation_done;
	bool firmware_wait_entered,firmware_wait_release;
	unsigned firmware_wait_checks;
	completion entered,release,removing,operation_finished;
	int operation_result;
};

static unsigned passed,failed;

static bool check(bool condition,const char*message){
	if(condition){__atomic_fetch_add(&passed,1,__ATOMIC_RELAXED);return true;}
	__atomic_fetch_add(&failed,1,__ATOMIC_RELAXED);
	log_error("FAIL: %s",message);
	return false;
}

static int trace(lifecycle_fixture*fixture,char event){
	if(fixture->length+1<sizeof(fixture->trace)){
		fixture->trace[fixture->length++]=event;
		fixture->trace[fixture->length]=0;
	}
	return fixture->fail==event?EIO:0;
}

static bool sequence(lifecycle_fixture*fixture,const char*expected){
	if(!strcmp(fixture->trace,expected))return true;
	log_error("lifecycle trace '%s', expected '%s'",fixture->trace,expected);
	return false;
}

static void clear_trace(lifecycle_fixture*fixture){
	fixture->length=0,fixture->trace[0]=0;
}

static int processor_prepare(remoteproc*rproc){
	lifecycle_fixture*fixture=rproc->private;
	int result=trace(fixture,'P');
	if(!result)fixture->resources=true;
	return result;
}

static int processor_load(remoteproc*rproc,const firmware*image){
	lifecycle_fixture*fixture=rproc->private;
	if(!image||image->size!=4||memcmp(image->data,"TEST",4))return EBADMSG;
	return trace(fixture,'L');
}

static int processor_start(remoteproc*rproc){
	lifecycle_fixture*fixture=rproc->private;
	fixture->processor=true;
	if(fixture->block_start){
		complete(&fixture->entered);
		(void)wait_for_completion_uninterruptible(&fixture->release);
	}
	return trace(fixture,'S');
}

static int processor_stop(remoteproc*rproc){
	lifecycle_fixture*fixture=rproc->private;
	int result=trace(fixture,'T');
	fixture->crashed=rproc->stop_crashed;
	if(fixture->block_stop){
		complete(&fixture->entered);
		(void)wait_for_completion_uninterruptible(&fixture->release);
	}
	if(fixture->stop_busy)return EBUSY;
	if(!result)fixture->processor=false;
	return result;
}

static void processor_unprepare(remoteproc*rproc){
	lifecycle_fixture*fixture=rproc->private;
	check(!fixture->processor,"release resources only after the processor stops");
	(void)trace(fixture,'U');
	fixture->resources=false;
}

static const remoteproc_ops processor_ops={
	.prepare=processor_prepare,.load=processor_load,.start=processor_start,
	.stop=processor_stop,.unprepare=processor_unprepare,
};

static int resource_load(remoteproc*rproc,const firmware*image){
	lifecycle_fixture*fixture=rproc->private;
	if(!image||image->size!=4||memcmp(image->data,"TEST",4))return EBADMSG;
	if(fixture->resources)return EBUSY;
	fixture->resources=true;
	return trace(fixture,'L');
}

static void resource_unprepare(remoteproc*rproc){
	lifecycle_fixture*fixture=rproc->private;
	check(!fixture->processor,"release resources only after the processor stops");
	(void)trace(fixture,'U');
	fixture->resources=false;
}

static const remoteproc_ops resource_ops={
	.load=resource_load,.start=processor_start,.stop=processor_stop,
	.unprepare=resource_unprepare,
};

static int processor_defer_request(remoteproc*rproc,const firmware**out,const char*name){
	(void)rproc;
	(void)out;
	(void)name;
	return EPROBE_DEFER;
}

static const remoteproc_ops deferred_processor_ops={
	.request_firmware=processor_defer_request,
	.prepare=processor_prepare,.load=processor_load,.start=processor_start,
	.stop=processor_stop,.unprepare=processor_unprepare,
};

static int child_prepare(remoteproc_subdev*subdev){
	lifecycle_subdev*child=container_of(subdev,lifecycle_subdev,subdev);
	return trace(child->fixture,child->index?'b':'a');
}

static int child_start(remoteproc_subdev*subdev){
	lifecycle_subdev*child=container_of(subdev,lifecycle_subdev,subdev);
	return trace(child->fixture,child->index?'B':'A');
}

static int child_stop(remoteproc_subdev*subdev,bool crashed){
	lifecycle_subdev*child=container_of(subdev,lifecycle_subdev,subdev);
	int result=trace(child->fixture,child->index?'y':'x');
	if(crashed)child->fixture->crashed=true;
	if(child->fixture->child_busy&&!child->index)return EBUSY;
	return result;
}

static void child_unprepare(remoteproc_subdev*subdev){
	lifecycle_subdev*child=container_of(subdev,lifecycle_subdev,subdev);
	check(!child->fixture->processor,"unprepare subdevices after hardware stop");
	(void)trace(child->fixture,child->index?'d':'c');
}

static lifecycle_fixture*fixture_create_ops(bool autoboot,const remoteproc_ops*ops){
	lifecycle_fixture*fixture=zalloc(sizeof(*fixture));
	int result;
	if(!fixture)return NULL;
	completion_init(&fixture->entered,"rproc-test-entered");
	completion_init(&fixture->release,"rproc-test-release");
	completion_init(&fixture->removing,"rproc-test-removing");
	completion_init(&fixture->operation_finished,"rproc-test-operation-finished");
	result=remoteproc_init(&fixture->rproc,&fixture->dev,"rproc-lifecycle-test",
		ops,"/tmp/rproc-lifecycle-test.bin",fixture,autoboot);
	for(unsigned index=0;!result&&index<ARRAY_SIZE(fixture->children);index++){
		lifecycle_subdev*child=&fixture->children[index];
		child->fixture=fixture,child->index=index;
		child->subdev=(remoteproc_subdev){
			.prepare=child_prepare,.start=child_start,.stop=child_stop,
			.unprepare=child_unprepare,
		};
		result=remoteproc_add_subdev(&fixture->rproc,&child->subdev);
	}
	if(result){free(fixture);return NULL;}
	return fixture;
}

static lifecycle_fixture*fixture_create(bool autoboot){
	return fixture_create_ops(autoboot,&processor_ops);
}

static void fixture_destroy(lifecycle_fixture*fixture){
	if(!fixture)return;
	fixture->fail=0,fixture->stop_busy=false,fixture->child_busy=false;
	fixture->block_start=false,fixture->block_stop=false;
	complete_all(&fixture->release);
	if(fixture->rproc.registered)
		check(!remoteproc_unregister(&fixture->rproc),"remove the lifecycle fixture");
	for(unsigned index=0;index<ARRAY_SIZE(fixture->children);index++)
		if(fixture->children[index].subdev.added)
			check(!remoteproc_remove_subdev(&fixture->rproc,&fixture->children[index].subdev),
				"release the stopped lifecycle subdevice");
	free(fixture);
}

static void boot_failure_case(char failure,const char*expected){
	lifecycle_fixture*fixture=fixture_create(false);
	if(!check(fixture!=NULL,"allocate a startup failure fixture"))return;
	fixture->fail=failure;
	if(check(!remoteproc_register(&fixture->rproc),"register a startup failure fixture")){
		check(remoteproc_boot(&fixture->rproc)==EIO&&sequence(fixture,expected),
			"startup failure rolls back completed phases in reverse order");
		check(remoteproc_get_state(&fixture->rproc)==REMOTEPROC_FAILED&&
			!fixture->resources&&!fixture->processor,
			"a fully rolled back startup retains no hardware resources");
	}
	fixture_destroy(fixture);
}

static void subdevice_prepare_resource_case(void){
	lifecycle_fixture*fixture=fixture_create_ops(false,&resource_ops);
	if(!check(fixture!=NULL,"allocate a load-only rollback fixture"))return;
	fixture->fail='a';
	if(check(!remoteproc_register(&fixture->rproc),"register a load-only rollback fixture")){
		check(remoteproc_boot(&fixture->rproc)==EIO&&sequence(fixture,"LaU")&&
			!fixture->resources,
			"failed subdevice prepare releases resources without an ops prepare callback");
		fixture->fail=0;
		clear_trace(fixture);
		check(!remoteproc_boot(&fixture->rproc)&&sequence(fixture,"LabSAB")&&
			fixture->resources&&fixture->processor,
			"a processor starts after releasing failed subdevice prepare resources");
	}
	fixture_destroy(fixture);
}

static void stop_cases(void){
	lifecycle_fixture*fixture=fixture_create(false);
	if(!check(fixture!=NULL,"allocate the stop fixture"))return;
	if(!check(!remoteproc_register(&fixture->rproc)&&!remoteproc_boot(&fixture->rproc)&&
		sequence(fixture,"PLabSAB"),"prepare and start in registration order"))goto out;
	clear_trace(fixture);
	fixture->stop_busy=true;
	check(remoteproc_shutdown(&fixture->rproc)==EBUSY&&sequence(fixture,"yxT")&&
		remoteproc_get_state(&fixture->rproc)==REMOTEPROC_STOPPING&&
		fixture->resources&&fixture->processor,
		"a failed hardware stop preserves the stopping state and all resources");
	check(remoteproc_boot(&fixture->rproc)==EBUSY,
		"a failed hardware stop prevents loading a new image");
	check(remoteproc_unregister(&fixture->rproc)==EBUSY&&fixture->rproc.registered,
		"failed unregister republishes the live processor");
	clear_trace(fixture);
	fixture->stop_busy=false;
	check(!remoteproc_shutdown(&fixture->rproc)&&sequence(fixture,"TdcU")&&
		remoteproc_get_state(&fixture->rproc)==REMOTEPROC_OFFLINE,
		"retry confirms hardware stop before unpreparing resources once");
	clear_trace(fixture);
	check(!remoteproc_boot(&fixture->rproc),"restart after a completed stop");
	fixture->child_busy=true;
	clear_trace(fixture);
	check(remoteproc_shutdown(&fixture->rproc)==EBUSY&&sequence(fixture,"yx")&&
		remoteproc_get_state(&fixture->rproc)==REMOTEPROC_STOPPING&&
		fixture->resources&&fixture->processor&&
		fixture->children[0].subdev.started,
		"a failed child stop retains the processor and its resources");
	fixture->child_busy=false;
	clear_trace(fixture);
	check(!remoteproc_shutdown(&fixture->rproc)&&sequence(fixture,"xTdcU")&&
		remoteproc_get_state(&fixture->rproc)==REMOTEPROC_OFFLINE&&
		!fixture->resources&&!fixture->processor,
		"retry stops the child before stopping and unpreparing the processor");
	clear_trace(fixture);
	check(!remoteproc_shutdown(&fixture->rproc)&&sequence(fixture,"")&&
		remoteproc_get_state(&fixture->rproc)==REMOTEPROC_OFFLINE,
		"an offline processor ignores a redundant shutdown");
	clear_trace(fixture);
	check(!remoteproc_boot(&fixture->rproc),"restart for explicit crash recovery");
	check(remoteproc_recover(&fixture->rproc)==EINVAL,
		"explicit recovery rejects a healthy processor");
	remoteproc_report_crash(&fixture->rproc,REMOTEPROC_WATCHDOG);
	clear_trace(fixture);
	check(!remoteproc_recover(&fixture->rproc)&&sequence(fixture,"yxTdcUPLabSAB")&&
		fixture->crashed&&remoteproc_get_state(&fixture->rproc)==REMOTEPROC_RUNNING,
		"one explicit recovery stops the crashed image before a single restart");
	check(fixture->rproc.crash_count==1&&fixture->rproc.last_crash==REMOTEPROC_WATCHDOG,
		"recovery preserves the crash reason and count");
out:
	fixture_destroy(fixture);
}

static void rollback_busy_cases(void){
	for(unsigned index=0;index<2;index++){
		lifecycle_fixture*fixture=fixture_create(false);
		if(!check(fixture!=NULL,"allocate a failed rollback fixture"))return;
		fixture->fail='B';
		fixture->stop_busy=!index,fixture->child_busy=index!=0;
		if(check(!remoteproc_register(&fixture->rproc),"register a failed rollback fixture")){
			int expected=EBUSY;
			int result=remoteproc_boot(&fixture->rproc);
			if(!index){
				check(result==expected&&fixture->resources&&fixture->processor&&
					fixture->rproc.resources_retained&&
					remoteproc_get_state(&fixture->rproc)==REMOTEPROC_FAILED,
					"a failed processor stop retains rollback resources");
				fixture->fail=0,fixture->stop_busy=false,fixture->child_busy=false;
				check(!remoteproc_shutdown(&fixture->rproc)&&!fixture->resources,
					"a later shutdown completes the failed startup rollback");
			}else{
				check(result==expected&&fixture->resources&&fixture->processor&&
					fixture->rproc.resources_retained&&
					remoteproc_get_state(&fixture->rproc)==REMOTEPROC_FAILED&&
					fixture->children[0].subdev.started&&
					fixture->children[0].subdev.prepared&&fixture->rproc.started&&
					fixture->trace[fixture->length-1]!='T',
					"a child rollback stop failure retains every live resource");
				fixture->fail=0,fixture->stop_busy=false,fixture->child_busy=false;
				clear_trace(fixture);
				check(!remoteproc_shutdown(&fixture->rproc)&&sequence(fixture,"xTdcU")&&
					!fixture->processor&&!fixture->resources,
					"a retry completes child rollback before stopping the processor");
			}
		}
		fixture_destroy(fixture);
	}
}

static int unregister_worker(void*argument){
	lifecycle_fixture*fixture=argument;
	complete(&fixture->removing);
	fixture->operation_result=remoteproc_unregister(&fixture->rproc);
	__atomic_store_n(&fixture->operation_done,true,__ATOMIC_RELEASE);
	complete(&fixture->operation_finished);
	return fixture->operation_result;
}

static bool firmware_wait_test_available(remoteproc*rproc,bool storage,void*argument){
	lifecycle_fixture*fixture=argument;
	(void)rproc;
	(void)storage;
	__atomic_add_fetch(&fixture->firmware_wait_checks,1,__ATOMIC_RELAXED);
	if(!__atomic_exchange_n(&fixture->firmware_wait_entered,true,__ATOMIC_ACQ_REL))
		complete(&fixture->entered);
	return __atomic_load_n(&fixture->firmware_wait_release,__ATOMIC_ACQUIRE);
}

static int recovery_worker(void*argument){
	lifecycle_fixture*fixture=argument;
	fixture->operation_result=remoteproc_recover(&fixture->rproc);
	__atomic_store_n(&fixture->operation_done,true,__ATOMIC_RELEASE);
	return fixture->operation_result;
}

static void task_cases(void){
	lifecycle_fixture*fixture=fixture_create(true);
	task*worker=NULL;
	int code=-1;
	if(!check(fixture!=NULL,"allocate the autoboot fixture"))return;
	fixture->block_start=true;
	if(check(!remoteproc_register(&fixture->rproc),"register a processor with autoboot")&&
	   check(!wait_for_completion_timeout(&fixture->entered,1000),"autoboot enters the start callback")){
		worker=task_create_kernel_ex("rproc-remove-test",unregister_worker,fixture,
			TASK_PRIORITY_DEFAULT,false);
		if(worker&&check(!task_start(worker),"remove while autoboot is running")){
			check(!wait_for_completion_timeout(&fixture->removing,1000),"the unregister task starts");
			task_msleep(10);
			check(!__atomic_load_n(&fixture->operation_done,__ATOMIC_ACQUIRE)&&fixture->resources,
				"unregister waits for autoboot before releasing resources");
			complete(&fixture->release);
			check(!task_join(worker,&code)&&!code&&!fixture->rproc.registered,
				"unregister drains autoboot and then shuts down the processor");
			worker=NULL;
		}else if(worker){task_free(worker);worker=NULL;}
	}
	fixture_destroy(fixture);
	fixture=fixture_create(true);
	if(!check(fixture!=NULL,"allocate the missing-firmware autoboot fixture"))return;
	remoteproc_test_set_firmware_wait_hook(firmware_wait_test_available,fixture);
	if(check(!remoteproc_register(&fixture->rproc),"register a waiting autoboot processor")&&
	   check(!wait_for_completion_timeout(&fixture->entered,1000),
		"autoboot waits while firmware remains unavailable")){
		unsigned checks=__atomic_load_n(&fixture->firmware_wait_checks,__ATOMIC_ACQUIRE);
		task_msleep(100);
		check(__atomic_load_n(&fixture->firmware_wait_checks,__ATOMIC_ACQUIRE)==checks,
			"missing firmware wait has no periodic wakeups");
		worker=task_create_kernel_ex("rproc-wait-remove-test",unregister_worker,fixture,
			TASK_PRIORITY_DEFAULT,false);
		if(worker&&check(!task_start(worker),"unregister while firmware is unavailable")){
			check(!wait_for_completion_timeout(&fixture->removing,1000),
				"the waiting unregister task starts");
			for(unsigned turn=0;turn<1024U&&
			    !__atomic_load_n(&fixture->operation_done,__ATOMIC_ACQUIRE);turn++)
				task_yield();
			bool cancelled=__atomic_load_n(&fixture->operation_done,__ATOMIC_ACQUIRE);
			check(cancelled,
				"unregister cancels the missing-firmware wait before firmware appears");
			if(!cancelled){
				__atomic_store_n(&fixture->firmware_wait_release,true,__ATOMIC_RELEASE);
				firmware_root_ready();
			}
			check(!task_join(worker,&code)&&!code&&!fixture->rproc.registered,
				"unregister completes after the firmware wait exits");
			worker=NULL;
		}else if(worker){task_free(worker);worker=NULL;}
	}
	__atomic_store_n(&fixture->firmware_wait_release,true,__ATOMIC_RELEASE);
	remoteproc_test_set_firmware_wait_hook(NULL,NULL);
	fixture_destroy(fixture);
	fixture=fixture_create(false);
	if(!check(fixture!=NULL,"allocate the recovery lifetime fixture"))return;
	if(!check(!remoteproc_register(&fixture->rproc)&&!remoteproc_boot(&fixture->rproc),
		"start the recovery lifetime fixture"))goto out;
	remoteproc_report_crash(&fixture->rproc,REMOTEPROC_FATAL_ERROR);
	fixture->block_stop=true;
	worker=task_create_kernel_ex("rproc-recover-test",recovery_worker,fixture,
		TASK_PRIORITY_DEFAULT,false);
	if(worker&&check(!task_start(worker),"start one explicit recovery task")){
		if(check(!wait_for_completion_timeout(&fixture->entered,1000),
			"recovery enters the hardware stop callback"))
			check(remoteproc_unregister(&fixture->rproc)==EBUSY&&fixture->rproc.registered,
				"recovery holds a reference that prevents concurrent removal");
		complete(&fixture->release);
		check(!task_join(worker,&code)&&!code,"the bounded recovery call finishes once");
		worker=NULL;
	}else if(worker){task_free(worker);worker=NULL;}
out:
	fixture_destroy(fixture);
}

typedef struct ssr_test_listener{
	qcom_ssr_notifier notifier;
	unsigned events;
	qcom_ssr_event last;
	bool crashed,block,unregistered;
	completion entered,release,removing;
}ssr_test_listener;

static void ssr_event(void*private,const char*name,qcom_ssr_event event,bool crashed){
	ssr_test_listener*listener=private;
	check(!strcmp(name,"rproc-test"),"SSR identifies the source subsystem");
	listener->events++,listener->last=event;
	if(crashed)listener->crashed=true;
	if(listener->block&&event==QCOM_SSR_BEFORE_SHUTDOWN){
		complete(&listener->entered);
		(void)wait_for_completion_uninterruptible(&listener->release);
	}
}

static int ssr_remove_worker(void*argument){
	ssr_test_listener*listener=argument;
	int result;
	complete(&listener->removing);
	result=qcom_unregister_ssr_notifier(&listener->notifier);
	__atomic_store_n(&listener->unregistered,true,__ATOMIC_RELEASE);
	return result;
}

static int shutdown_worker(void*argument){
	lifecycle_fixture*fixture=argument;
	return remoteproc_shutdown(&fixture->rproc);
}

static void ssr_cases(void){
	lifecycle_fixture*fixture=fixture_create(false);
	qcom_rproc_ssr ssr={0};
	ssr_test_listener listener={0};
	task*shutdown=NULL,*remove=NULL;
	int code=-1;
	if(!check(fixture!=NULL,"allocate the SSR lifecycle fixture"))return;
	completion_init(&listener.entered,"ssr-test-entered");
	completion_init(&listener.release,"ssr-test-release");
	completion_init(&listener.removing,"ssr-test-removing");
	listener.notifier=(qcom_ssr_notifier){.name="rproc-test",.notify=ssr_event,.private=&listener};
	if(!check(!qcom_register_ssr_notifier(&listener.notifier),"subscribe to SSR events"))goto out;
	if(!check(!qcom_ssr_remoteproc_init(&fixture->rproc,&ssr,"rproc-test")&&
		!remoteproc_register(&fixture->rproc)&&!remoteproc_boot(&fixture->rproc),
		"start a processor with an SSR subdevice"))goto out;
	check(listener.events==2&&listener.last==QCOM_SSR_AFTER_POWERUP,
		"SSR emits before and after powerup events");
	listener.block=true;
	remoteproc_report_crash(&fixture->rproc,REMOTEPROC_FATAL_ERROR);
	shutdown=task_create_kernel_ex("ssr-shutdown-test",shutdown_worker,fixture,
		TASK_PRIORITY_DEFAULT,false);
	if(shutdown&&check(!task_start(shutdown),"stop a crashed SSR subsystem")){
		if(check(!wait_for_completion_timeout(&listener.entered,1000),
			"an SSR subscriber holds an in-flight callback")){
			remove=task_create_kernel_ex("ssr-remove-test",ssr_remove_worker,&listener,
				TASK_PRIORITY_DEFAULT,false);
			if(remove&&check(!task_start(remove),"unsubscribe during the SSR callback")){
				check(!wait_for_completion_timeout(&listener.removing,1000),"SSR unsubscribe starts");
				task_msleep(10);
				check(!__atomic_load_n(&listener.unregistered,__ATOMIC_ACQUIRE),
					"SSR unsubscribe waits until its callback returns");
			}else if(remove){task_free(remove);remove=NULL;}
		}
		complete(&listener.release);
		check(!task_join(shutdown,&code)&&!code,"SSR shutdown finishes after callback release");
		shutdown=NULL;
		if(remove){
			check(!task_join(remove,&code)&&!code,"SSR unsubscribe drains the active callback");
			remove=NULL;
		}
		check(listener.crashed,"SSR marks the crashed shutdown notification");
	}else if(shutdown){task_free(shutdown);shutdown=NULL;}
out:
	complete_all(&listener.release);
	if(listener.notifier.registered)(void)qcom_unregister_ssr_notifier(&listener.notifier);
	if(fixture->rproc.registered)(void)remoteproc_unregister(&fixture->rproc);
	check(!qcom_ssr_remoteproc_deinit(&fixture->rproc,&ssr),"remove the stopped SSR subdevice");
	fixture_destroy(fixture);
}

typedef struct glink_ssr_peer{
	device parent;
	rpmsg_device rpdev;
	rpmsg_endpoint endpoint;
	completion sent;
	uint32_t request[12];
	unsigned sends;
	int send_error;
	bool done;
}glink_ssr_peer;

static int cleanup_send(rpmsg_endpoint*endpoint,const void*data,size_t length){
	glink_ssr_peer*peer=endpoint->rpdev->transport_private;
	peer->sends++;
	if(length!=sizeof(peer->request))return EINVAL;
	memcpy(peer->request,data,length);
	complete(&peer->sent);
	return peer->send_error;
}

static void cleanup_destroy(rpmsg_endpoint*endpoint){
	endpoint->callback=NULL;
}

static const rpmsg_endpoint_ops cleanup_endpoint_ops={
	.trysend=cleanup_send,.send=cleanup_send,.destroy_ept=cleanup_destroy,
};

static rpmsg_endpoint*cleanup_create(
	rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,const rpmsg_channel_info*channel
){
	glink_ssr_peer*peer=rpdev->transport_private;
	(void)channel;
	peer->endpoint=(rpmsg_endpoint){
		.rpdev=rpdev,.callback=callback,.private=private,.ops=&cleanup_endpoint_ops,
	};
	return &peer->endpoint;
}

static const rpmsg_device_ops cleanup_device_ops={.create_ept=cleanup_create};

static int cleanup_worker(void*argument){
	glink_ssr_peer*peer=argument;
	qcom_glink_ssr_notify("adsp");
	__atomic_store_n(&peer->done,true,__ATOMIC_RELEASE);
	return 0;
}

static void glink_cleanup_case(void){
	glink_ssr_peer*peer=zalloc(sizeof(*peer));
	task*worker=NULL;
	uint32_t response[3];
	int code=-1;
	if(!check(peer!=NULL,"allocate a GLINK SSR peer"))return;
	completion_init(&peer->sent,"glink-ssr-sent");
	peer->rpdev=(rpmsg_device){.parent=&peer->parent,.transport_private=peer,.ops=&cleanup_device_ops};
	strlcpy(peer->rpdev.id.name,"glink_ssr",sizeof(peer->rpdev.id.name));
	if(!check(!rpmsg_device_register(&peer->rpdev)&&peer->rpdev.driver_private,
		"bind the GLINK SSR consumer"))goto out;
	worker=task_create_kernel_ex("glink-cleanup-test",cleanup_worker,peer,
		TASK_PRIORITY_DEFAULT,false);
	if(worker&&check(!task_start(worker),"request GLINK cleanup after subsystem stop")){
		if(check(!wait_for_completion_timeout(&peer->sent,1000),"a cleanup request reaches the peer")){
			check(!le32toh(peer->request[0])&&!le32toh(peer->request[1])&&
				le32toh(peer->request[3])==4&&!strcmp((char*)&peer->request[4],"adsp"),
				"cleanup uses the upstream version, command and subsystem name");
			response[0]=0,response[1]=htole32(1),response[2]=htole32(le32toh(peer->request[2])+1);
			check(!peer->endpoint.callback(&peer->rpdev,response,sizeof(response),
				peer->endpoint.private,RPMSG_ADDR_ANY),"consume a cleanup ACK with the wrong sequence");
			task_msleep(10);
			check(!__atomic_load_n(&peer->done,__ATOMIC_ACQUIRE),
				"an out-of-order ACK does not complete cleanup");
			response[2]=peer->request[2];
			check(!peer->endpoint.callback(&peer->rpdev,response,4,
				peer->endpoint.private,RPMSG_ADDR_ANY),"discard a truncated cleanup ACK");
			check(!peer->endpoint.callback(&peer->rpdev,response,sizeof(response),
				peer->endpoint.private,RPMSG_ADDR_ANY),"accept the matching cleanup ACK");
		}
		check(!task_join(worker,&code)&&!code&&peer->done,"the matching ACK releases cleanup");
		worker=NULL;
	}else if(worker){task_free(worker);worker=NULL;}
	peer->send_error=EAGAIN;
	qcom_glink_ssr_notify("adsp");
	check(peer->sends==2,"backpressure returns without waiting for an unsent cleanup request");
out:
	if(peer->rpdev.registered)check(!rpmsg_device_unregister(&peer->rpdev),"remove the GLINK SSR peer");
	free(peer);
}

typedef struct firmware_ready_probe{
	completion entered;
	bool storage;
}firmware_ready_probe;

static void firmware_ready_waiter(bool storage,void*private){
	firmware_ready_probe*probe=private;
	probe->storage=storage;
	complete(&probe->entered);
}

static bool firmware_file_write(const char*path){
	file*image=NULL;
	size_t done=0;
	int result=file_open(NULL,&image,path,FILE_CREATE|FILE_RW);
	if(!result)result=file_truncate(image,0);
	if(!result)result=file_write(image,"TEST",4,&done);
	if(image)file_unref(image);
	return !result&&done==4;
}

static void firmware_file_remove(const char*path){
	file*image=NULL;
	if(!file_open(NULL,&image,path,FILE_RW)){
		(void)file_remove(image);
		file_close(image);
	}
}

static void firmware_ready_cases(void){
	firmware_ready_probe probe;
	lifecycle_fixture*fixture;
	completion_init(&probe.entered,"rproc-fw-root-entered");
	firmware_test_reset_ready();
	firmware_test_set_wait_hook(firmware_ready_waiter,&probe);
	fixture=fixture_create(true);
	if(check(fixture!=NULL,"allocate a root-ready firmware fixture")&&
	   check(!remoteproc_register(&fixture->rproc),"register a root-ready autoboot fixture")&&
	   check(!wait_for_completion_timeout(&probe.entered,1000),
		"autoboot waits for the root firmware completion")){
		check(!probe.storage,"root firmware wait uses the root completion");
		check(remoteproc_get_state(&fixture->rproc)==REMOTEPROC_OFFLINE,
			"root firmware wait keeps the processor offline");
		firmware_root_ready();
		check(!wait_for_completion_timeout(&fixture->rproc.autoboot_done,1000),
			"root readiness wakes the firmware wait");
		check(remoteproc_get_state(&fixture->rproc)==REMOTEPROC_RUNNING&&
			fixture->resources&&fixture->processor,
			"root readiness boots the waiting processor");
	}
	firmware_test_set_wait_hook(NULL,NULL);
	firmware_root_ready();
	firmware_storage_ready();
	fixture_destroy(fixture);
	completion_reinit(&probe.entered);
	probe.storage=false;
	firmware_test_reset_ready();
	firmware_root_ready();
	firmware_test_set_wait_hook(firmware_ready_waiter,&probe);
	firmware_file_remove("/tmp/rproc-lifecycle-storage-ready.bin");
	fixture=fixture_create_ops(true,&deferred_processor_ops);
	if(check(fixture!=NULL,"allocate a storage-ready firmware fixture")){
		fixture->rproc.firmware_name="/tmp/rproc-lifecycle-storage-ready.bin";
		if(check(!remoteproc_register(&fixture->rproc),"register a storage-ready autoboot fixture")&&
		   check(!wait_for_completion_timeout(&probe.entered,1000),
			"autoboot waits for the storage firmware completion")){
			check(probe.storage,"storage firmware wait uses the storage completion");
			check(remoteproc_get_state(&fixture->rproc)==REMOTEPROC_OFFLINE,
				"storage firmware wait keeps the processor offline");
			check(firmware_file_write("/tmp/rproc-lifecycle-storage-ready.bin"),
				"create the deferred processor firmware");
			firmware_storage_ready();
			check(!wait_for_completion_timeout(&fixture->rproc.autoboot_done,1000),
				"storage readiness wakes the firmware wait");
			check(remoteproc_get_state(&fixture->rproc)==REMOTEPROC_RUNNING&&
				fixture->resources&&fixture->processor,
				"storage readiness boots the deferred processor");
		}
	}
	firmware_test_set_wait_hook(NULL,NULL);
	firmware_root_ready();
	firmware_storage_ready();
	fixture_destroy(fixture);
	firmware_file_remove("/tmp/rproc-lifecycle-storage-ready.bin");
}

static void firmware_wait_cancel_case(void){
	firmware_ready_probe probe;
	lifecycle_fixture*fixture=fixture_create(true);
	task*worker=NULL;
	int code=-1;
	completion_init(&probe.entered,"rproc-fw-cancel-entered");
	probe.storage=true;
	firmware_test_reset_ready();
	firmware_test_set_wait_hook(firmware_ready_waiter,&probe);
	if(check(fixture!=NULL,"allocate a real firmware cancellation fixture")){
		if(check(!remoteproc_register(&fixture->rproc),"register a real firmware wait fixture")&&
		   check(!wait_for_completion_timeout(&probe.entered,1000),
			"autoboot blocks on the real firmware readiness wait")){
			check(!probe.storage,"real firmware wait blocks on the root completion");
			worker=task_create_kernel_ex("rproc-real-cancel-test",unregister_worker,fixture,
				TASK_PRIORITY_DEFAULT,false);
			if(worker&&check(!task_start(worker),"unregister while the real firmware wait sleeps")){
				check(!wait_for_completion_timeout(&fixture->removing,1000),
					"the real firmware unregister task starts");
				for(unsigned turn=0;turn<1024U&&
				    !__atomic_load_n(&fixture->operation_done,__ATOMIC_ACQUIRE);turn++)
					task_yield();
				bool cancelled=__atomic_load_n(&fixture->operation_done,__ATOMIC_ACQUIRE);
				check(cancelled,"unregister cancels a blocking firmware readiness wait");
				if(!cancelled)firmware_root_ready();
				check(!task_join(worker,&code)&&!code&&!fixture->rproc.registered&&
					!fixture->processor&&!fixture->resources,
					"unregister completes after cancelling the firmware wait");
				worker=NULL;
			}else if(worker){task_free(worker);worker=NULL;}
		}
	}
	firmware_test_set_wait_hook(NULL,NULL);
	firmware_root_ready();
	firmware_storage_ready();
	fixture_destroy(fixture);
}

static int remoteproc_lifecycle_selftest(void){
	file*image=NULL;
	size_t done=0;
	int result=file_open(NULL,&image,"/tmp/rproc-lifecycle-test.bin",FILE_CREATE|FILE_RW);
	if(!result)result=file_truncate(image,0);
	if(!result)result=file_write(image,"TEST",4,&done);
	if(image)file_unref(image);
	if(!check(!result&&done==4,"create the fake processor firmware"))goto out;
	boot_failure_case('P',"P");
	boot_failure_case('L',"PLU");
	boot_failure_case('a',"PLaU");
	boot_failure_case('b',"PLabcU");
	boot_failure_case('S',"PLabSTdcU");
	boot_failure_case('A',"PLabSATdcU");
	boot_failure_case('B',"PLabSABxTdcU");
	subdevice_prepare_resource_case();
	stop_cases();
	rollback_busy_cases();
	task_cases();
	ssr_cases();
	glink_cleanup_case();
	firmware_ready_cases();
	firmware_wait_cancel_case();
out:
	log_info("Remoteproc lifecycle self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(remoteproc_lifecycle,"remoteproc-lifecycle",
	"Remote processor rollback, recovery, SSR and GLINK cleanup",
	remoteproc_lifecycle_selftest,SELFTEST_DEFAULT);
