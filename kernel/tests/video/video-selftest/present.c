/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include<stdio.h>
#include"../../../drivers/interaction/display/core/display/frame-private.h"
#include<kernel/interaction/display/display-present.h>
#include<kernel/video/window-present.h>
#include"../../../video/window/device-private.h"
#include"../../../ipc/ipcbus/ipcbus-private.h"

typedef struct present_fixture{
	display_test_state display;
	device dev;
	completion entered,finish;
	unsigned commits;
	int error;
	bool delay;
	uint32_t pixels[4];
}present_fixture;

static int present_test_commit(device*dev,gfx_bo*bo,const area*dirty,display_frame_state*state,bool*retained){
	present_fixture*f=container_of((display_test_state*)dev->data,present_fixture,display);
	(void)dirty;
	*retained=true;
	f->commits++;
	complete(&f->entered);
	if(f->delay)(void)wait_for_completion(&f->finish);
	if(f->error)return f->error;
	if(*(uint32_t*)bo->cpu!=f->commits)return EILSEQ;
	display_frame_done(dev,display_frame_now_ns(),0);
	(void)display_frame_get(dev,state);
	return 0;
}

static const display_ops present_test_ops={.present=present_test_commit};
static const display_driver present_test_driver={.driver={.type=DRIVER_DISPLAY},.ops=&present_test_ops};

static void present_pulse(present_fixture*f,display_present_queue*q){
	display_present_queue_flush(q);
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	display_present_queue_flush(q);
}

static bool present_complete(display_present*p,bool release,int error){
	if(!p)return false;
	display_fence*fence=display_present_fence(p,release);
	display_fence_state state;
	display_fence_get_state(fence,&state);
	display_fence_put(fence);
	return state.complete&&state.error==error;
}

void test_display_present(void){
	present_fixture*f=zalloc(sizeof(*f));
	gfx_bo*a=NULL,*b=NULL,*c=NULL;
	display_present_queue*q=NULL;
	display_present*p=NULL,*second=NULL,*rejected=NULL;
	display_fence*producer=NULL;
	display_frame_state clock;
	area full={{0,0},{2,2}};
	int r;
	check(f!=NULL,"fenced present fixture allocation");
	if(!f)return;
	f->dev=(device){.driver=&present_test_driver.driver,.data=&f->display};
	f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	completion_init(&f->entered,"present-entered");
	completion_init(&f->finish,"present-finish");
	r=display_device_init_private(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),
		f->display.modes,1,0);
	check(!r,"fenced output initializes without changing legacy flushes");
	if(r){free(f);return;}
	q=display_present_queue_get(f->display.display.endpoint);
	producer=display_fence_create();
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&a);
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&b);
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&c);
	check(q&&producer&&!r,"two buffers and their producer fence allocate");
	if(!q||!producer||r)goto out;
	*(uint32_t*)a->cpu=1,*(uint32_t*)b->cpu=2;
	(void)display_frame_get(&f->dev,&clock);
	r=display_present_submit(q,clock.generation,a,&full,producer,0,11,&p);
	if(!r)r=display_present_submit(q,clock.generation,b,&full,NULL,0,12,&second);
	check(!r,"two-buffer FIFO accepts two immutable frames");
	check(display_present_submit(q,clock.generation,c,&full,NULL,0,13,&rejected)==EAGAIN&&!rejected,
		"exhausted credits reject without consuming a request");
	present_pulse(f,q);
	check(!f->commits&&!present_complete(p,false,0),"a delayed producer blocks FIFO and TE cannot present it");
	display_fence_state ready={0};
	f->delay=true;
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	display_present_queue_flush(q);
	check(!f->commits,"producer readiness still waits for the next timing opportunity");
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(!wait_for_completion_timeout(&f->entered,1000)&&!present_complete(p,false,0)&&
		!present_complete(p,true,0),"backend acceptance cannot signal presentation or release before transfer done");
	f->delay=false;
	complete(&f->finish);
	display_present_queue_flush(q);
	check(f->commits==1&&present_complete(p,false,0)&&!present_complete(p,true,0),
		"the first presented source stays pinned until a distinct successor boundary");
	present_pulse(f,q);
	check(f->commits==2&&present_complete(p,false,0)&&present_complete(second,false,0),
		"producer readiness drains accepted FIFO in order");
	check(present_complete(p,true,0)&&!present_complete(second,true,0),
		"successor retirement releases the old source while the active source stays pinned");
	*(uint32_t*)a->cpu=0xdeadbeef;
	check(*(uint32_t*)b->cpu==2,"released-buffer poison does not overwrite active storage");
	display_present_quiesced(&f->dev);
	display_present_queue_flush(q);
	check(present_complete(second,true,0),"confirmed stop releases the active source");
	display_present_put(p),p=NULL;
	display_present_put(second),second=NULL;
	display_fence_put(producer);
	producer=display_fence_create();
	r=display_present_submit(q,clock.generation,a,&full,producer,0,14,&p);
	check(!r&&!display_present_cancel(p)&&present_complete(p,false,ECANCELED)&&
		!present_complete(p,true,0),"canceled unsubmitted work retains an unfinished producer");
	check(display_present_submit(q,clock.generation,a,&full,NULL,0,140,&rejected)==EBUSY,
		"cancellation cannot bypass an unfinished producer's immutable storage ownership");
	r=display_present_submit(q,clock.generation,b,&full,producer,0,141,&second);
	check(!r&&!display_present_cancel(second)&&
		display_present_submit(q,clock.generation,c,&full,NULL,0,142,&rejected)==EAGAIN,
		"canceled unfinished producers retain bounded admission credits");
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	check(present_complete(p,true,0),"canceled source releases only after producer retirement");
	display_present_put(second),second=NULL;
	display_present_put(p),p=NULL;
	display_fence_put(producer);
	producer=display_fence_create();
	r=display_present_submit(q,clock.generation,a,&full,producer,0,15,&p);
	ready.error=EIO;
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	display_present_queue_flush(q);
	check(!r&&present_complete(p,false,EIO)&&present_complete(p,true,EIO)&&f->commits==2,
		"producer failure never submits incomplete pixels");
	display_present_put(p),p=NULL;
	*(uint32_t*)c->cpu=3,f->error=ETIMEDOUT;
	r=display_present_submit(q,clock.generation,c,&full,NULL,0,16,&p);
	display_present_queue_flush(q);
	present_pulse(f,q);
	check(!r&&present_complete(p,false,ETIMEDOUT)&&!present_complete(p,true,0),
		"hardware timeout fails presentation but never promises safe release");
	display_present_quiesced(&f->dev);
	display_present_queue_flush(q);
	check(present_complete(p,true,0),"quiescence retires quarantined storage");
	display_present_put(p),p=NULL;
	display_frame_mode_changed(&f->display.display);
	flush_work(&f->display.display.frame_clock->work);
	display_present_queue_flush(q);
	check(display_present_submit(q,clock.generation,c,&full,NULL,0,17,&rejected)==ESTALE,
		"configuration generation rejects old presentation tokens");
	(void)display_frame_get(&f->dev,&clock);
	display_fence_put(producer);
	producer=display_fence_create();
	area invalid={{UINT64_MAX,0},{2,2}};
	check(display_present_submit(q,clock.generation,a,&invalid,NULL,0,170,&rejected)==EINVAL,
		"wrapped damage origin cannot enter the presentation FIFO");
	f->error=0;
	r=display_present_submit(q,clock.generation,a,&full,producer,0,171,&p);
	*(uint32_t*)b->cpu=4;
	if(!r)r=display_present_submit(q,clock.generation,b,&full,NULL,0,172,&second);
	display_present_queue_flush(q);
	check(!r&&!display_present_cancel(p),"cancel the FIFO head with an unfinished producer");
	present_pulse(f,q);
	check(f->commits==4&&present_complete(second,false,0)&&!present_complete(p,true,0),
		"cancel wakes the ready successor without releasing the unfinished producer");
	display_present_quiesced(&f->dev);
	display_present_queue_flush(q);
	ready.error=0;
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	display_present_put(p),p=NULL;
	display_present_put(second),second=NULL;
	display_fence_put(producer);
	producer=display_fence_create();
	r=display_present_submit(q,clock.generation,c,&full,producer,0,18,&p);
	check(!r,"hotplug fixture accepts an unfinished producer");
out:
	display_present_put(second);
	display_present_quiesced(&f->dev);
	if(q)display_present_queue_flush(q);
	check(!display_device_unregister(&f->display.display),"presentation teardown preserves endpoint lifetime");
	if(q){
		check(display_present_submit(q,clock.generation,a,&full,NULL,0,19,&rejected)==ENODEV,
			"hot-unplug rejects new presentation on an old queue");
		if(p){
			check(present_complete(p,false,ENODEV)&&!present_complete(p,true,0),
				"hotplug cancels unsubmitted work without releasing its producer early");
			display_fence_state final={0};
			(void)display_fence_signal(producer,&final);
			flush_workqueue(system_wq);
			check(present_complete(p,true,0),"late producer retirement remains safe after output destruction");
		}
		display_present_queue_put(q);
	}
	display_present_put(p);
	display_fence_put(producer);
	gfx_bo_put(a),gfx_bo_put(b),gfx_bo_put(c);
	free(f);
}

typedef struct present_bus_fixture{
	ipcbus_kconn*connection;
	ipcbus_writer writer;
	uint64_t storage[256],reply[512];
	size_t length;
	int status;
}present_bus_fixture;

static void present_bus_begin(present_bus_fixture*t,uint64_t client){
	ipcbus_writer_init(&t->writer,t->storage,sizeof(t->storage));
	ipcbus_write_map_begin(&t->writer);
	ipcbus_write_key(&t->writer,"client");
	ipcbus_write_int(&t->writer,(int64_t)client);
}

static void present_bus_number(present_bus_fixture*t,const char*key,uint64_t value){
	ipcbus_write_key(&t->writer,key);
	ipcbus_write_int(&t->writer,(int64_t)value);
}

static int present_bus_call(present_bus_fixture*t,const char*path,const char*method){
	const void*data;
	size_t length;
	ipcbus_write_map_end(&t->writer);
	int r=ipcbus_writer_finish(&t->writer,&data,&length);
	if(!r)r=ipcbus_kconn_call(t->connection,path,method,data,length,t->reply,sizeof(t->reply),
		&t->length,&t->status,1000);
	ipcbus_writer_fini(&t->writer);
	return r?:t->status<0?-t->status:t->status;
}

static uint64_t present_bus_result(present_bus_fixture*t,const char*key){
	int64_t value=0;
	(void)ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),key),&value);
	return (uint64_t)value;
}

void test_display_present_bus(void){
	present_fixture*f=zalloc(sizeof(*f));
	present_bus_fixture*t=zalloc(sizeof(*t));
	ipcbus_kconn*foreign=NULL;
	uint64_t client=0,other=0,manager=0,buffer=0,present=0,release=0,bo=0;
	char path[96],window_path[32];
	display_record record;
	display_frame_state clock;
	gfx_bo*source=NULL;
	int r=ENOMEM;
	check(f&&t,"present bus fixture allocation");
	if(!f||!t){free(f);free(t);return;}
	f->dev=(device){.driver=&present_test_driver.driver,.data=&f->display,.status=DEVICE_STARTED};
	f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	completion_init(&f->entered,"bus-present-entered");
	completion_init(&f->finish,"bus-present-finish");
	r=display_device_init(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),f->display.modes,1,0);
	check(!r,"public fake output exposes fenced output methods");
	if(r){free(f);free(t);return;}
	(void)display_endpoint_record_get(f->display.display.endpoint,&record);
	snprintf(path,sizeof(path),"/kernel/display/output%llu",(unsigned long long)record.id);
	window_device*output=window_device_acquire_display(&f->dev);
	if(output){strlcpy(window_path,output->path,sizeof(window_path));window_device_release_output(output);}
	r=output?ipcbus_kconn_create(65536,&t->connection):ENODEV;
	if(!r)r=ipcbus_kconn_create(65536,&foreign);
	check(!r,"present transport and window ownership fixture starts");
	if(r)goto out;
	present_bus_begin(t,0);
	r=present_bus_call(t,path,"Open");
	client=present_bus_result(t,"client");
	check(!r&&client,"fenced bus client opens");
	present_bus_begin(t,client);
	r=present_bus_call(t,path,"ImportBuffer");
	check(r==EPERM,"an observer cannot import a compositor buffer");
	present_bus_begin(t,0);
	r=present_bus_call(t,window_path,"Open");
	manager=present_bus_result(t,"client");
	present_bus_begin(t,manager);
	if(!r)r=present_bus_call(t,window_path,"ManagerClaim");
	check(!r&&manager,"only the output manager is authorized to present");
	if(r)goto out;
	present_bus_begin(t,manager);
	present_bus_number(t,"width",2);
	present_bus_number(t,"height",2);
	present_bus_number(t,"stride",8);
	present_bus_number(t,"format",FORMAT_BGRA8888);
	r=present_bus_call(t,window_path,"BoCreate");
	bo=present_bus_result(t,"bo");
	check(!r&&bo,"existing window BO transport supplies immutable output storage");
	if(r)goto out;
	present_bus_begin(t,client);
	ipcbus_write_key(&t->writer,"bo");
	ipcbus_write_map_begin(&t->writer);
	ipcbus_write_key(&t->writer,"window_path");
	ipcbus_write_string(&t->writer,window_path);
	present_bus_number(t,"client",manager);
	present_bus_number(t,"id",bo);
	ipcbus_write_map_end(&t->writer);
	r=present_bus_call(t,path,"ImportBuffer");
	buffer=present_bus_result(t,"buffer");
	check(!r&&buffer,"ImportBuffer resolves a same-bus BO without exposing DMA addresses");
	if(r)goto out;
	r=window_display_bo(&f->dev,t->connection->id,window_path,(uint32_t)manager,(uint32_t)bo,&source);
	check(!r&&source,"kernel fixture references imported producer storage");
	if(r)goto out;
	*(uint32_t*)source->cpu=1;
	(void)display_frame_get(&f->dev,&clock);
	present_bus_begin(t,client);
	present_bus_number(t,"generation",clock.generation);
	present_bus_number(t,"buffer",buffer);
	present_bus_number(t,"acquire",0);
	present_bus_number(t,"target_sequence",0);
	present_bus_number(t,"cookie",101);
	r=present_bus_call(t,path,"PresentBuffer");
	present=present_bus_result(t,"present_id"),release=present_bus_result(t,"release_fence");
	check(!r&&present&&release,"PresentBuffer returns separate queryable result and release fence");
	if(r)goto out;
	present_bus_begin(t,client);
	present_bus_number(t,"buffer",buffer);
	check(!present_bus_call(t,path,"ReleaseBuffer"),"dropping the import handle preserves accepted ownership");
	ipcbus_kconn*own=t->connection;
	t->connection=foreign;
	present_bus_begin(t,0);
	r=present_bus_call(t,path,"Open");
	other=present_bus_result(t,"client");
	present_bus_begin(t,other);
	present_bus_number(t,"fence",release);
	check(!r&&present_bus_call(t,path,"GetFence")==ENOENT,"foreign bus cannot resolve an existing fence token");
	t->connection=own;
	present_pulse(f,f->display.display.present_queue);
	present_bus_begin(t,client);
	present_bus_number(t,"present_id",present);
	r=present_bus_call(t,path,"GetPresent");
	bool completed=false;
	(void)ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),"complete"),&completed);
	check(!r&&completed&&!present_bus_result(t,"error")&&f->commits==1,
		"fence queries remain authoritative without reading advisory events");
	present_bus_begin(t,client);
	present_bus_number(t,"fence",release);
	present_bus_number(t,"timeout_ms",0);
	r=present_bus_call(t,path,"WaitFence");
	completed=true;
	(void)ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),"complete"),&completed);
	check(!r&&!completed,"presented active buffer has an unsignaled release fence");
out:
	gfx_bo_put(source);
	ipcbus_kconn_destroy(t->connection);
	ipcbus_kconn_destroy(foreign);
	display_present_quiesced(&f->dev);
	if(f->display.display.present_queue)display_present_queue_flush(f->display.display.present_queue);
	check(!display_device_unregister(&f->display.display),"bus client death and output teardown drain accepted references");
	free(t),free(f);
}
