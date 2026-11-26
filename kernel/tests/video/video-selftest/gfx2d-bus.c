/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include"../../../video/window/device-private.h"
#include<kernel/interaction/display/gfx2d.h>
#include<stdlib.h>

typedef struct gfx2d_bus_test{
	window_device dev;
	ipcbus_kconn*conn;
	ipcbus_writer writer;
	uint8_t reply[2048] __attribute__((aligned(8)));
	size_t length;
	uint32_t client;
}gfx2d_bus_test;

static void gfx2d_bus_int(gfx2d_bus_test*t,const char*key,int64_t value){
	ipcbus_write_key(&t->writer,key);
	ipcbus_write_int(&t->writer,value);
}

static void gfx2d_bus_begin(gfx2d_bus_test*t){
	ipcbus_writer_init(&t->writer,NULL,0);
	ipcbus_write_map_begin(&t->writer);
	if(t->client)gfx2d_bus_int(t,"client",t->client);
}

static int gfx2d_bus_call(gfx2d_bus_test*t,const char*method,file*memfd){
	const void*data;
	size_t length;
	int status=0,r;
	ipcbus_write_map_end(&t->writer);
	r=ipcbus_writer_finish(&t->writer,&data,&length);
	if(!r)r=ipcbus_kconn_call_files(t->conn,t->dev.path,method,data,length,
		memfd?&memfd:NULL,memfd?1:0,t->reply,sizeof(t->reply),&t->length,&status,0);
	ipcbus_writer_fini(&t->writer);
	return r?:-status;
}

static uint64_t gfx2d_bus_number(gfx2d_bus_test*t,const char*key){
	int64_t value=0;
	(void)ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),key),&value);
	return (uint64_t)value;
}

static void gfx2d_bus_layout(gfx2d_bus_test*t){
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"width",4);
	gfx2d_bus_int(t,"height",4);
	gfx2d_bus_int(t,"stride",16);
	gfx2d_bus_int(t,"format",FORMAT_ARGB8888);
}

static void gfx2d_bus_profile(gfx2d_engine*engine,ipcbus_writer*writer){
	unsigned*calls=engine->private_data;
	(*calls)++;
	ipcbus_write_key(writer,"probe");
	ipcbus_write_int(writer,engine->registered&&engine->callbacks?777:0);
}

void test_gfx2d_bus(void){
	static const gfx2d_ops profile_ops={.profile=gfx2d_bus_profile};
	unsigned profile_calls=0;
	gfx2d_engine engine={.name="profile-test",.ops=&profile_ops,.private_data=&profile_calls};
	display_test_state display_state={
		.modes={{.id=0,.width=2,.height=2,.stride=8,.buffer_length=16,.format=FORMAT_RGBA8888}},
	};
	uint8_t display_pixels[16];
	device display_device={
		.driver=&display_test_driver.driver,.data=&display_state,
	};
	gfx2d_bus_test*t=zalloc(sizeof(*t));
	ipcbus_kconn*other=NULL;
	gfx_bo*bo=NULL;
	file*commands=NULL;
	shmem_kmapping*mapping=NULL;
	void*data=NULL;
	uint32_t id=0;
	uint64_t seq=0;
	bool registered=false;
	bool display_registered=false;
	bool profile_registered=false;
	int r;
	if(!t){check(false,"gfx2d allocates bus test state");return;}
	mutex_init(&t->dev.lock,"gfx2d-bus-test");
	mutex_init(&t->dev.endpoint_lifetime_lock,"gfx2d-bus-test-endpoint");
	spinlock_init(&t->dev.clients_lock);
	window_device_clipboard_init(&t->dev);
	r=display_device_init_private(&display_state.display,&display_device,display_pixels,
		sizeof(display_pixels),display_state.modes,1,0);
	if(!r)display_registered=true,t->dev.display=&display_device;
	strlcpy(t->dev.path,"/kernel/window/gfx2d-test",sizeof(t->dev.path));
	if(!r)t->dev.registered=true,r=window_bus_register(&t->dev);
	if(!r)registered=true;
	if(!r)r=ipcbus_kconn_create(0,&t->conn);
	if(!r)r=ipcbus_kconn_create(0,&other);
	if(!r)r=gfx_bo_create(4,4,16,FORMAT_ARGB8888,&bo);
	check(!r,"gfx2d publishes window bus methods and creates two bus owners");
	if(r)goto out;
	gfx2d_bus_begin(t);
	r=gfx2d_bus_call(t,"Open",NULL);
	t->client=gfx2d_bus_number(t,"client");
	check(!r&&t->client,"gfx2d uses an open window client without creating a surface");
	if(r||!t->client)goto out;
	r=gfx2d_engine_register(&engine);
	if(!r)profile_registered=true;
	if(r)goto out;
	gfx2d_bus_begin(t);
	r=gfx2d_bus_call(t,"Gfx2dInfo",NULL);
	check(!r&&!profile_calls,"engine discovery does not invoke optional diagnostics");
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"profile");
	ipcbus_write_bool(&t->writer,true);
	r=gfx2d_bus_call(t,"Gfx2dInfo",NULL);
	ipcbus_view profiles=ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),"profiles");
	int64_t probe=0;
	bool found=false;
	for(size_t i=0;i<ipcbus_view_count(profiles);i++)
		if(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(profiles,i),"probe"),&probe)&&probe==777)found=true;
	check(!r&&found&&profile_calls==1&&!engine.callbacks,
		"on-demand engine diagnostics run once under a live callback reference");
	r=ipcbus_kproperty_get(t->dev.path,"Engines",t->reply,sizeof(t->reply),&t->length,NULL);
	check(!r&&ipcbus_view_count(ipcbus_view_root(t->reply,t->length,NULL))>=3,
		"gfx2d Engines property includes the adapted backends and CPU");
	gfx2d_bus_layout(t);
	r=gfx2d_bus_call(t,"BoCreate",NULL);
	id=gfx2d_bus_number(t,"bo");
	check(!r&&id,"gfx2d BoCreate returns a client-owned buffer handle");
	if(r||!id)goto out;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"bo",id);
	check(!gfx2d_bus_call(t,"BoRelease",NULL),"gfx2d BoRelease drops a created buffer");
	gfx2d_bus_layout(t);
	ipcbus_write_key(&t->writer,"shm");
	ipcbus_write_shm(&t->writer,0,0,64,true);
	r=gfx2d_bus_call(t,"BoImport",bo->memfd);
	id=gfx2d_bus_number(t,"bo");
	check(!r&&id,"gfx2d BoImport receives a sealed memfd through IPCBUS");
	if(r||!id)goto out;
	ipcbus_kconn*owner=t->conn;
	t->conn=other;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"bo",id);
	check(gfx2d_bus_call(t,"BoRelease",NULL)==ENOENT,"gfx2d rejects handles used from another bus");
	t->conn=owner;
	struct gfx2d_cmd cmd={.op=GFX2D_FILL,.dst=id,.to={0,0,4,4},.argb=0xff123456};
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,GFX2D_V1_SIZE-1);
	check(gfx2d_bus_call(t,"Submit",NULL)==EINVAL,"gfx2d IPC rejects truncated command records");
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION+1);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,sizeof(cmd));
	check(gfx2d_bus_call(t,"Submit",NULL)==ENOTSUP,"gfx2d IPC rejects unknown ABI versions");
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION);
	ipcbus_write_key(&t->writer,"ops");
	cmd.op=GFX2D_OP_COUNT;
	ipcbus_write_blob(&t->writer,&cmd,sizeof(cmd));
	check(gfx2d_bus_call(t,"Submit",NULL)==EINVAL,"gfx2d v2 rejects unknown operations without advancing the queue");
	cmd.op=GFX2D_FILL;
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,GFX2D_V1_SIZE);
	r=gfx2d_bus_call(t,"Submit",NULL);
	seq=gfx2d_bus_number(t,"seq");
	check(!r&&seq==1,"gfx2d Submit returns the first release sequence");
	if(r)goto out;
	size_t bytes=GFX2D_MAX_OPS*sizeof(cmd);
	r=shmem_file_create("gfx2d-commands",bytes,FILE_READ|FILE_WRITE,&commands);
	if(!r)shmem_allow_sealing(commands);
	if(!r)r=shmem_add_seals(commands,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
	if(!r)r=shmem_kmap(commands,0,bytes,true,&mapping,&data);
	if(!r){
		for(unsigned i=0;i<GFX2D_MAX_OPS;i++)memcpy((uint8_t*)data+i*sizeof(cmd),&cmd,sizeof(cmd));
		gfx2d_bus_begin(t);
		gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION);
		ipcbus_write_key(&t->writer,"ops_shm");
		ipcbus_write_shm(&t->writer,0,0,bytes,false);
		r=gfx2d_bus_call(t,"Submit",commands);
		seq=gfx2d_bus_number(t,"seq");
		memset(data,0xff,bytes);
	}
	check(!r&&seq==2,"gfx2d snapshots a shared command list larger than an IPC payload");
	if(r)goto out;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"bo",id);
	check(!gfx2d_bus_call(t,"BoRelease",NULL),"gfx2d releases a handle while its submission retains the BO");
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"seq",seq);
	gfx2d_bus_int(t,"timeout",2000);
	r=gfx2d_bus_call(t,"Wait",NULL);
	bool same=!r;
	for(unsigned i=0;i<16;i++){
		uint8_t*p=(uint8_t*)bo->cpu+i*4;
		same&=p[0]==255&&p[1]==0x12&&p[2]==0x34&&p[3]==0x56;
	}
	check(same,"gfx2d Wait observes writes through the original shared mapping");
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,GFX2D_V1_SIZE);
	check(gfx2d_bus_call(t,"Submit",NULL)==ENOENT,"gfx2d rejects a released BO handle");
out:
	if(profile_registered)gfx2d_engine_unregister(&engine);
	if(mapping)shmem_kunmap(mapping);
	if(commands)file_unref(commands);
	if(t->conn)ipcbus_kconn_destroy(t->conn);
	if(other)ipcbus_kconn_destroy(other);
	check(!t->dev.client_count&&!t->dev.clients,"gfx2d disconnect drains queues and releases client state");
	if(registered)window_bus_unregister(&t->dev);
	if(display_registered)check(!display_device_unregister(&display_state.display),
		"gfx2d bus display fixture unregisters");
	gfx_bo_put(bo);
	free(t);
}
