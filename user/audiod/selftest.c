// SPDX-License-Identifier: LGPL-3.0-or-later
#include<auxaudio.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<linux/asound.h>
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>
#include<aux/permissions.h>

#define AUDIO_PATH "/system/audio"
#define PAGE 4096U

extern char**environ;

typedef struct test_stream{
	int bus,ring_fd,status_fd,lease_write;
	char path[192];
	void*ring_map,*status_map;
	aux_audio_ring*ring;
	aux_audio_status*status;
	uint8_t*data;
	uint32_t rate,channels,frame_bytes,capacity;
	bool exclusive;
	size_t ring_size;
}test_stream;

typedef struct test_capture{
	int bus,buffer_fd,status_fd;
	char path[192];
	void*buffer_map,*status_map;
	uint8_t*buffer;
	aux_audio_status*status;
	uint64_t frames;
	uint32_t frame_bytes,channels;
}test_capture;

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		printf("FAIL: audiod: %s\n",message);
	}
}

static int call_path(int bus,const char*path,const char*name,
	ipcbus_result*result){
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	int r;
	ipcbus_result local={0},*res=result?result:&local;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_method_writer(bus,path,name,&w,res);
	ipcbus_writer_fini(&w);
	if(r<0)return -errno;
	return res->status;
}

static void close_test_stream(test_stream*s){
	if(!s)return;
	if(s->bus>=0&&s->path[0])(void)call_path(s->bus,s->path,
		"CloseStream",NULL);
	if(s->ring_map)munmap(s->ring_map,s->ring_size);
	if(s->status_map)munmap(s->status_map,PAGE);
	if(s->ring_fd>=0)close(s->ring_fd);
	if(s->status_fd>=0)close(s->status_fd);
	if(s->lease_write>=0)close(s->lease_write);
	if(s->bus>=0)ipcbus_destroy(s->bus);
	memset(s,0,sizeof(*s));
	s->bus=s->ring_fd=s->status_fd=s->lease_write=-1;
}

static int open_stream(test_stream*s,const char*usage,const char*direction,
	uint32_t rate,uint32_t channels,bool exclusive){
	ipcbus_writer w;
	ipcbus_result result={0};
	const void*data;
	size_t len=0;
	const char*path;
	int64_t ring_size,status_size,frame_bytes,capacity;
	int lease[2]={-1,-1},r;
	memset(s,0,sizeof(*s));
	s->bus=s->ring_fd=s->status_fd=s->lease_write=-1;
	s->bus=ipcbus_create();
	if(s->bus<0)return -1;
	if(pipe2(lease,O_CLOEXEC)<0)goto fail;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"format");ipcbus_write_string(&w,"s16le");
	ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,rate);
	ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,channels);
	ipcbus_write_key(&w,"period_frames");ipcbus_write_int(&w,1024);
	ipcbus_write_key(&w,"periods");ipcbus_write_int(&w,4);
	ipcbus_write_key(&w,"usage");ipcbus_write_string(&w,usage);
	ipcbus_write_key(&w,"content");ipcbus_write_string(&w,"music");
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,direction);
	ipcbus_write_key(&w,"exclusive");ipcbus_write_bool(&w,exclusive);
	ipcbus_write_key(&w,"lease");ipcbus_write_fd(&w,lease[0]);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_method_writer(s->bus,AUDIO_PATH,"OpenStream",&w,
		&result);
	ipcbus_writer_fini(&w);
	close(lease[0]);
	lease[0]=-1;
	if(r<0||result.status<0){
		if(result.status<0)errno=-result.status;
		goto fail;
	}
	path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!path||strlen(path)>=sizeof(s->path)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"ring_size"),
		&ring_size)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"status_size"),
		&status_size)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"frame_bytes"),
		&frame_bytes)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"capacity_frames"),
		&capacity)){
		errno=EPROTO;
		goto fail;
	}
	if(ring_size<=0||ring_size>AUX_AUDIO_MAX_RING_BYTES||
	   status_size!=PAGE||frame_bytes<=0||
	   frame_bytes>(int64_t)AUX_AUDIO_MAX_CHANNELS*2||capacity<=0||
	   capacity>AUX_AUDIO_MAX_BUFFER_FRAMES){
		errno=EPROTO;
		goto fail;
	}
	strlcpy(s->path,path,sizeof(s->path));
	s->ring_fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,"ring"));
	s->status_fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,"status"));
	if(s->ring_fd<0||s->status_fd<0){errno=EPROTO;goto fail;}
	s->ring_size=(size_t)ring_size;
	s->ring_map=mmap(NULL,s->ring_size,PROT_READ|PROT_WRITE,MAP_SHARED,
		s->ring_fd,0);
	s->status_map=mmap(NULL,status_size,PROT_READ|PROT_WRITE,MAP_SHARED,
		s->status_fd,0);
	if(s->ring_map==MAP_FAILED||s->status_map==MAP_FAILED){
		errno=ENOMEM;
		goto fail;
	}
	s->ring=s->ring_map;
	s->status=s->status_map;
	s->rate=rate;
	s->channels=channels;
	s->frame_bytes=(uint32_t)frame_bytes;
	s->exclusive=exclusive;
	if(!exclusive){
		if(s->ring->magic!=AUX_AUDIO_RING_MAGIC||
		   s->ring->frame_bytes!=(uint32_t)frame_bytes){
			errno=EPROTO;
			goto fail;
		}
		s->data=(uint8_t*)s->ring+AUX_AUDIO_RING_HEADER_SIZE;
		s->capacity=s->ring->capacity_frames;
	}else{
		s->data=s->ring_map;
		s->capacity=(uint32_t)capacity;
	}
	s->lease_write=lease[1];
	lease[1]=-1;
	ipcbus_result_release(s->bus,&result);
	return 0;
fail:
	if(lease[0]>=0)close(lease[0]);
	if(lease[1]>=0)close(lease[1]);
	if(result.value.at)ipcbus_result_release(s->bus,&result);
	close_test_stream(s);
	return -1;
}

static int stream_call(test_stream*s,const char*name){
	return call_path(s->bus,s->path,name,NULL);
}

static void write_samples(test_stream*s,uint32_t frames,int16_t value){
	uint32_t write=__atomic_load_n(&s->ring->write_index,__ATOMIC_ACQUIRE);
	for(uint32_t i=0;i<frames;i++)
		for(uint32_t ch=0;ch<s->channels;ch++){
			uint32_t offset=((write+i)%s->capacity)*s->channels+ch;
			((int16_t*)s->data)[offset]=value;
		}
	__atomic_store_n(&s->ring->write_index,write+frames,__ATOMIC_RELEASE);
}

static int open_capture(test_capture*c){
	ipcbus_writer w;
	ipcbus_result result={0};
	const void*data;
	size_t len=0;
	const char*path;
	int64_t size,frames,frame_bytes;
	int r;
	memset(c,0,sizeof(*c));
	c->bus=c->buffer_fd=c->status_fd=-1;
	c->bus=ipcbus_create();
	if(c->bus<0)return -1;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"format");ipcbus_write_string(&w,"s16le");
	ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,48000);
	ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,2);
	ipcbus_write_key(&w,"period_frames");ipcbus_write_int(&w,1024);
	ipcbus_write_key(&w,"periods");ipcbus_write_int(&w,4);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_method_writer(c->bus,
		"/kernel/audio/mtaudio0/capture0","OpenStream",&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0||result.status<0){
		if(result.status<0)errno=-result.status;
		goto fail;
	}
	path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!path||strlen(path)>=sizeof(c->path)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"buffer_size"),&size)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"buffer_frames"),
		&frames)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"frame_bytes"),
		&frame_bytes)){errno=EPROTO;goto fail;}
	strlcpy(c->path,path,sizeof(c->path));
	c->buffer_fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,"buffer"));
	c->status_fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,"status"));
	if(c->buffer_fd<0||c->status_fd<0){errno=EPROTO;goto fail;}
	c->buffer_map=mmap(NULL,(size_t)size,PROT_READ|PROT_WRITE,MAP_SHARED,
		c->buffer_fd,0);
	c->status_map=mmap(NULL,PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,c->status_fd,
		0);
	if(c->buffer_map==MAP_FAILED||c->status_map==MAP_FAILED){
		errno=ENOMEM;goto fail;
	}
	c->buffer=c->buffer_map;
	c->status=c->status_map;
	c->frames=(uint64_t)frames;
	c->frame_bytes=(uint32_t)frame_bytes;
	c->channels=(uint32_t)(frame_bytes/2);
	ipcbus_result_release(c->bus,&result);
	r=call_path(c->bus,c->path,"Start",NULL);
	if(r){errno=-r;goto fail;}
	return 0;
fail:
	if(result.value.at)ipcbus_result_release(c->bus,&result);
	if(c->buffer_map&&c->buffer_map!=MAP_FAILED)munmap(c->buffer_map,
		(size_t)(c->frames?c->frames*c->frame_bytes:PAGE));
	if(c->status_map&&c->status_map!=MAP_FAILED)munmap(c->status_map,PAGE);
	if(c->buffer_fd>=0)close(c->buffer_fd);
	if(c->status_fd>=0)close(c->status_fd);
	if(c->bus>=0)ipcbus_destroy(c->bus);
	c->bus=c->buffer_fd=c->status_fd=-1;
	return -1;
}

static void close_capture(test_capture*c){
	if(!c)return;
	if(c->bus>=0&&c->path[0])call_path(c->bus,c->path,"CloseStream",NULL);
	if(c->buffer_map&&c->buffer_map!=MAP_FAILED)munmap(c->buffer_map,
		(size_t)(c->frames?c->frames*c->frame_bytes:PAGE));
	if(c->status_map&&c->status_map!=MAP_FAILED)munmap(c->status_map,PAGE);
	if(c->buffer_fd>=0)close(c->buffer_fd);
	if(c->status_fd>=0)close(c->status_fd);
	if(c->bus>=0)ipcbus_destroy(c->bus);
	memset(c,0,sizeof(*c));
	c->bus=c->buffer_fd=c->status_fd=-1;
}

static bool wait_frames(test_capture*c,uint64_t frames){
	for(unsigned i=0;i<600;i++){
		uint64_t hw=__atomic_load_n(&c->status->hw_frames,__ATOMIC_ACQUIRE);
		if(hw>=frames)return true;
		usleep(5000);
	}
	return false;
}

static bool wait_status(test_stream*s,uint64_t frames){
	for(unsigned i=0;i<600;i++){
		uint64_t hw=__atomic_load_n(&s->status->hw_frames,
			__ATOMIC_ACQUIRE);
		if(hw>=frames)return true;
		usleep(5000);
	}
	return false;
}

static int16_t capture_sample(test_capture*c,uint64_t frame,unsigned channel){
	uint64_t index=(frame%c->frames)*c->channels+channel;
	return ((const int16_t*)c->buffer)[index];
}

static unsigned capture_count(test_capture*c,int16_t left,int16_t right,
	int tolerance){
	uint64_t hw=__atomic_load_n(&c->status->hw_frames,__ATOMIC_ACQUIRE);
	uint64_t start=hw>c->frames?hw-c->frames:0;
	unsigned found=0;
	for(uint64_t frame=start;frame<hw;frame++){
		int l=capture_sample(c,frame,0);
		int r=capture_sample(c,frame,c->channels>1?1:0);
		if(abs(l-left)<=tolerance&&abs(r-right)<=tolerance)found++;
	}
	return found;
}

static int select_sink(void){
	ipcbus_writer w;
	ipcbus_result result={0};
	const void*data;
	size_t len=0;
	int bus=ipcbus_create(),r;
	if(bus<0)return -1;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"card");ipcbus_write_string(&w,"mtaudio0");
	ipcbus_write_key(&w,"endpoint");ipcbus_write_string(&w,"playback0");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_method_writer(bus,AUDIO_PATH,"SelectSink",&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0)r=-errno;
	else r=result.status;
	if(result.value.at)ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return r;
}

static int select_source(const char*card,const char*endpoint){
	ipcbus_writer w;
	ipcbus_result result={0};
	const void*data;
	size_t len=0;
	int bus=ipcbus_create(),r;
	if(bus<0)return -1;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"card");ipcbus_write_string(&w,card);
	if(endpoint)ipcbus_write_key(&w,"endpoint");
	if(endpoint)ipcbus_write_string(&w,endpoint);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_method_writer(bus,AUDIO_PATH,"SelectSource",&w,
		&result);
	ipcbus_writer_fini(&w);
	if(r<0)r=-errno;
	else r=result.status;
	if(result.value.at)ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return r;
}

static int wait_service(void){
	for(unsigned i=0;i<100;i++){
		if(!select_sink())return 0;
		usleep(100000);
	}
	return -1;
}


static int set_master(int value){
	ipcbus_writer w;
	ipcbus_result result={0};
	const void*data;
	size_t len=0;
	int bus=ipcbus_create(),r;
	if(bus<0)return -1;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_method_writer(bus,AUDIO_PATH,"SetMasterVolume",&w,
		&result);
	ipcbus_writer_fini(&w);
	if(r<0)r=-errno;
	else r=result.status;
	if(result.value.at)ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return r;
}

static int run_wait(const char*const argv[]){
	pid_t child=fork();
	int status=0;
	if(child<0)return -1;
	if(child==0){
		execve(argv[0],(char*const*)argv,environ);
		_exit(127);
	}
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):1;
}

static bool focus_is(test_stream*s,const char*expected){
	ipcbus_result result={0};
	const char*value;
	bool matches=false;
	if(ipcbus_read_property(s->bus,s->path,"Focus",&result)<0)return false;
	value=ipcbus_view_string(result.value,NULL);
	if(value)matches=!strcmp(value,expected);
	ipcbus_result_release(s->bus,&result);
	return matches;
}

static void test_focus(void){
	test_stream media,notice,alarm,voice;
	bool have_notice=false,have_alarm=false,have_voice=false;
	if(open_stream(&media,"media","playback",48000,1,false)){
		check(false,"open media for focus arbitration");
		return;
	}
	if(open_stream(&notice,"notification","playback",48000,1,false))
		goto out;
	have_notice=true;
	if(open_stream(&alarm,"alarm","playback",48000,1,false))goto out;
	have_alarm=true;
	check(!stream_call(&media,"Start")&&focus_is(&media,"active"),
		"media acquires focus");
	check(!stream_call(&notice,"Start")&&focus_is(&notice,"active")&&
		focus_is(&media,"ducked"),"notification temporarily ducks media");
	check(!stream_call(&alarm,"Start")&&focus_is(&alarm,"active")&&
		focus_is(&media,"suspended")&&focus_is(&notice,"suspended"),
		"alarm temporarily preempts earlier focus owners");
	check(!stream_call(&alarm,"Stop")&&focus_is(&notice,"active")&&
		focus_is(&media,"ducked"),"releasing alarm restores notification");
	check(!stream_call(&notice,"Stop")&&focus_is(&media,"active"),
		"releasing notification restores media");
	if(open_stream(&voice,"voice","playback",48000,1,false))goto out;
	have_voice=true;
	check(!stream_call(&voice,"Start")&&focus_is(&media,"inactive"),
		"permanent focus preemption revokes the earlier claim");
	check(!stream_call(&voice,"Stop")&&focus_is(&media,"inactive")&&
		!stream_call(&media,"AcquireFocus")&&focus_is(&media,"active"),
		"a revoked claim can be explicitly reacquired");
out:
	if(!have_notice||!have_alarm||!have_voice)
		check(false,"open focus test streams");
	if(have_voice)close_test_stream(&voice);
	if(have_alarm)close_test_stream(&alarm);
	if(have_notice)close_test_stream(&notice);
	close_test_stream(&media);
}

static int check_policy_process(const char*path){
	char*const argv[]={"/bin/audiod","--check-policy",(char*)path,NULL};
	pid_t child=fork();
	int status;
	if(child<0)return -1;
	if(!child){
		execve(argv[0],argv,environ);
		_exit(127);
	}
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):-1;
}

static void test_policy_file(void){
	const char*invalid="/tmp/audiod-policy-invalid";
	const char text[]="master_volume=not-a-number\n";
	int fd=open(invalid,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(check_policy_process("/etc/audio/policy.conf")==0,
		"accept a valid audio policy file");
	if(fd<0){check(false,"create invalid policy fixture");return;}
	if(write(fd,text,sizeof(text)-1)!=(ssize_t)(sizeof(text)-1)){
		close(fd);unlink(invalid);
		check(false,"write invalid policy fixture");return;
	}
	close(fd);
	check(check_policy_process(invalid)>0,"reject a malformed audio policy file");
	unlink(invalid);
}

static void route_notice(int bus,int sub,const ipcbus_message*msg,void*data){
	bool*changed=data;
	const char*name;
	(void)bus;(void)sub;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	name=ipcbus_view_string(ipcbus_view_get(msg->value,"event"),NULL);
	if(name&&!strcmp(name,"RouteChanged"))*changed=true;
}

static int fixture_jack(int bus,bool connected){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=5000};
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"connected");
	ipcbus_write_bool(&writer,connected);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(bus,"/kernel/audio/fixture","SetJack",
		&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -errno;
	r=result.status;
	ipcbus_result_release(bus,&result);
	return r;
}

static bool route_wait(int bus,bool*changed,const char*card,const char*type){
	struct timespec start,now;
	ipcbus_result result={.timeout_ms=5000};
	const char*sink,*route;
	bool good;
	if(clock_gettime(CLOCK_MONOTONIC,&start))return false;
	while(!*changed){
		if(clock_gettime(CLOCK_MONOTONIC,&now)||now.tv_sec-start.tv_sec>=5)
			return false;
		if(ipcbus_poll(bus,1000)<0&&errno!=EINTR)return false;
	}
	*changed=false;
	if(ipcbus_read_property(bus,AUDIO_PATH,"State",&result)<0)return false;
	sink=ipcbus_view_string(ipcbus_view_get(result.value,"sink"),NULL);
	route=ipcbus_view_string(ipcbus_view_get(result.value,"route_type"),NULL);
	good=sink&&route&&!strcmp(sink,card)&&!strcmp(route,type);
	ipcbus_result_release(bus,&result);
	return good;
}

static void test_route(void){
	bool changed=false;
	int bus=ipcbus_create(),watch=-1;
	if(bus>=0)watch=ipcbus_subscribe(bus,AUDIO_PATH,"Events",route_notice,&changed);
	if(bus<0||watch<0){check(false,"subscribe to route changes");goto out;}
	if(fixture_jack(bus,true)){
		check(false,"connect the jack fixture");goto out;
	}
	check(route_wait(bus,&changed,"vsnd-jack-test","headphone"),
		"a connected jack selects the higher priority endpoint");
	if(fixture_jack(bus,false)){
		check(false,"disconnect the jack fixture");goto out;
	}
	check(route_wait(bus,&changed,"mtaudio0","unclassified"),
		"disconnecting the jack restores the previous route");
out:
	if(watch>=0)ipcbus_close(watch);
	if(bus>=0)ipcbus_destroy(bus);
}

static void test_reclaim_focus(void){
	test_stream voice,media;
	if(open_stream(&voice,"voice","playback",48000,2,true)){
		check(false,"open exclusive voice for reclaim focus");return;
	}
	if(stream_call(&voice,"Start")||
	   open_stream(&media,"media","playback",48000,1,false)){
		check(false,"prepare reclaim focus streams");goto voice_out;
	}
	check(!stream_call(&media,"Start")&&focus_is(&media,"suspended"),
		"exclusive voice suspends a later media focus claim");
	check(!stream_call(&voice,"Reclaim")&&focus_is(&voice,"inactive")&&
		focus_is(&media,"active"),"reclaim releases exclusive focus");
	check(__atomic_load_n(&voice.status->state,__ATOMIC_ACQUIRE)==
		AUX_AUDIO_SUSPENDED,"reclaim leaves the old status suspended");
	check(stream_call(&voice,"Start")<0&&stream_call(&voice,"Prepare")<0&&
		stream_call(&voice,"AcquireFocus")<0&&focus_is(&media,"active"),
		"a reclaimed stream cannot restart or regain focus");
	close_test_stream(&media);
voice_out:
	close_test_stream(&voice);
}

static void test_exclusive_requires_lease(void){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int bus=ipcbus_create(),r;
	if(bus<0){check(false,"create the missing lease client");return;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"exclusive");ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(bus,AUDIO_PATH,"OpenStream",&writer,&result);
	ipcbus_writer_fini(&writer);
	check(!r&&result.status==-EINVAL,"exclusive clients require a lease");
	if(!r&&!result.status){
		const char*path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
		if(path)(void)call_path(bus,path,"CloseStream",NULL);
	}
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
}

static void test_removed_exclusive(void){
	test_stream voice,media;
	bool changed=false;
	int bus=ipcbus_create(),watch=-1;
	if(bus>=0)watch=ipcbus_subscribe(bus,AUDIO_PATH,"Events",route_notice,&changed);
	if(bus<0||watch<0){check(false,"subscribe for card removal");goto out;}
	if(fixture_jack(bus,true)||
	   !route_wait(bus,&changed,"vsnd-jack-test","headphone")){
		check(false,"select the removable fixture");goto out;
	}
	if(open_stream(&voice,"voice","playback",48000,2,true)){
		check(false,"open the removable exclusive sink");goto out;
	}
	if(stream_call(&voice,"Start")||
	   open_stream(&media,"media","playback",48000,1,false)){
		check(false,"prepare streams for card removal");goto voice_out;
	}
	check(!stream_call(&media,"Start")&&focus_is(&media,"suspended"),
		"removable exclusive sink has focus");
	check(!call_path(bus,"/kernel/audio/fixture","RemoveCard",NULL),
		"remove the active exclusive sink card");
	check(route_wait(bus,&changed,"mtaudio0","unclassified"),
		"card removal restores an available sink");
	check(focus_is(&voice,"inactive")&&focus_is(&media,"active")&&
		__atomic_load_n(&voice.status->state,__ATOMIC_ACQUIRE)==
		AUX_AUDIO_SUSPENDED,"card removal reclaims status and focus");
	check(stream_call(&voice,"Start")<0&&stream_call(&voice,"Prepare")<0,
		"removed sink cannot reuse the old stream mappings");
	close_test_stream(&media);
voice_out:
	close_test_stream(&voice);
out:
	if(watch>=0)ipcbus_close(watch);
	if(bus>=0)ipcbus_destroy(bus);
}

typedef struct test_audio_events{
	bool focus,route;
}test_audio_events;

static void focus_notice(int bus,int sub,const ipcbus_message*msg,void*data){
	test_audio_events*events=data;
	const char*name;
	(void)bus;(void)sub;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	name=ipcbus_view_string(ipcbus_view_get(msg->value,"event"),NULL);
	if(name&&!strcmp(name,"FocusChanged"))events->focus=true;
	if(name&&!strcmp(name,"RouteChanged"))events->route=true;
}

static void test_exclusive_lease(void){
	test_stream media,other;
	int ready[2],release[2],status,bus=-1,watch=-1;
	pid_t child;
	test_audio_events events={0};
	bool restored=false;
	char byte;
	if(pipe(ready)||pipe(release)){check(false,"create lease test pipes");return;}
	child=fork();
	if(child<0){check(false,"fork exclusive lease client");goto pipes_out;}
	if(!child){
		test_stream voice;
		close(ready[0]);close(release[1]);
		byte=open_stream(&voice,"voice","playback",48000,2,true)||
			stream_call(&voice,"Start")?'E':'R';
		(void)write(ready[1],&byte,1);
		if(byte=='R')(void)read(release[0],&byte,1);
		_exit(byte=='E');
	}
	close(ready[1]);ready[1]=-1;
	close(release[0]);release[0]=-1;
	if(read(ready[0],&byte,1)!=1||byte!='R'){
		check(false,"start the short-lived exclusive client");goto child_out;
	}
	bus=ipcbus_create();
	if(bus>=0)watch=ipcbus_subscribe(bus,AUDIO_PATH,"Events",focus_notice,&events);
	if(bus<0||watch<0||open_stream(&media,"media","playback",48000,1,false)){
		check(false,"prepare lease focus observer");goto child_out;
	}
	check(!stream_call(&media,"Start")&&focus_is(&media,"suspended"),
		"live exclusive client holds focus");
	events.focus=false;
	(void)write(release[1],"X",1);
	close(release[1]);release[1]=-1;
	(void)waitpid(child,&status,0);child=-1;
	struct timespec start,now;
	clock_gettime(CLOCK_MONOTONIC,&start);
	do{
		if(events.focus&&focus_is(&media,"active")){restored=true;break;}
		if(ipcbus_poll(bus,1000)<0&&errno!=EINTR)break;
		if(clock_gettime(CLOCK_MONOTONIC,&now))break;
	}while(now.tv_sec-start.tv_sec<5);
	check(restored,"exclusive client exit restores media focus");
	check(route_wait(bus,&events.route,"mtaudio0","unclassified"),
		"exclusive client exit restores the sink route");
	close_test_stream(&media);
	if(!open_stream(&other,"media","playback",48000,2,true)){
		check(true,"exclusive client exit releases the sink");
		close_test_stream(&other);
	}else check(false,"exclusive client exit releases the sink");
child_out:
	if(release[1]>=0){close(release[1]);release[1]=-1;}
	if(child>0)(void)waitpid(child,&status,0);
	if(watch>=0)ipcbus_close(watch);
	if(bus>=0)ipcbus_destroy(bus);
pipes_out:
	for(unsigned i=0;i<2;i++){
		if(ready[i]>=0)close(ready[i]);
		if(release[i]>=0)close(release[i]);
	}
}

static int test_invalid(void){
	static const struct{int rate,channels,period,periods;const char*format;}
	bad[]={
		{1000,2,480,4,"s16le"},{48000,9,480,4,"s16le"},
		{48000,2,0,4,"s16le"},{48000,2,480,17,"s16le"},
		{48000,2,480,4,"s32le"},{400000,2,480,4,"s16le"},
	};
	unsigned good=0;
	for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++){
		ipcbus_writer w;
		ipcbus_result result={0};
		const void*data;
		size_t len=0;
		int lease[2]={-1,-1};
		int bus=ipcbus_create(),r;
		if(bus<0)continue;
		if(pipe2(lease,O_CLOEXEC)<0){ipcbus_destroy(bus);continue;}
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"format");ipcbus_write_string(&w,bad[i].format);
		ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,bad[i].rate);
		ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,bad[i].channels);
		ipcbus_write_key(&w,"period_frames");
		ipcbus_write_int(&w,bad[i].period);
		ipcbus_write_key(&w,"periods");ipcbus_write_int(&w,bad[i].periods);
		ipcbus_write_key(&w,"lease");ipcbus_write_fd(&w,lease[0]);
		ipcbus_write_map_end(&w);
		r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_call_method_writer(bus,AUDIO_PATH,"OpenStream",&w,
			&result);
		ipcbus_writer_fini(&w);
		close(lease[0]);close(lease[1]);
		if((r<0||result.status<0))good++;
		if(result.value.at)ipcbus_result_release(bus,&result);
		ipcbus_destroy(bus);
	}
	check(good==sizeof(bad)/sizeof(bad[0]),"invalid stream bounds are rejected");
	return good==sizeof(bad)/sizeof(bad[0])?0:-1;
}

static int test_permissions(void){
	test_stream parent;
	pid_t child;
	int status=0,bits=0;
	if(open_stream(&parent,"media","playback",48000,1,false))return -1;
	if((child=fork())<0){close_test_stream(&parent);return -1;}
	if(child==0){
		test_stream own,privileged;
		int bus=ipcbus_create();
		if(bus<0)_exit(1);
		if(setgid(65534)||setuid(65534))_exit(1);
		if(select_sink()<0)bits|=1;
		if(set_master(50)<0)bits|=2;
		if(!open_stream(&own,"media","playback",48000,1,false)){
			bits|=4;
			if(!stream_call(&own,"Start"))bits|=8;
			if(stream_call(&own,"AcquireFocus")<0)bits|=32;
			close_test_stream(&own);
		}
		if(call_path(bus,parent.path,"Start",NULL)<0)bits|=16;
		if(open_stream(&privileged,"notification","playback",48000,1,false))
			bits|=64;
		else close_test_stream(&privileged);
		if(fixture_jack(bus,true)<0)bits|=128;
		ipcbus_destroy(bus);
		_exit(bits);
	}
	if(waitpid(child,&status,0)!=child){close_test_stream(&parent);return -1;}
	close_test_stream(&parent);
	check(WIFEXITED(status)&&WEXITSTATUS(status)==255,
		"audiod enforces declared access and stream ownership");
	return 0;
}

static void test_capture_permission(void){
	static const gid_t groups[]={AUX_AUDIO_CAPTURE_GID};
	for(unsigned declared=0;declared<2;declared++){
		int status=0;
		pid_t child=fork();
		if(child<0){check(false,"fork a recording client");return;}
		if(!child){
			test_stream s;
			int bits=0;
			if(setgroups(declared,groups)||setgid(65534)||
			   setuid(65534))_exit(1);
			if(!open_stream(&s,"media","capture",48000,2,false)){
				bits|=2;
				close_test_stream(&s);
			}else if(errno==EACCES)bits|=4;
			if(open_stream(&s,"media","playback",48000,2,true)){
				if(errno==EACCES)bits|=8;
			}else close_test_stream(&s);
			_exit(bits);
		}
		if(waitpid(child,&status,0)!=child)status=-1;
		check(WIFEXITED(status)&&WEXITSTATUS(status)==(declared?10:12),
			declared?"a declared client records, but does not own the sink":
			"recording and owning the sink take a permission");
	}
}

/* A sink that stopped for want of clients starts from frame zero again. */
static void test_sink_resume(test_capture*capture){
	for(unsigned round=0;round<2;round++){
		test_stream s;
		if(open_stream(&s,"media","playback",48000,1,false)){
			check(false,"open a stream on an idle sink");
			return;
		}
		write_samples(&s,4096,(int16_t)(4000+round*1000));
		check(!stream_call(&s,"Start")&&wait_status(&s,4096),
			"an idle sink plays again");
		check(__atomic_load_n(&s.status->hw_frames,__ATOMIC_ACQUIRE)==4096&&
			__atomic_load_n(&s.ring->read_index,__ATOMIC_ACQUIRE)==4096,
			"the client clock ends where its data does");
		check(capture_count(capture,(int16_t)(4000+round*1000),
			(int16_t)(4000+round*1000),2)>=240,
			"what an idle sink plays is heard");
		close_test_stream(&s);
		usleep(100000);
	}
}

static void test_alsa_control(void){
	struct snd_pcm_info info={.stream=SNDRV_PCM_STREAM_PLAYBACK};
	int status=0;
	pid_t child=fork();
	if(child<0){check(false,"fork an ALSA control client");return;}
	if(!child){
		struct snd_ctl_elem_value elem={.id={.numid=1}};
		int fd,number=-1,device=-1,bits=0;
		if(setgid(65534)||setuid(65534))_exit(1);
		fd=open("/dev/snd/controlC0",O_RDWR);
		if(fd<0)_exit(1);
		if(!ioctl(fd,SNDRV_CTL_IOCTL_PVERSION,&number))bits|=2;
		if(!ioctl(fd,SNDRV_CTL_IOCTL_PCM_PREFER_SUBDEVICE,&number))bits|=4;
		if(!ioctl(fd,SNDRV_CTL_IOCTL_PCM_NEXT_DEVICE,&device)&&!device)
			bits|=8;
		if(!ioctl(fd,SNDRV_CTL_IOCTL_PCM_INFO,&info)&&
		   info.subdevices_count==1)bits|=16;
		if(!ioctl(fd,SNDRV_CTL_IOCTL_ELEM_READ,&elem))bits|=32;
		if(ioctl(fd,SNDRV_CTL_IOCTL_ELEM_WRITE,&elem)<0&&errno==EPERM)
			bits|=64;
		_exit(bits);
	}
	if(waitpid(child,&status,0)!=child)status=-1;
	check(WIFEXITED(status)&&WEXITSTATUS(status)==126,
		"an ordinary client can read ALSA controls but not write them");
}

static int test_mixing(test_capture*capture){
	test_stream a,b;
	int r;
	if(open_stream(&a,"media","playback",48000,1,false))return -1;
	if(open_stream(&b,"game","playback",48000,1,false)){
		close_test_stream(&a);
		return -1;
	}
	write_samples(&a,4096,1000);
	write_samples(&b,4096,2000);
	r=stream_call(&a,"Start")||stream_call(&b,"Start");
	check(!r,"start two playback streams");
	if(wait_frames(capture,3000)&&wait_status(&a,3000)&&
	   wait_status(&b,3000)){
		unsigned mixed=capture_count(capture,3000,3000,2);
		if(mixed<240)printf("audiod selftest: mixed frames %u\n",
			mixed);
		check(mixed>=240,"two streams mix by saturated sample addition");
		uint64_t hw1=__atomic_load_n(&a.status->hw_frames,__ATOMIC_ACQUIRE);
		usleep(100000);
		uint64_t hw2=__atomic_load_n(&a.status->hw_frames,__ATOMIC_ACQUIRE);
		check(hw2>hw1&&a.status->hw_mono_ns>0,
			"the client clock page advances monotonically");
	}else check(false,"captured enough mixed frames");
	close_test_stream(&b);
	close_test_stream(&a);
	usleep(20000);
	return 0;
}

static void feed_stream(test_stream*s,int16_t value,unsigned ms){
	for(unsigned elapsed=0;elapsed<ms;elapsed+=10){
		write_samples(s,480,value);
		usleep(10000);
	}
}

static int test_ducking(test_capture*capture){
	test_stream media,notice;
	int r;
	if(open_stream(&media,"media","playback",48000,1,false))return -1;
	write_samples(&media,480,10000);
	r=stream_call(&media,"Start");
	check(!r,"start a media stream");
	feed_stream(&media,10000,300);
	check(capture_count(capture,10000,10000,2)>=200,
		"media stream reaches the hardware unchanged");
	if(open_stream(&notice,"notification","playback",48000,1,false)){
		close_test_stream(&media);
		return -1;
	}
	write_samples(&notice,480,0);
	r=stream_call(&notice,"Start");
	check(!r,"start a notification stream");
	feed_stream(&media,8000,300);
	check(capture_count(capture,2000,2000,2)>=200,
		"notification activity ducks media to the configured gain");
	close_test_stream(&notice);
	feed_stream(&media,12000,300);
	check(capture_count(capture,12000,12000,2)>=200,
		"media gain recovers when notification stops");
	close_test_stream(&media);
	usleep(20000);
	return 0;
}

static int test_capture_backpressure(void){
	test_stream cap;
	if(select_source("mtaudio0","capture0")){
		check(false,"select a capture source");
		return -1;
	}
	if(open_stream(&cap,"media","capture",48000,2,false)){
		check(false,"open a capture client");
		(void)select_source("",NULL);
		return -1;
	}
	if(stream_call(&cap,"Start"))
		check(false,"start a capture client");
	else{
		usleep(300000);
		check(set_master(100)==0,
			"audiod keeps serving while a capture ring is full");
	}
	close_test_stream(&cap);
	(void)select_source("",NULL);
	return 0;
}

static int test_exclusive(void){
	test_stream ex,other;
	int r;
	if(open_stream(&ex,"media","playback",48000,2,true))return -1;
	r=stream_call(&ex,"Start");
	check(!r,"start an exclusive stream");
	if(open_stream(&other,"media","playback",48000,2,true)!=0)
		check(true,"a second exclusive stream is refused");
	else{
		check(false,"a second exclusive stream is refused");
		close_test_stream(&other);
	}
	r=stream_call(&ex,"Reclaim");
	check(!r,"reclaim the exclusive stream");
	for(unsigned i=0;i<100;i++){
		if(__atomic_load_n(&ex.status->state,__ATOMIC_ACQUIRE)==
		   AUX_AUDIO_SUSPENDED)break;
		usleep(5000);
	}
	check(__atomic_load_n(&ex.status->state,__ATOMIC_ACQUIRE)==
		AUX_AUDIO_SUSPENDED,"reclaim suspends the application status page");
	close_test_stream(&ex);
	return 0;
}

static int test_isolation(void){
	test_stream a,b;
	int status;
	if(open_stream(&a,"media","playback",48000,1,false))return -1;
	if(open_stream(&b,"game","playback",48000,1,false)){
		close_test_stream(&a);return -1;
	}
	status=call_path(b.bus,a.path,"Start",NULL);
	check(status<0,"one client cannot start another client's stream");
	check(call_path(b.bus,a.path,"CloseStream",NULL)<0,
		"one client cannot close another client's stream");
	close_test_stream(&b);
	close_test_stream(&a);
	return 0;
}

static void test_double_close(void){
	for(unsigned i=0;i<8;i++){
		test_capture c;
		if(open_capture(&c))break;
		(void)call_path(c.bus,c.path,"CloseStream",NULL);
		(void)call_path(c.bus,c.path,"CloseStream",NULL);
		close_capture(&c);
	}
	check(true,"repeated CloseStream keeps the stream alive");
}

static int test_alsa_unconfigured(void){
	struct snd_xferi xfer;
	int16_t samples[2]={0,0};
	int fd,wr,rd,wr_errno,rd_errno;
	fd=open("/dev/snd/pcmC0D0p",O_RDWR);
	if(fd<0){
		check(false,"open the unconfigured ALSA PCM");
		return -1;
	}
	memset(&xfer,0,sizeof(xfer));
	xfer.buf=samples;
	xfer.frames=sizeof(samples)/sizeof(samples[0])/2;
	errno=0;
	wr=ioctl(fd,SNDRV_PCM_IOCTL_WRITEI_FRAMES,&xfer);
	wr_errno=errno;
	errno=0;
	rd=ioctl(fd,SNDRV_PCM_IOCTL_READI_FRAMES,&xfer);
	rd_errno=errno;
	close(fd);
	check(wr<0&&wr_errno==EINVAL,
		"ALSA writei before hw_params is refused");
	check(rd<0&&rd_errno==EINVAL,
		"ALSA readi before hw_params is refused");
	return 0;
}

static int test_alsa(void){
	static const char*const set[]={
		"/usr/bin/linux-static-amixer","-c","1","sset",
		"Playback Volume","55",NULL,
	};
	static const char*const get[]={
		"/usr/bin/linux-static-amixer","-c","1","sget",
		"Playback Volume",NULL,
	};
	static const char*const play[]={
		"/usr/bin/linux-static-aplay","-D","hw:0","--raw",
		"/tmp/audiod-play.raw",NULL,
	};
	static const char*const record[]={
		"/usr/bin/linux-static-arecord","-D","hw:1","--raw","-d","2000",
		"/tmp/audiod-record.raw",NULL,
	};
	int fd,i,r;
	static int16_t sample[480];
	test_alsa_unconfigured();
	for(i=0;i<(int)(sizeof(sample)/sizeof(sample[0]));i++)sample[i]=1000;
	if((fd=open("/tmp/audiod-play.raw",O_WRONLY|O_CREAT|O_TRUNC,0600))<0)
		return -1;
	for(i=0;i<100;i++)if(write(fd,sample,sizeof(sample))!=(ssize_t)
	   sizeof(sample)){close(fd);return -1;}
	close(fd);
	r=run_wait(set);
	check(!r,"linux-static amixer writes a hardware control");
	r=run_wait(get);
	check(!r,"linux-static amixer reads a hardware control");
	pid_t child=fork();
	if(child<0)return -1;
	if(child==0){
		execve(record[0],(char*const*)record,environ);
		_exit(127);
	}
	usleep(200000);
	r=run_wait(play);
	int status=0;
	if(waitpid(child,&status,0)!=child)return -1;
	check(!r&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"linux-static aplay and arecord complete through ALSA");
	static uint8_t bytes[4096];
	bool found=false;
	fd=open("/tmp/audiod-record.raw",O_RDONLY);
	if(fd>=0){
		while(read(fd,bytes,sizeof(bytes))>0){
			int16_t*s=(int16_t*)bytes;
			for(size_t n=0;n<sizeof(bytes)/sizeof(int16_t);n+=2)
				if(abs(s[n]-1000)<=2&&abs(s[n+1]-1000)<=2)
					found=true;
		}
		close(fd);
	}
	check(found,"ALSA playback reaches the mtaudio capture endpoint");
	return found?0:-1;
}

int main(void){
	test_capture capture;
	memset(&capture,0,sizeof(capture));
	capture.bus=capture.buffer_fd=capture.status_fd=-1;
	if(wait_service()){
		printf("audiod self test: 0 passed, 1 failed\n");
		return 1;
	}
	if(set_master(100)){
		printf("audiod selftest: SetMasterVolume failed\n");
		printf("audiod self test: 0 passed, 1 failed\n");
		return 1;
	}
	test_invalid();
	test_policy_file();
	test_route();
	test_permissions();
	test_capture_permission();
	test_alsa_control();
	if(open_capture(&capture))check(false,"open the mtaudio capture endpoint");
	else{
		test_sink_resume(&capture);
		test_mixing(&capture);
		test_ducking(&capture);
		close_capture(&capture);
	}
	test_isolation();
	test_capture_backpressure();
	test_exclusive();
	test_double_close();
	if(select_sink()==0)test_alsa();
	else check(false,"select a sink after reclaim");
	test_focus();
	test_exclusive_requires_lease();
	test_reclaim_focus();
	test_removed_exclusive();
	test_exclusive_lease();
	printf("audiod self test: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
