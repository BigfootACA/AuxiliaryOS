/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<inttypes.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<ipcbus.h>

typedef struct frame_test{
	int bus;
	uint64_t client,generation,cookie,sequence,timestamp;
	unsigned frames,errors;
	char source[16];
}frame_test;

static bool read_number(ipcbus_view value,const char*key,uint64_t*out){
	int64_t n;
	if(!ipcbus_view_int(ipcbus_view_get(value,key),&n))return false;
	*out=(uint64_t)n;
	return true;
}

static uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000U+(uint64_t)ts.tv_nsec/1000000U;
}

static void on_event(int bus,int sub,const ipcbus_message*message,void*private){
	frame_test*test=private;
	(void)bus,(void)sub;
	if(message->type==IPCBUS_MSG_LOST){test->errors++;return;}
	if(message->type!=IPCBUS_MSG_EVENT)return;
	const char*type=ipcbus_view_string(ipcbus_view_get(message->value,"type"),NULL);
	uint64_t client=0,cookie=0,sequence=0,stamp=0,generation=0;
	if(!type||!read_number(message->value,"client",&client)||client!=test->client)return;
	if(!strcmp(type,"Disconnected")||!strcmp(type,"TimingLost")||!strcmp(type,"ModesChanged")){
		test->errors++;
		return;
	}
	if(strcmp(type,"Frame"))return;
	if(!read_number(message->value,"cookie",&cookie)||cookie!=test->cookie||
		!read_number(message->value,"sequence",&sequence)||sequence<=test->sequence||
		!read_number(message->value,"timestamp_ns",&stamp)||stamp<test->timestamp||
		!read_number(message->value,"generation",&generation)||generation!=test->generation){
		test->errors++;
		return;
	}
	const char*source=ipcbus_view_string(ipcbus_view_get(message->value,"source"),NULL);
	if(!source){test->errors++;return;}
	if(strlen(source)>=sizeof(test->source)){test->errors++;return;}
	strcpy(test->source,source);
	test->sequence=sequence,test->timestamp=stamp,test->frames++;
	printf("frame: cookie=%"PRIu64" seq=%"PRIu64" stamp=%"PRIu64" source=%s\n",
		cookie,sequence,stamp,source);
}

static int call(frame_test*test,const char*path,const char*method,ipcbus_result*result){
	uint64_t storage[128];
	ipcbus_writer w;
	ipcbus_writer_init(&w,storage,sizeof(storage));
	ipcbus_write_map_begin(&w);
#define NUMBER(_name,_value) do{ipcbus_write_key(&w,_name);ipcbus_write_int(&w,(int64_t)(_value));}while(0)
	NUMBER("client",test->client);
	NUMBER("generation",test->generation);
	NUMBER("cookie",test->cookie);
	NUMBER("earliest_ns",0);
#undef NUMBER
	ipcbus_write_map_end(&w);
	result->timeout_ms=2000;
	int r=ipcbus_call_method_writer(test->bus,path,method,&w,result);
	ipcbus_writer_fini(&w);
	if(!r&&result->status){errno=-result->status;r=-1;}
	return r;
}

static bool request_rate_rejected(frame_test*test,const char*path,uint64_t generation){
	uint64_t storage[64];
	ipcbus_writer w;
	ipcbus_result result={.timeout_ms=1000};
	ipcbus_writer_init(&w,storage,sizeof(storage));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"client");ipcbus_write_int(&w,(int64_t)test->client);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,(int64_t)generation);
	ipcbus_write_key(&w,"rate_millihz");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	int r=ipcbus_call_method_writer(test->bus,path,"RequestRate",&w,&result);
	bool rejected=r<0||result.status<0;
	ipcbus_result_release(test->bus,&result);
	ipcbus_writer_fini(&w);
	return rejected;
}

int main(int argc,char**argv){
	frame_test test={.bus=-1};
	ipcbus_result result={0};
	char path[96];
	bool require_hardware=false;
	int status=1;
	if(argc>2||(argc==2&&strcmp(argv[1],"--hardware")&&strcmp(argv[1],"--test"))){
		fprintf(stderr,"usage: display-refresh-test [--hardware]\n");
		return 2;
	}
	require_hardware=argc==2&&!strcmp(argv[1],"--hardware");
	if((test.bus=ipcbus_create())<0)goto out;
	result.timeout_ms=2000;
	if(ipcbus_call_method(test.bus,"/kernel/display","Outputs",NULL,&result)<0||result.status)goto out;
	ipcbus_view output=ipcbus_view_at(result.value,0);
	const char*name=ipcbus_view_string(ipcbus_view_get(output,"path"),NULL);
	if(!name||strlen(name)>=sizeof(path)){errno=ENODEV;goto out;}
	strcpy(path,name);
	ipcbus_result_release(test.bus,&result);
	if(ipcbus_subscribe(test.bus,path,"events",on_event,&test)<0)goto out;
	if(call(&test,path,"Open",&result)<0||
		!read_number(result.value,"client",&test.client)||
		!read_number(result.value,"generation",&test.generation))goto out;
	ipcbus_result_release(test.bus,&result);
	if(call(&test,path,"GetState",&result)<0)goto out;
	uint64_t rate=0,mode=0;
	if(!read_number(result.value,"current_rate",&rate)||!read_number(result.value,"current_mode",&mode))goto out;
	printf("output: %s generation=%"PRIu64" mode=%"PRIu64" rate=%"PRIu64"\n",path,test.generation,mode,rate);
	ipcbus_view modes=ipcbus_view_get(result.value,"modes");
	for(size_t i=0;i<ipcbus_view_count(modes);i++){
		uint64_t id=0,hz=0,source=0;
		ipcbus_view item=ipcbus_view_at(modes,i);
		if(!read_number(item,"id",&id)||!read_number(item,"refresh_millihz",&hz)||
			!read_number(item,"source",&source))goto out;
		printf("mode: id=%"PRIu64" rate=%"PRIu64" source=%"PRIu64"\n",id,hz,source);
	}
	if(require_hardware){
		ipcbus_view allowed=ipcbus_view_get(result.value,"allowed_rates");
		if(ipcbus_view_count(allowed)<2){
			test.errors++;
			errno=ENOTSUP;
		}
	}
	ipcbus_result_release(test.bus,&result);
	if(!request_rate_rejected(&test,path,test.generation)){
		test.errors++;
		fprintf(stderr,"RequestRate accepted an unsupported rate\n");
	}
	for(unsigned i=0;i<8&&!test.errors;i++){
		test.cookie++;
		unsigned before=test.frames;
		if(call(&test,path,"RequestFrame",&result)<0)goto out;
		ipcbus_result_release(test.bus,&result);
		uint64_t end=now_ms()+1000U;
		while(test.frames==before&&!test.errors&&now_ms()<end){
			uint64_t now=now_ms();
			if(now>=end)break;
			if(ipcbus_poll(test.bus,(int)(end-now))<0&&errno!=EINTR)goto out;
		}
		if(test.frames!=before+1U)test.errors++;
	}
	unsigned before=test.frames;
	uint64_t end=now_ms()+100U;
	while(!test.errors&&now_ms()<end){
		uint64_t now=now_ms();
		if(now>=end)break;
		if(ipcbus_poll(test.bus,(int)(end-now))<0&&errno!=EINTR)goto out;
	}
	if(test.frames!=before)test.errors++;
	if(require_hardware&&strcmp(test.source,"te")&&strcmp(test.source,"vblank")){
		test.errors++;
		errno=ENOTSUP;
	}
	printf("display refresh test: %u frames, %u errors; idle grants=%u\n",test.frames,test.errors,test.frames-before);
	status=test.errors?1:0;
out:
	ipcbus_result_release(test.bus,&result);
	if(test.bus>=0){
		if(test.client){
			ipcbus_result close={0};
			(void)call(&test,path,"Close",&close);
			ipcbus_result_release(test.bus,&close);
		}
		ipcbus_destroy(test.bus);
	}
	if(status)fprintf(stderr,"display-refresh-test: %s\n",strerror(errno));
	return status;
}
