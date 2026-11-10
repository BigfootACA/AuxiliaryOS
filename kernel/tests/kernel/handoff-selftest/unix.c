/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-test-private.h"
#include"../../../network/unix/unix-private.h"

typedef struct unix_receive_probe{
	file*source;
	bool ready;
	bool release;
	bool clean;
	uint8_t value;
	size_t received;
}unix_receive_probe;

static int unix_receive_worker(void*context){
	unix_receive_probe*probe=context;
	__atomic_store_n(&probe->ready,true,__ATOMIC_RELEASE);
	selftest_wait_while_state(!__atomic_load_n(&probe->release,__ATOMIC_ACQUIRE),"released=0"){
		task_yield();
	}
	socket_iovec iov={.base=(uintn_t)&probe->value,.length=sizeof(probe->value)};
	socket_message message={.iov=&iov,.iov_count=1,.length=iov.length};
	int error=socket_recvmsg(socket_from_file(probe->source),&message,&probe->received);
	task*current=task_current();
	sched_lock_acquire();
	probe->clean=current->queue_kind==TASK_QUEUE_NONE&&list_queue_empty(&current->wait_entries)&&
		!current->handoff_waitable&&!current->timed_queued&&!current->waiting;
	sched_lock_release();
	return error;
}

static bool unix_readers_waiting(task*const*workers,unix_receive_probe*probes,unix_endpoint*endpoint,bool late){
	selftest_wait wait=selftest_wait_begin("both Unix readers reach the handoff boundary",__FILE__,__LINE__);
	for(;;){
		bool ready=true;
		unsigned states[2];
		bool ready_flags[2],waiting[2],frozen_wait[2],oncpu[2];
		sched_lock_acquire();
		for(size_t i=0;i<2;i++){
			states[i]=workers[i]->state;
			ready_flags[i]=__atomic_load_n(&probes[i].ready,__ATOMIC_ACQUIRE);
			waiting[i]=workers[i]->waiting==&endpoint->read_wait;
			frozen_wait[i]=workers[i]->handoff_waitable;
			oncpu[i]=workers[i]->oncpu;
			if(late)ready&=__atomic_load_n(&probes[i].ready,__ATOMIC_ACQUIRE);
			else ready&=workers[i]->waiting==&endpoint->read_wait&&workers[i]->state==TASK_SLEEP&&
				workers[i]->handoff_waitable&&!workers[i]->oncpu;
		}
		sched_lock_release();
		if(ready)return true;
		selftest_wait_check(&wait,true,"late=%u states=%u,%u ready=%u,%u waiting=%u,%u waitable=%u,%u oncpu=%u,%u",
			(unsigned)late,states[0],states[1],(unsigned)ready_flags[0],(unsigned)ready_flags[1],
			(unsigned)waiting[0],(unsigned)waiting[1],(unsigned)frozen_wait[0],(unsigned)frozen_wait[1],
			(unsigned)oncpu[0],(unsigned)oncpu[1]);
		task_msleep(1);
	}
}

static bool unix_send_byte(file*sender,uint8_t value){
	socket_iovec iov={.base=(uintn_t)&value,.length=1};
	socket_message message={.iov=&iov,.iov_count=1,.length=1,.flags=MSG_DONTWAIT|MSG_NOSIGNAL};
	size_t sent=0;
	return !socket_sendmsg(socket_from_file(sender),&message,&sent)&&sent==1;
}

static void unix_receive_case(int type,bool timed,bool late){
	file*sender=NULL,*receiver=NULL;
	sched_handoff*token=NULL;
	task*workers[2]={0};
	bool started[2]={0};
	unsigned sent=0;
	unix_receive_probe probes[2]={0};
	if(!handoff_check(!socket_pair_files(AF_UNIX,type,0,&sender,&receiver),"create a real Unix socketpair for machine handoff"))return;
	socket*sock=socket_from_file(receiver);
	unix_endpoint*endpoint=sock->private;
	struct timeval timeout={.tv_sec=3};
	socket_buffer option={.address=(uintn_t)&timeout,.length=sizeof(timeout)};
	if(timed&&!handoff_check(!socket_setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&option),"set a real Unix receive deadline"))goto done;
	token=sched_handoff_prepare();
	if(!handoff_check(token!=NULL,"prepare an idle Unix receive handoff"))goto done;
	for(size_t i=0;i<ARRAY_SIZE(workers);i++){
		probes[i].source=receiver;
		probes[i].release=!late;
		workers[i]=task_create_kernel_ex("handoff-unix-read",unix_receive_worker,probes+i,TASK_PRIORITY_DEFAULT,false);
		if(!handoff_check(workers[i]!=NULL,"create an independent Unix receive worker"))goto done;
		started[i]=!task_start(workers[i]);
		if(!handoff_check(started[i],"start a concurrent reader of the same Unix endpoint"))goto done;
	}
	if(!handoff_check(unix_readers_waiting(workers,probes,endpoint,late),"both Unix readers reach the controlled wait boundary"))goto done;
	int error=sched_handoff_begin(token,selftest_wait_budget());
	if(!error)error=sched_handoff_request_freeze(token);
	for(size_t i=0;i<ARRAY_SIZE(probes);i++)__atomic_store_n(&probes[i].release,true,__ATOMIC_RELEASE);
	if(!error)error=sched_handoff_freeze(token,selftest_wait_budget());
	if(!handoff_check(!error,late?"new Unix receives cannot sleep behind an active freeze":"freeze wakes both idle Unix receivers"))goto done;
	bool detached=true;
	sched_lock_acquire();
	for(size_t i=0;i<ARRAY_SIZE(workers);i++)detached&=workers[i]->handoff_frozen&&!workers[i]->timed_queued;
	detached&=list_queue_empty(&endpoint->read_wait.waiters)&&list_queue_empty(&endpoint->receive_lock.wait.waiters);
	sched_lock_release();
	handoff_check(detached&&!mutex_is_locked(&endpoint->receive_lock),"frozen receivers retain no source subscriptions, deadlines or receive mutex");
	const uint8_t values[]={0x49,0x5b};
	for(size_t i=0;i<ARRAY_SIZE(values);i++){
		bool delivered=unix_send_byte(sender,values[i]);
		if(delivered)sent++;
		handoff_check(delivered,"real Unix data can arrive while receivers are frozen");
	}
	task_msleep(5);
	handoff_check(!probes[0].received&&!probes[1].received,"incoming data never runs frozen receivers");
done:
	if(token)(void)sched_handoff_cancel(token);
	for(size_t i=0;i<ARRAY_SIZE(probes);i++)__atomic_store_n(&probes[i].release,true,__ATOMIC_RELEASE);
	/* Datagrams have no EOF. Supply bounded cleanup records on a failed setup. */
	while(sent<2){
		if(!unix_send_byte(sender,0))break;
		sent++;
	}
	(void)socket_shutdown(socket_from_file(sender),SHUT_WR);
	for(size_t i=0;i<ARRAY_SIZE(workers);i++){
		if(started[i]){
			int code=-1;
			handoff_check(!task_join(workers[i],&code)&&!code&&probes[i].clean,"rollback resumes the real receive without stale wait state");
		}else if(workers[i])task_free(workers[i]);
	}
	bool exact=probes[0].received==1&&probes[1].received==1&&
		((probes[0].value==0x49&&probes[1].value==0x5b)||(probes[0].value==0x5b&&probes[1].value==0x49));
	handoff_check(exact,"concurrent readers consume the two real records exactly once after rollback");
	handoff_check(list_queue_empty(&endpoint->receive)&&!endpoint->queued_bytes,"the resumed receivers leave no duplicated or unconsumed records");
	if(token)handoff_check(!sched_handoff_destroy(token),"release the Unix receive handoff token");
	file_unref(sender);
	file_unref(receiver);
}

void handoff_unix_test(void){
	const int types[]={SOCK_STREAM,SOCK_DGRAM,SOCK_SEQPACKET};
	for(size_t i=0;i<ARRAY_SIZE(types);i++)for(unsigned timed=0;timed<2;timed++)for(unsigned late=0;late<2;late++)
		unix_receive_case(types[i],timed,late);
}
