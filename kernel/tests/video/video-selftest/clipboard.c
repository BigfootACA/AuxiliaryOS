/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../video/window/device-private.h"
#include"../../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/task/task-api.h>
#include<stdlib.h>

static void window_clipboard_test_client_init(
	window_client*client,window_device*windowdev,uint32_t id,int32_t pid
){
	window_client_init(client,windowdev);
	client->id=client->window_id=id;
	client->owner_pid=pid;
	client->has_window=true;
	client->listed=true;
}

static struct window_event*window_clipboard_test_newest(window_client*client){
	unsigned index=(client->event_tail+client->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE;
	return &client->events[index];
}

static void window_clipboard_store_test_basics(void){
	static const char scalar[]="\xf0\x9f\x92\xa9";
	static const uint8_t overlong[]={0xc0,0x80};
	static const uint8_t truncated[]={0xe2,0x82};
	static const char nul[]={'a',0,'b'};
	char*megabyte=malloc(WINDOW_CLIPBOARD_MAX_SIZE);
	window_clipboard_store stores[16]={0};
	window_clipboard_store metadata[WINDOW_CLIPBOARD_METADATA_MAX+1U]={0};
	window_clipboard_store_stage stage,old;
	window_clipboard_store store={0},other={0};
	bool allocated=megabyte!=NULL;
	if(allocated)memset(megabyte,'x',WINDOW_CLIPBOARD_MAX_SIZE);
	check(window_clipboard_store_used()==0,"clipboard quota starts empty");
	check(window_clipboard_store_prepare(NULL,0,&stage)==0&&
		!stage.data&&!stage.length,"empty clipboard text is a valid private stage");
	window_clipboard_store_commit(&store,&stage,&old);
	window_clipboard_store_stage_discard(&old);
	check(!store.data&&!store.length&&window_clipboard_store_used()==0,
		"empty clipboard text commits without charging the quota");
	check(window_clipboard_store_prepare(scalar,sizeof(scalar)-1,&stage)==0&&
		stage.length==sizeof(scalar)-1&&!memcmp(stage.data,scalar,sizeof(scalar)-1),
		"a four-byte UTF-8 scalar is copied into private storage");
	window_clipboard_store_commit(&store,&stage,&old);
	window_clipboard_store_stage_discard(&old);
	check(store.length==sizeof(scalar)-1&&!memcmp(store.data,scalar,sizeof(scalar)-1),
		"the private store returns the complete scalar");
	check(allocated&&window_clipboard_store_prepare(
		megabyte,WINDOW_CLIPBOARD_MAX_SIZE,&stage
	)==0&&stage.length==WINDOW_CLIPBOARD_MAX_SIZE&&
		!memcmp(stage.data,megabyte,WINDOW_CLIPBOARD_MAX_SIZE),
		"a one-MiB clipboard value is accepted without truncation");
	if(allocated){
		window_clipboard_store_commit(&store,&stage,&old);
		window_clipboard_store_stage_discard(&old);
	}
	check(allocated&&store.length==WINDOW_CLIPBOARD_MAX_SIZE&&
		!memcmp(store.data,megabyte,WINDOW_CLIPBOARD_MAX_SIZE),
		"the one-MiB store preserves every byte");
	check(window_clipboard_store_prepare(scalar,sizeof(scalar)-1,&stage)==0,
		"a second store stages an independent clipboard value");
	window_clipboard_store_commit(&other,&stage,&old);
	window_clipboard_store_stage_discard(&old);
	check(allocated&&window_clipboard_store_used()==WINDOW_CLIPBOARD_MAX_SIZE+
		sizeof(scalar)-1,"two stores contribute to one global quota");
	window_clipboard_store_destroy(&other);
	window_clipboard_store_destroy(&store);
	check(window_clipboard_store_prepare("old",3,&stage)==0,
		"replacement test stages its old value");
	window_clipboard_store_commit(&store,&stage,&old);
	window_clipboard_store_stage_discard(&old);
	check(window_clipboard_store_prepare("new",3,&stage)==0,
		"replacement test stages its new value");
	window_clipboard_store_commit(&store,&stage,&old);
	check(store.length==3&&!memcmp(store.data,"new",3)&&old.length==3&&
		!memcmp(old.data,"old",3),"replacement swaps complete values atomically");
	window_clipboard_store_stage_discard(&old);
	window_clipboard_store_destroy(&store);
	check(window_clipboard_store_prepare(nul,sizeof(nul),&stage)==EINVAL&&
		window_clipboard_store_prepare(overlong,sizeof(overlong),&stage)==EILSEQ&&
		window_clipboard_store_prepare(truncated,sizeof(truncated),&stage)==EILSEQ&&
		window_clipboard_store_prepare(scalar,WINDOW_CLIPBOARD_MAX_SIZE+1U,&stage)==E2BIG,
		"NUL, overlong, truncated, and oversized text fail before commit");
	check(window_clipboard_store_used()==0,
		"rejected clipboard stages release their quota reservation");
	for(size_t index=0;allocated&&index<ARRAY_SIZE(stores);index++){
		check(window_clipboard_store_prepare(
			megabyte,WINDOW_CLIPBOARD_MAX_SIZE,&stage
		)==0,"each output reserves one bounded clipboard value");
		window_clipboard_store_commit(&stores[index],&stage,&old);
		window_clipboard_store_stage_discard(&old);
	}
	check(allocated&&window_clipboard_store_used()==16U*WINDOW_CLIPBOARD_MAX_SIZE&&
		window_clipboard_store_prepare(megabyte,WINDOW_CLIPBOARD_MAX_SIZE,&stage)==ENOSPC&&
		stores[0].length==WINDOW_CLIPBOARD_MAX_SIZE&&
		!memcmp(stores[0].data,megabyte,WINDOW_CLIPBOARD_MAX_SIZE),
		"quota failure leaves the previous store value intact");
	for(size_t index=0;index<ARRAY_SIZE(stores);index++)
		window_clipboard_store_destroy(&stores[index]);
	check(window_clipboard_store_used()==0,
		"destroying every store returns the global clipboard quota");
	for(size_t index=0;index<WINDOW_CLIPBOARD_METADATA_MAX;index++){
		check(window_clipboard_store_prepare(NULL,0,&stage)==0,
			"each empty clipboard store reserves one metadata slot");
		window_clipboard_store_commit(&metadata[index],&stage,&old);
		window_clipboard_store_stage_discard(&old);
	}
	check(window_clipboard_store_prepare(NULL,0,&stage)==ENOSPC&&
		window_clipboard_store_metadata_used()==WINDOW_CLIPBOARD_METADATA_MAX,
		"the fixed clipboard metadata cap rejects the next store");
	for(size_t index=0;index<ARRAY_SIZE(metadata);index++)
		window_clipboard_store_destroy(&metadata[index]);
	check(window_clipboard_store_metadata_used()==0,
		"destroying metadata entries returns every reservation");
	free(megabyte);
}

#ifdef CONFIG_SELFTEST
static void*window_clipboard_barrier_source;
static size_t window_clipboard_barrier_length;

static void window_clipboard_test_mutate_source(void*source,size_t length){
	window_clipboard_barrier_source=source;
	window_clipboard_barrier_length=length;
	if(length)memset(source,'z',length);
}

static int window_clipboard_test_call(
	window_client*client,window_method_fn method,const void*data,size_t length,
	file*const*files,size_t file_count
){
	ipcbus_kcall call={.req=data,.req_len=length,.files=files,.nfiles=file_count};
	window_request request={
		.call=&call,.args=ipcbus_kcall_request(&call),
		.device=client->device,.client=client,
	};
	int r=method(&request);
	if(request.replying)ipcbus_writer_fini(&request.reply);
	return r;
}

static int window_clipboard_test_blob_set(
	window_client*client,size_t length
){
	ipcbus_writer writer;
	const void*data;
	char*text=malloc(length?:1);
	size_t encoded;
	int r;
	if(!text)return ENOMEM;
	memset(text,'b',length);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"text");
	ipcbus_write_blob(&writer,text,length);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&encoded);
	if(!r)r=window_clipboard_test_call(
		client,window_method_clipboard_set,data,encoded,NULL,0
	);
	ipcbus_writer_fini(&writer);
	free(text);
	return r;
}

static int window_clipboard_test_shm_set(
	window_client*client,size_t length,bool fill
){
	ipcbus_writer writer;
	file*memory=NULL,*files[1];
	shmem_kmapping*mapping=NULL;
	void*address=NULL;
	const void*data;
	size_t encoded,offset=PAGE_SIZE-3;
	int r;
	if((r=shmem_file_create("clipboard-shm-test",offset+length,
		FILE_READ|FILE_WRITE,&memory))!=0)return r;
	if(fill){
		if((r=shmem_kmap(memory,offset,length,true,&mapping,&address))!=0)goto out;
		memset(address,'s',length);
		shmem_kunmap(mapping),mapping=NULL;
	}
	shmem_allow_sealing(memory);
	if((r=shmem_add_seals(memory,SHMEM_SEAL_SHRINK))!=0)goto out;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"text");
	ipcbus_write_shm(&writer,0,offset,length,false);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&encoded);
	files[0]=memory;
	if(!r)r=window_clipboard_test_call(
		client,window_method_clipboard_set,data,encoded,files,1
	);
	ipcbus_writer_fini(&writer);
out:
	if(mapping)shmem_kunmap(mapping);
	if(memory)file_unref(memory);
	return r;
}

static int window_clipboard_test_short_read(
	window_client*client,size_t capacity
){
	ipcbus_writer writer;
	file*memory=NULL,*files[1];
	shmem_kmapping*mapping=NULL;
	void*address=NULL;
	const void*data;
	size_t encoded;
	int r;
	if((r=shmem_file_create("clipboard-dst-test",capacity,
		FILE_READ|FILE_WRITE,&memory))!=0)return r;
	if((r=shmem_kmap(memory,0,capacity,true,&mapping,&address))!=0)goto out;
	memset(address,'d',capacity);
	shmem_kunmap(mapping),mapping=NULL;
	shmem_allow_sealing(memory);
	if((r=shmem_add_seals(memory,SHMEM_SEAL_SHRINK))!=0)goto out;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"text");
	ipcbus_write_shm(&writer,0,0,capacity,true);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&encoded);
	files[0]=memory;
	if(!r)r=window_clipboard_test_call(
		client,window_method_clipboard_read,data,encoded,files,1
	);
	ipcbus_writer_fini(&writer);
	if(r==ENOSPC){
		bool unchanged=true;
		if(!shmem_kmap(memory,0,capacity,false,&mapping,&address)){
			for(size_t index=0;index<capacity;index++)
				unchanged=unchanged&&((char*)address)[index]=='d';
			shmem_kunmap(mapping),mapping=NULL;
		}
		if(!unchanged)r=EIO;
	}
out:
	if(mapping)shmem_kunmap(mapping);
	if(memory)file_unref(memory);
	return r;
}

static void window_clipboard_store_test_transaction(void){
	window_device*windowdev=calloc(1,sizeof(*windowdev));
	window_client*client=calloc(1,sizeof(*client));
	window_clipboard_state state,read;
	char text[]="barrier";
	char output[sizeof(text)]={0};
	if(unlikely(!windowdev||!client)){
		free(client);
		free(windowdev);
		check(false,"clipboard transaction test allocates its device and client");
		return;
	}
	window_client_init(client,windowdev);
	client->window_id=901;
	client->owner_pid=91;
	client->has_window=true;
	client->listed=true;
	mutex_init(&windowdev->lock,"window-clipboard-transaction-test");
	spinlock_init(&windowdev->clients_lock);
	window_device_clipboard_init(windowdev);
	windowdev->clients=client;
	windowdev->client_count=1;
	check(!mutex_trylock(&windowdev->clipboard_operation_lock)&&
		window_device_clipboard_set_text(client,"busy",4)==EBUSY,
		"a second clipboard operation is rejected while one is in flight");
	mutex_unlock(&windowdev->clipboard_operation_lock);
	window_clipboard_store_test_set_barrier(window_clipboard_test_mutate_source);
	check(window_device_clipboard_set_text(client,text,sizeof(text)-1)==0&&
		window_clipboard_barrier_source==text&&
		window_clipboard_barrier_length==sizeof(text)-1&&
		!memcmp(text,"zzzzzzz",sizeof(text)-1),
		"the test barrier can rewrite the caller mapping after private validation");
	window_clipboard_store_test_set_barrier(NULL);
	check(window_device_clipboard_query(windowdev,&state)==0&&
		window_device_clipboard_read_text(
			windowdev,state.generation,output,sizeof(output)-1,false,&read
		)==0&&read.copied==sizeof(text)-1&&!memcmp(output,"barrier",sizeof(text)-1),
		"a committed clipboard value remains the validated private copy");
	window_clipboard_store_test_fail_next_alloc();
	check(window_device_clipboard_set_text(client,"changed",7)==ENOMEM&&
		window_device_clipboard_query(windowdev,&state)==0&&
		window_device_clipboard_read_text(
			windowdev,state.generation,output,sizeof(output)-1,false,&read
		)==0&&!memcmp(output,"barrier",sizeof(text)-1),
		"an allocation failure preserves the previous clipboard value");
	check(window_clipboard_store_metadata_used()==1,
		"a failed replacement retains only the committed metadata reservation");
	check(window_device_clipboard_set_text(client,NULL,0)==0&&
		window_clipboard_store_metadata_used()==1,
		"an empty committed value still owns one metadata reservation");
	window_device_clipboard_release_owner(client);
	check(window_clipboard_store_metadata_used()==0,
		"owner release returns metadata for an empty committed value");
	check(!window_clipboard_test_blob_set(client,WINDOW_CLIPBOARD_BLOB_MAX_SIZE),
		"a boundary-sized BLOB is accepted by the clipboard wire");
	check(window_clipboard_test_blob_set(client,WINDOW_CLIPBOARD_BLOB_MAX_SIZE+1U)==E2BIG,
		"a BLOB above the inline wire limit is rejected before staging");
	check(!window_clipboard_test_shm_set(client,WINDOW_CLIPBOARD_MAX_SIZE,true),
		"a one-MiB SHM value is accepted at the mapping boundary");
	check(window_clipboard_test_shm_set(client,WINDOW_CLIPBOARD_MAX_SIZE+1U,false)==E2BIG,
		"an oversized SHM value is rejected before any page is mapped");
	check(window_clipboard_test_short_read(client,3)==ENOSPC,
		"a short SHM destination rejects without writing a partial value");
	window_device_clipboard_destroy(windowdev);
	check(window_clipboard_store_metadata_used()==0,
		"destroy after a failed replacement releases metadata");
	free(client);
	free(windowdev);
}

typedef struct window_clipboard_lock_race{
	window_client*lock,*client;
	unsigned told,answered;
	bool done;
}window_clipboard_lock_race;

/* Locks and unlocks until done, and watches that the client learns nothing in between. */
static int window_clipboard_test_toggle_lock(void*arg){
	window_clipboard_lock_race*race=arg;
	while(!__atomic_load_n(&race->done,__ATOMIC_ACQUIRE)){
		unsigned count;
		window_client_set_locked(race->lock,true);
		count=__atomic_load_n(&race->client->event_count,__ATOMIC_ACQUIRE);
		task_yield();
		if(window_clipboard_test_call(race->client,window_method_clipboard_query,NULL,0,NULL,0)!=EBUSY)race->answered++;
		if(__atomic_load_n(&race->client->event_count,__ATOMIC_ACQUIRE)!=count)race->told++;
		window_client_set_locked(race->lock,false);
		task_yield();
	}
	return 0;
}

typedef struct window_clipboard_lock_step{
	window_client*lock;
	bool locked,started,done;
}window_clipboard_lock_step;

static int window_clipboard_test_step_lock(void*arg){
	window_clipboard_lock_step*step=arg;
	__atomic_store_n(&step->started,true,__ATOMIC_RELEASE);
	window_client_set_locked(step->lock,step->locked);
	__atomic_store_n(&step->done,true,__ATOMIC_RELEASE);
	return 0;
}

/* Whether the output locks, or unlocks, only once the operation that holds the mutex is over. */
static bool window_clipboard_test_lock_waits(window_client*lock,mutex*operation,bool locked){
	window_device*windowdev=lock->device;
	window_clipboard_lock_step step={.lock=lock,.locked=locked};
	uint64_t birth=windowdev->lock_birth;
	bool waits;
	task*worker=task_create_kernel_ex(
		"window-clipboard-step",window_clipboard_test_step_lock,&step,TASK_PRIORITY_DEFAULT,false
	);
	if(!worker)return false;
	(void)mutex_lock_uninterruptible(operation);
	if(task_start(worker)){
		mutex_unlock(operation);
		task_free(worker);
		return false;
	}
	while(!__atomic_load_n(&step.started,__ATOMIC_ACQUIRE))task_yield();
	for(unsigned turn=0;turn<64;turn++)task_yield();
	waits=!__atomic_load_n(&step.done,__ATOMIC_ACQUIRE)&&__atomic_load_n(&windowdev->lock_birth,__ATOMIC_ACQUIRE)==birth;
	mutex_unlock(operation);
	(void)task_join(worker,NULL);
	return waits&&windowdev->lock_birth==(locked?lock->birth:0);
}

/* Changes that come while the output locks and unlocks reach the client each once at most, and the last always. */
static void window_clipboard_test_lock_race(window_client*lock,window_client*app,window_client*client){
	window_device*windowdev=lock->device;
	window_clipboard_lock_race race={.lock=lock,.client=client};
	unsigned failed=0,again=0,lost=0;
	for(unsigned round=0;round<16;round++){
		uint64_t generation=0;
		task*worker;
		lock->event_tail=lock->event_count=0;
		app->event_tail=app->event_count=0;
		client->event_tail=client->event_count=0;
		race.done=false;
		worker=task_create_kernel_ex(
			"window-clipboard-lock",window_clipboard_test_toggle_lock,&race,TASK_PRIORITY_DEFAULT,false
		);
		if(!worker||task_start(worker)){
			if(worker)task_free(worker);
			check(false,"the clipboard lock race starts");
			return;
		}
		for(unsigned change=0;change<100;change++){
			if(window_device_clipboard_set_text(app,"x",1))failed++;
			task_yield();
		}
		__atomic_store_n(&race.done,true,__ATOMIC_RELEASE);
		(void)task_join(worker,NULL);
		for(unsigned index=0;index<client->event_count;index++){
			uint64_t next=client->events[(client->event_tail+index)%WINDOW_EVENT_QUEUE_SIZE].clipboard.generation;
			if(next<=generation)again++;
			generation=next;
		}
		if(generation!=windowdev->clipboard_generation)lost++;
	}
	check(!failed&&!race.told&&!race.answered,"a clipboard changed as the output locks tells nothing behind the lock");
	check(!again,"no change is told twice for an unlock");
	check(!lost,"nor is the last one lost");
}

/* With a locked output only the lock screen asks for the clipboard, which stays as it is. */
static void window_clipboard_test_lock(void){
	window_device*windowdev=calloc(1,sizeof(*windowdev));
	window_client*clients=calloc(3,sizeof(*clients)),*lock=clients,*app=clients+1,*headless=clients+2;
	window_clipboard_state state;
	char output[4]={0};
	if(unlikely(!windowdev||!clients)){
		free(clients);
		free(windowdev);
		check(false,"clipboard lock test allocates its device and clients");
		return;
	}
	mutex_init(&windowdev->lock,"window-clipboard-lock-test");
	spinlock_init(&windowdev->clients_lock);
	window_device_clipboard_init(windowdev);
	for(unsigned index=0;index<3;index++){
		window_clipboard_test_client_init(clients+index,windowdev,801+index,(int32_t)(51+index));
		clients[index].birth=index==2?901:901+index;
		clients[index].next=index<2?clients+index+1:NULL;
	}
	/* Its birth is of another count than the windows', and may be the lock screen's. */
	headless->has_window=false;
	windowdev->clients=lock;
	windowdev->client_count=3;
	check(!window_clipboard_test_call(app,window_method_clipboard_query,NULL,0,NULL,0)&&
		window_device_clipboard_set_text(app,"one",3)==0&&headless->event_count==1&&lock->event_count==1,
		"an unlocked output keeps the clipboard from no one");
	window_client_set_locked(lock,true);
	check(window_clipboard_test_call(app,window_method_clipboard_query,NULL,0,NULL,0)==EBUSY&&
		window_clipboard_test_call(headless,window_method_clipboard_query,NULL,0,NULL,0)==EBUSY,
		"a client behind the lock learns nothing of the clipboard, its own window or none");
	check(window_clipboard_test_call(app,window_method_clipboard_read,NULL,0,NULL,0)==EBUSY&&
		window_clipboard_test_call(headless,window_method_clipboard_read,NULL,0,NULL,0)==EBUSY,
		"nor reads it");
	check(!window_clipboard_test_call(lock,window_method_clipboard_query,NULL,0,NULL,0)&&
		!window_clipboard_test_call(lock,window_method_clipboard_read,NULL,0,NULL,0),
		"the lock screen asks for the clipboard as before");
	check(window_device_clipboard_set_text(app,"two",3)==0&&app->event_count==2&&
		lock->event_count==2&&headless->event_count==1,
		"a change behind the lock is told to its owner and the lock screen alone");
	window_client_set_locked(lock,false);
	check(headless->event_count==2&&
		window_clipboard_test_newest(headless)->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		window_clipboard_test_newest(headless)->clipboard.length==3&&
		window_clipboard_test_newest(headless)->clipboard.owner_window_id==WINDOW_UAPI_ID_AUTO&&
		!headless->users,
		"unlocking tells the others of the change they did not hear");
	check(app->event_count==2&&lock->event_count==2,"and no one of a change they heard");
	check(!window_clipboard_test_call(headless,window_method_clipboard_read,NULL,0,NULL,0)&&
		window_device_clipboard_read_text(windowdev,0,output,3,false,&state)==0&&!memcmp(output,"two",3),
		"and leaves the clipboard as it was");
	window_client_set_locked(lock,true);
	window_client_set_locked(lock,false);
	check(headless->event_count==2,"a lock with no change behind it tells no one");
	/* A gesture reset at the head of the queue takes nothing behind it. */
	window_client_set_locked(lock,true);
	check(window_device_clipboard_set_text(app,"six",3)==0&&headless->event_count==2,"change it behind the lock again");
	headless->event_tail=0,headless->event_count=1;
	headless->events[0]=(struct window_event){
		.type=WINDOW_EVENT_GESTURE,.gesture.kind=WINDOW_SEAT_GESTURE_RESET,
	};
	window_client_set_locked(lock,false);
	check(headless->event_count==1,"a queue that takes nothing is not told by the unlock");
	headless->event_count=0;
	window_client_set_locked(lock,true);
	check(!headless->event_count,"nor by the next lock");
	window_client_set_locked(lock,false);
	check(headless->event_count==1&&
		window_clipboard_test_newest(headless)->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		window_clipboard_test_newest(headless)->clipboard.generation==windowdev->clipboard_generation,
		"but by the unlock after it");
	/* A full queue takes the news and loses its oldest event. */
	window_client_set_locked(lock,true);
	check(window_device_clipboard_set_text(app,"ten",3)==0&&headless->event_count==1,"change it behind the lock once more");
	headless->event_tail=0,headless->event_count=WINDOW_EVENT_QUEUE_SIZE;
	for(unsigned index=0;index<WINDOW_EVENT_QUEUE_SIZE;index++)
		headless->events[index]=(struct window_event){.type=WINDOW_EVENT_KEYBOARD_KEY};
	window_client_set_locked(lock,false);
	check(headless->event_count==WINDOW_EVENT_QUEUE_SIZE&&
		window_clipboard_test_newest(headless)->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		(window_clipboard_test_newest(headless)->flags&WINDOW_EVENT_OVERFLOW),
		"a full queue is told by the unlock");
	headless->event_count=0;
	window_client_set_locked(lock,true);
	window_client_set_locked(lock,false);
	check(!headless->event_count,"and not told the same again by the next one");
	check(window_clipboard_test_lock_waits(lock,&windowdev->clipboard_lock,true),
		"the output does not lock while the clipboard is read");
	check(window_clipboard_test_lock_waits(lock,&windowdev->clipboard_update_lock,false),
		"nor unlock while a change is told");
	check(window_clipboard_test_lock_waits(lock,&windowdev->clipboard_update_lock,true),"nor lock then");
	window_client_set_locked(lock,false);
	window_clipboard_test_lock_race(lock,app,headless);
	window_device_clipboard_destroy(windowdev);
	free(clients);
	free(windowdev);
}
#endif

void test_window_clipboard(void){
	static const char first[]="alpha \xe2\x82\xac";
	static const char replacement[]="replacement";
	static const uint8_t invalid[]={0xe0,0x80,0x80};
	window_device*windowdev;
	window_client*owner,*observer;
	window_clipboard_state status,read;
	struct window_event*event;
	char exact[sizeof(first)]={0};
	char truncated[4]={0};
	char unchanged[3]={'x','y','z'};
	uint64_t generation;
	uintn_t flags;
	unsigned observer_events;
	bool pending_set;
	window_clipboard_store_test_basics();
#ifdef CONFIG_SELFTEST
	window_clipboard_store_test_transaction();
	window_clipboard_test_lock();
#endif
	windowdev=calloc(1,sizeof(*windowdev));
	owner=malloc(sizeof(*owner));
	observer=malloc(sizeof(*observer));
	if(unlikely(!windowdev||!owner||!observer)){
		free(owner);
		free(observer);
		free(windowdev);
		check(false,"clipboard test allocates its device and clients");
		return;
	}
	mutex_init(&windowdev->lock,"window-clipboard-test-device");
	spinlock_init(&windowdev->clients_lock);
	window_device_clipboard_init(windowdev);
	window_clipboard_test_client_init(owner,windowdev,701,41);
	window_clipboard_test_client_init(observer,windowdev,702,42);
	owner->next=observer;
	windowdev->clients=owner;
	windowdev->client_count=2;
	check(
		window_device_clipboard_set_text(owner,first,sizeof(first)-1)==0&&
		window_device_clipboard_query(windowdev,&status)==0&&
		status.owned&&status.format==WINDOW_CLIPBOARD_FORMAT_UTF8&&
		status.generation==2&&status.length==sizeof(first)-1&&
		status.owner_window_id==701&&status.owner_pid==41,
		"clipboard set publishes bounded UTF-8 ownership and generation metadata"
	);
	event=window_clipboard_test_newest(owner);
	check(
		owner->event_count==1&&event->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		(event->flags&(WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET))==
			(WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET)&&event->window_id==701&&
		event->clipboard.generation==2&&event->clipboard.length==sizeof(first)-1&&
		event->clipboard.owner_window_id==701&&event->clipboard.owner_pid==41,
		"clipboard owner receives a directed changed event with immutable metadata"
	);
	event=window_clipboard_test_newest(observer);
	check(observer->event_count == 1 &&
		      event->type == WINDOW_EVENT_CLIPBOARD_CHANGED &&
		      (event->flags & WINDOW_EVENT_GLOBAL) &&
		      !(event->flags & WINDOW_EVENT_HAS_TARGET) &&
		      event->window_id == WINDOW_UAPI_ID_AUTO &&
		      event->clipboard.owner_window_id == WINDOW_UAPI_ID_AUTO &&
		      !event->clipboard.owner_pid && !owner->users &&
		      !observer->users,
	      "other clients receive a global change event and release their lifetime references");
	check(
		window_device_clipboard_read_text(windowdev,0,NULL,0,false,&read)==0&&
		read.generation==status.generation&&read.length==sizeof(first)-1&&!read.copied,
		"zero-capacity clipboard read probes the current generation and exact byte length"
	);
	check(
		window_device_clipboard_read_text(
			windowdev,status.generation,unchanged,sizeof(unchanged),false,&read
		)==ENOSPC&&!read.copied&&!memcmp(unchanged,"xyz",sizeof(unchanged)),
		"short clipboard reads fail atomically without the explicit truncation flag"
	);
	check(
		window_device_clipboard_read_text(
			windowdev,status.generation,truncated,sizeof(truncated),true,&read
		)==0&&read.copied==sizeof(truncated)&&read.length==sizeof(first)-1&&
		!memcmp(truncated,first,sizeof(truncated)),
		"explicit clipboard truncation copies a bounded UTF-8 byte prefix and retains total length"
	);
	check(
		window_device_clipboard_read_text(
			windowdev,status.generation,exact,sizeof(first)-1,false,&read
		)==0&&read.copied==sizeof(first)-1&&!memcmp(exact,first,sizeof(first)-1),
		"clipboard read returns the exact immutable selection snapshot"
	);
	generation=status.generation;
	check(
		window_device_clipboard_set_text(observer,invalid,sizeof(invalid))==EILSEQ&&
		window_device_clipboard_query(windowdev,&status)==0&&status.generation==generation,
		"invalid UTF-8 is rejected without changing clipboard ownership or generation"
	);
	owner->event_tail=owner->event_count=0;
	observer->event_tail=observer->event_count=0;
	check(
		window_device_clipboard_set_text(observer,replacement,sizeof(replacement)-1)==0&&
		window_device_clipboard_query(windowdev,&status)==0&&status.generation==generation+1&&
		status.owner_window_id==702&&status.owner_pid==42&&
		window_device_clipboard_read_text(
			windowdev,generation,exact,sizeof(exact),false,&read
		)==EAGAIN&&read.generation==status.generation,
		"clipboard replacement transfers ownership and rejects stale-generation reads"
	);
	owner->event_tail=0,owner->event_count=WINDOW_EVENT_QUEUE_SIZE;
	owner->event_overflow=false;
	generation=status.generation;
	check(
		window_device_clipboard_set_text(observer,first,sizeof(first)-1)==0&&
		owner->event_count==WINDOW_EVENT_QUEUE_SIZE&&owner->event_tail==1&&
		window_clipboard_test_newest(owner)->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		(window_clipboard_test_newest(owner)->flags&WINDOW_EVENT_OVERFLOW)&&
		window_clipboard_test_newest(owner)->clipboard.generation==generation+1&&
		!owner->users&&!observer->users,
		"clipboard notification uses normal queue overflow recovery without retaining client references"
	);
	/* Admit Set before unlinking the client, then resume it after owner release. */
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	pending_set=window_client_get_locked(observer);
	observer->closing=true;
	observer->listed=observer->has_window=false;
	owner->next=NULL;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	observer_events=observer->event_count;
	window_device_clipboard_release_owner(observer);
	check(
		window_device_clipboard_query(windowdev,&status)==0&&
		status.generation==generation+2&&!status.owned&&
		status.format==WINDOW_CLIPBOARD_FORMAT_NONE&&!status.length&&
		status.owner_window_id==WINDOW_UAPI_ID_AUTO&&!status.owner_pid,
		"closing the clipboard owner clears selection data and advances generation"
	);
	event=window_clipboard_test_newest(owner);
	check(
		event->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&event->flags&WINDOW_EVENT_GLOBAL&&
		!(event->flags&WINDOW_EVENT_HAS_TARGET)&&event->clipboard.generation==generation+2&&
		event->clipboard.format==WINDOW_CLIPBOARD_FORMAT_NONE&&
		observer->event_count==observer_events&&!owner->users&&observer->users==1,
		"owner-close clear notifies surviving clients without queueing into the closing owner"
	);
	check(
		window_device_clipboard_read_text(windowdev,0,NULL,0,false,&read)==ENODATA&&
		read.generation==status.generation&&read.format==WINDOW_CLIPBOARD_FORMAT_NONE,
		"empty clipboard reads report ENODATA with current generation metadata"
	);
	check(
		pending_set&&window_device_clipboard_set_text(observer,replacement,sizeof(replacement)-1)==EBADF&&
		window_device_clipboard_query(windowdev,&status)==0&&
		status.generation==generation+2&&!status.owned&&!status.length&&
		!window_clipboard_store_used()&&!window_clipboard_store_metadata_used(),
		"a late Set holding a closing client reference cannot restore the cleared clipboard"
	);
	if(pending_set)window_client_put(observer);
	window_device_clipboard_destroy(windowdev);
	window_device_clipboard_init(windowdev);
	owner->closing=owner->closed=false;
	owner->has_window=false;
	owner->window_id=WINDOW_UAPI_ID_AUTO;
	owner->event_tail=owner->event_count=0;
	observer->closing=observer->closed=false;
	observer->listed=observer->has_window=true;
	observer->event_tail=observer->event_count=0;
	owner->next=observer;
	windowdev->clients=owner;
	windowdev->client_count=2;
	check(
		window_device_clipboard_set_text(owner,first,sizeof(first)-1)==0&&
		window_device_clipboard_query(windowdev,&status)==0&&status.owned&&
		status.owner_window_id==WINDOW_UAPI_ID_AUTO&&status.owner_pid==41&&
		owner->event_count==1&&window_clipboard_test_newest(owner)->flags==WINDOW_EVENT_GLOBAL&&
		window_clipboard_test_newest(owner)->window_id==WINDOW_UAPI_ID_AUTO&&
		observer->event_count==1&&window_clipboard_test_newest(observer)->flags==WINDOW_EVENT_GLOBAL,
		"a headless clipboard owner receives the global event without advertising an AUTO target"
	);
	window_device_clipboard_destroy(windowdev);
	free(owner);
	free(observer);
	free(windowdev);
}
