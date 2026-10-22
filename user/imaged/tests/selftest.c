/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../imaged.h"
#include<gui/bus.h>
#include<gui/image-client.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/wait.h>

#define SELFTEST_PATH "/test/images"
/* Not the selftest's own name: the extensionless fixture is written to SELFTEST_FILE itself. */
#define SELFTEST_FILE "/tmp/imaged-fixture"
/* How many waits of 100 ms the daemon may take to come up. */
#define SELFTEST_UP_WAITS 50U

static unsigned failures;

static void check(bool ok,const char*what){
	if(ok)return;
	failures++;
	printf("FAIL: %s\n",what);
}

/* 4x2 pixels, left half red and right half blue, in each raster format. */
static const uint8_t fixture_png[]={
	0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x04,
	0x00,0x00,0x00,0x02,0x08,0x02,0x00,0x00,0x00,0xf0,0xca,0xea,0x34,0x00,0x00,0x00,0x19,0x49,0x44,0x41,
	0x54,0x78,0x9c,0x63,0xfc,0xcf,0xc0,0xc0,0xc0,0xc0,0xc0,0xc8,0xf0,0x9f,0x81,0x81,0x81,0x89,0x01,0x09,
	0x00,0x00,0x2a,0x37,0x02,0x03,0x94,0x16,0x16,0xd5,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,0x42,
	0x60,0x82,
};

/* Progressive, 4:4:4: the old tjpgd path refused this kind of file. */
static const uint8_t fixture_jpeg[]={
	0xff,0xd8,0xff,0xe0,0x00,0x10,0x4a,0x46,0x49,0x46,0x00,0x01,0x01,0x00,0x00,0x01,0x00,0x01,0x00,0x00,
	0xff,0xdb,0x00,0x43,0x00,0x02,0x01,0x01,0x01,0x01,0x01,0x02,0x01,0x01,0x01,0x02,0x02,0x02,0x02,0x02,
	0x04,0x03,0x02,0x02,0x02,0x02,0x05,0x04,0x04,0x03,0x04,0x06,0x05,0x06,0x06,0x06,0x05,0x06,0x06,0x06,
	0x07,0x09,0x08,0x06,0x07,0x09,0x07,0x06,0x06,0x08,0x0b,0x08,0x09,0x0a,0x0a,0x0a,0x0a,0x0a,0x06,0x08,
	0x0b,0x0c,0x0b,0x0a,0x0c,0x09,0x0a,0x0a,0x0a,0xff,0xdb,0x00,0x43,0x01,0x02,0x02,0x02,0x02,0x02,0x02,
	0x05,0x03,0x03,0x05,0x0a,0x07,0x06,0x07,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,
	0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,
	0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,
	0x0a,0x0a,0x0a,0x0a,0xff,0xc2,0x00,0x11,0x08,0x00,0x02,0x00,0x04,0x03,0x01,0x11,0x00,0x02,0x11,0x01,
	0x03,0x11,0x01,0xff,0xc4,0x00,0x14,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x08,0xff,0xc4,0x00,0x15,0x01,0x01,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x06,0x08,0xff,0xda,0x00,0x0c,0x03,0x01,0x00,0x02,0x10,0x03,0x10,0x00,
	0x00,0x01,0x28,0x55,0x28,0x3f,0xff,0xc4,0x00,0x15,0x10,0x01,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x35,0xff,0xda,0x00,0x08,0x01,0x01,0x00,0x01,0x05,0x02,0x7a,
	0xaf,0xff,0xc4,0x00,0x1a,0x11,0x00,0x00,0x07,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x03,0x04,0x07,0x37,0x83,0xb3,0xff,0xda,0x00,0x08,0x01,0x03,0x01,0x01,0x3f,0x01,0x77,
	0xe4,0x45,0xb5,0xe4,0x58,0xff,0xc4,0x00,0x1a,0x11,0x00,0x00,0x07,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x04,0x07,0x37,0x83,0xb3,0xff,0xda,0x00,0x08,0x01,0x02,0x01,
	0x01,0x3f,0x01,0x64,0xa3,0x14,0x16,0xec,0x60,0xff,0xc4,0x00,0x18,0x10,0x00,0x02,0x03,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x03,0x81,0xb1,0xff,0xda,0x00,0x08,0x01,
	0x01,0x00,0x06,0x3f,0x02,0x96,0xb1,0x1f,0xff,0xc4,0x00,0x14,0x10,0x01,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xda,0x00,0x08,0x01,0x01,0x00,0x01,0x3f,0x21,
	0x2d,0xff,0xda,0x00,0x0c,0x03,0x01,0x00,0x02,0x00,0x03,0x00,0x00,0x00,0x10,0x9f,0xff,0xc4,0x00,0x14,
	0x11,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xda,
	0x00,0x08,0x01,0x03,0x01,0x01,0x3f,0x10,0x3d,0xff,0xc4,0x00,0x14,0x11,0x01,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xda,0x00,0x08,0x01,0x02,0x01,0x01,0x3f,
	0x10,0x37,0xff,0xc4,0x00,0x14,0x10,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0xff,0xda,0x00,0x08,0x01,0x01,0x00,0x01,0x3f,0x10,0x7d,0xff,0xd9,
};

static const uint8_t fixture_bmp[]={
	0x42,0x4d,0x4e,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x36,0x00,0x00,0x00,0x28,0x00,0x00,0x00,0x04,0x00,
	0x00,0x00,0x02,0x00,0x00,0x00,0x01,0x00,0x18,0x00,0x00,0x00,0x00,0x00,0x18,0x00,0x00,0x00,0xc4,0x0e,
	0x00,0x00,0xc4,0x0e,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0x00,0x00,0xff,
	0xff,0x00,0x00,0xff,0x00,0x00,0x00,0x00,0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,0x00,0x00,
};

static const uint8_t fixture_gif[]={
	0x47,0x49,0x46,0x38,0x37,0x61,0x04,0x00,0x02,0x00,0x81,0x00,0x00,0xff,0x00,0x00,0x00,0x00,0xff,0x00,
	0x00,0x00,0x00,0x00,0x00,0x2c,0x00,0x00,0x00,0x00,0x04,0x00,0x02,0x00,0x00,0x08,0x09,0x00,0x01,0x00,
	0x08,0x10,0x40,0x20,0xc1,0x80,0x00,0x3b,
};

static const uint8_t fixture_tga[]={
	0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x04,0x00,0x02,0x00,0x18,0x00,0x00,0x00,
	0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,0x00,0x00,0x00,0x00,0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x54,0x52,0x55,0x45,0x56,0x49,0x53,0x49,0x4f,0x4e,
	0x2d,0x58,0x46,0x49,0x4c,0x45,0x2e,0x00,
};

static const uint8_t fixture_ppm[]={
	0x50,0x36,0x0a,0x34,0x20,0x32,0x0a,0x32,0x35,0x35,0x0a,0xff,0x00,0x00,0xff,0x00,0x00,0x00,0x00,0xff,
	0x00,0x00,0xff,0xff,0x00,0x00,0xff,0x00,0x00,0x00,0x00,0xff,0x00,0x00,0xff,
};

static const char fixture_svg[]=
	"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"2\" viewBox=\"0 0 4 2\">"
	"<rect x=\"0\" y=\"0\" width=\"2\" height=\"2\" fill=\"#ff0000\"/>"
	"<rect x=\"2\" y=\"0\" width=\"2\" height=\"2\" fill=\"#0000ff\"/></svg>";

/* A different length than fixture_ppm, so the stamp changes even within one second. */
static const char fixture_green_ppm[]="P6\n# green\n4 2\n255\n"
	"\x00\xff\x00\x00\xff\x00\x00\xff\x00\x00\xff\x00\x00\xff\x00\x00\xff\x00\x00\xff\x00\x00\xff\x00";

typedef struct fake_source{
	unsigned decodes;
	uint32_t version;
}fake_source;

static int fake_stamp(void*opaque,const struct imaged_request*request,imaged_stamp*stamp){
	fake_source*source=opaque;
	if(!strcmp(request->name,"missing")){errno=ENOENT;return -1;}
	*stamp=(imaged_stamp){.modified_ns=source->version,.size=1};
	return 0;
}

/* A solid square whose colour encodes the name's first byte and the source version. */
static int fake_decode(void*opaque,const struct imaged_request*request,gui_image*image){
	fake_source*source=opaque;
	uint32_t side=request->size?request->size:8U;
	source->decodes++;
	image->width=image->height=side;
	image->stride=(size_t)side*4U;
	image->size=image->stride*side;
	if(!(image->pixels=malloc(image->size)))return -1;
	for(size_t index=0;index<(size_t)side*side;index++)
		image->pixels[index]=0xff000000U|(uint32_t)(uint8_t)request->name[0]<<8|source->version;
	return 0;
}

static struct imaged_request request_for(uint32_t type,const char*name,uint32_t size){
	struct imaged_request request={.type=type,.size=size};
	strlcpy(request.name,name,sizeof(request.name));
	return request;
}

/* Whether the cache still holds an image of name. */
static bool cached(const imaged_cache*cache,const char*name){
	for(size_t index=0;index<cache->count;index++)
		if(!strcmp(cache->entries[index].name,name)&&cache->entries[index].image.fd>=0)return true;
	return false;
}

/* The image's pixels mapped read-only as a client maps them, MAP_FAILED for none. */
static const uint32_t*map_image(const imaged_image*image){
	if(image->fd<0)return MAP_FAILED;
	return mmap(NULL,(size_t)image->bytes,PROT_READ,MAP_SHARED,image->fd,0);
}

static uint32_t first_pixel(const imaged_image*image){
	const uint32_t*pixels=map_image(image);
	uint32_t value;
	if(pixels==MAP_FAILED)return 0;
	value=pixels[0];
	(void)munmap((void*)pixels,(size_t)image->bytes);
	return value;
}

static void test_cache(void){
	fake_source fake={.version=1};
	imaged_source source={.stamp=fake_stamp,.decode=fake_decode,.opaque=&fake};
	struct imaged_request request;
	imaged_image a,b,c,d,again;
	struct imaged_stats stats;
	imaged_cache cache;
	const uint32_t*held;
	check(imaged_cache_init(&cache,3,3U*16U*16U*4U,&source)==0,"cache initialises");
	request=request_for(IMAGED_REQUEST_ICON,"a",16);
	check(imaged_cache_lookup(&cache,&request,&a)==0&&a.fd>=0&&
		a.width==16&&a.height==16&&a.stride==64&&a.bytes==1024&&fake.decodes==1,
		"a miss decodes into a new memfd");
	check(first_pixel(&a)==(0xff000000U|'a'<<8|1U),"the memfd holds the decoded pixels");
	check(fcntl(a.fd,F_GET_SEALS)>=0&&(fcntl(a.fd,F_GET_SEALS)&F_SEAL_SHRINK),
		"the memfd is sealed against shrinking, as the bus wants of shared memory");
	check(imaged_cache_lookup(&cache,&request,&again)==0&&again.fd==a.fd&&fake.decodes==1,
		"a repeated request is served from the cache");
	request=request_for(IMAGED_REQUEST_ICON,"b",16);
	check(imaged_cache_lookup(&cache,&request,&b)==0&&b.fd!=a.fd,"b is cached beside a");
	request=request_for(IMAGED_REQUEST_ICON,"c",16);
	check(imaged_cache_lookup(&cache,&request,&c)==0,"c fills the cache");
	held=map_image(&c);
	check(held!=MAP_FAILED,"a client maps c");
	request=request_for(IMAGED_REQUEST_ICON,"a",16);
	check(imaged_cache_lookup(&cache,&request,&again)==0&&again.fd==a.fd,"touching a keeps it recent");
	request=request_for(IMAGED_REQUEST_ICON,"d",16);
	check(imaged_cache_lookup(&cache,&request,&d)==0&&!cached(&cache,"b")&&
		cached(&cache,"a")&&cached(&cache,"c"),
		"a full cache evicts the least recently used image");
	request=request_for(IMAGED_REQUEST_ICON,"e",16);
	check(imaged_cache_lookup(&cache,&request,&again)==0&&!cached(&cache,"c"),"the next eviction takes c");
	if(held!=MAP_FAILED){
		check(held[0]==(0xff000000U|'c'<<8|1U),"a client that mapped an evicted image keeps it");
		(void)munmap((void*)held,(size_t)c.bytes);
	}
	fake.version=2;
	request=request_for(IMAGED_REQUEST_ICON,"a",16);
	check(imaged_cache_lookup(&cache,&request,&again)==0&&fake.decodes==6&&
		first_pixel(&again)==(0xff000000U|'a'<<8|2U)&&cache.count==3,
		"a changed source is decoded again in place of the stale image");
	request=request_for(IMAGED_REQUEST_ICON,"big",64);
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&again)<0&&errno==EFBIG&&again.fd<0,
		"an image above the budget is refused");
	request=request_for(IMAGED_REQUEST_ICON,"missing",16);
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&again)<0&&errno==ENOENT,"a missing source reports ENOENT");
	request=request_for(IMAGED_REQUEST_ICON,"a",IMAGED_MAX_SIZE+1U);
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&again)<0&&errno==E2BIG,"an oversized request is refused");
	request=request_for(IMAGED_REQUEST_FILE+1U,"a",16);
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&again)<0&&errno==EINVAL,"an unknown type is refused");
	request=request_for(IMAGED_REQUEST_ICON,"a",16);
	memset(request.name,'x',sizeof(request.name));
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&again)<0&&errno==EINVAL,"an unterminated name is refused");
	imaged_cache_stats(&cache,&stats);
	/* b and c were evicted; the stale a was replaced, which is not an eviction. */
	check(stats.entries==3&&stats.bytes==3U*1024U&&stats.evictions==2&&stats.hits==2&&
		stats.misses==7&&stats.failures==5&&stats.budget==3U*16U*16U*4U,
		"statistics count hits, misses, evictions and failures");
	request=request_for(IMAGED_REQUEST_ICON,"d",16);
	(void)imaged_cache_lookup(&cache,&request,&d);
	imaged_cache_destroy(&cache);
	errno=0;
	check(fcntl(d.fd,F_GETFD)<0&&errno==EBADF,"destroying the cache closes its images");
}

static int write_fixture(const char*path,const void*data,size_t size){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	bool ok;
	if(fd<0)return -1;
	ok=write(fd,data,size)==(ssize_t)size;
	(void)close(fd);
	return ok?0:-1;
}

static bool near(uint32_t pixel,uint32_t expected){
	for(unsigned shift=0;shift<32;shift+=8){
		int got=(int)(pixel>>shift&0xffU),want=(int)(expected>>shift&0xffU);
		if(got-want>24||want-got>24)return false;
	}
	return true;
}

static void test_formats(void){
	static const struct{
		const char*suffix;
		const void*data;
		size_t size;
	}fixtures[]={
		{".png",fixture_png,sizeof(fixture_png)},
		{".jpg",fixture_jpeg,sizeof(fixture_jpeg)},
		{".bmp",fixture_bmp,sizeof(fixture_bmp)},
		{".gif",fixture_gif,sizeof(fixture_gif)},
		{".tga",fixture_tga,sizeof(fixture_tga)},
		{".ppm",fixture_ppm,sizeof(fixture_ppm)},
		{".svg",fixture_svg,sizeof(fixture_svg)-1U},
		/* No extension at all: the content decides. */
		{"",fixture_png,sizeof(fixture_png)},
	};
	struct imaged_request request;
	imaged_image reply;
	imaged_cache cache;
	char path[64],what[96];
	check(imaged_cache_init(&cache,16,1U<<20,&imaged_default_source)==0,"a file cache initialises");
	for(size_t index=0;index<sizeof(fixtures)/sizeof(fixtures[0]);index++){
		const uint32_t*pixels;
		(void)snprintf(path,sizeof(path),SELFTEST_FILE "%s",fixtures[index].suffix);
		check(write_fixture(path,fixtures[index].data,fixtures[index].size)==0,"write a fixture file");
		/* SVG has no natural pixel size here, so it is asked for at width 4. */
		request=request_for(IMAGED_REQUEST_FILE,path,!strcmp(fixtures[index].suffix,".svg")?4U:0U);
		(void)snprintf(what,sizeof(what),"%s decodes at its natural size",path);
		check(imaged_cache_lookup(&cache,&request,&reply)==0&&reply.width==4&&reply.height==2,what);
		pixels=map_image(&reply);
		(void)snprintf(what,sizeof(what),"%s keeps red on the left and blue on the right",path);
		check(pixels!=MAP_FAILED&&near(pixels[0],0xffff0000U)&&near(pixels[7],0xff0000ffU),what);
		if(pixels!=MAP_FAILED)(void)munmap((void*)pixels,(size_t)reply.bytes);
		request.size=8;
		(void)snprintf(what,sizeof(what),"%s scales to fit the requested size",path);
		check(imaged_cache_lookup(&cache,&request,&reply)==0&&reply.width==8&&reply.height==4,what);
	}
	request=request_for(IMAGED_REQUEST_FILE,SELFTEST_FILE ".ppm",0);
	check(write_fixture(SELFTEST_FILE ".ppm",fixture_green_ppm,sizeof(fixture_green_ppm)-1U)==0&&
		imaged_cache_lookup(&cache,&request,&reply)==0&&near(first_pixel(&reply),0xff00ff00U),
		"an edited file is decoded again");
	request=request_for(IMAGED_REQUEST_FILE,SELFTEST_FILE ".none",0);
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&reply)<0&&errno==ENOENT,"a missing file reports ENOENT");
	request=request_for(IMAGED_REQUEST_FILE,"relative.png",0);
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&reply)<0&&errno==EINVAL,"a relative path is refused");
	check(write_fixture(SELFTEST_FILE ".txt","not an image",12)==0,"write a text file");
	request=request_for(IMAGED_REQUEST_FILE,SELFTEST_FILE ".txt",0);
	errno=0;
	check(imaged_cache_lookup(&cache,&request,&reply)<0&&errno==ENOTSUP,"an unknown format reports ENOTSUP");
	imaged_cache_destroy(&cache);
	for(size_t index=0;index<sizeof(fixtures)/sizeof(fixtures[0]);index++){
		(void)snprintf(path,sizeof(path),SELFTEST_FILE "%s",fixtures[index].suffix);
		(void)unlink(path);
	}
	(void)unlink(SELFTEST_FILE ".txt");
}

static volatile sig_atomic_t server_stopping;

static void server_signal(int signal_number){
	(void)signal_number;
	server_stopping=1;
}

static void server_up(int bus,int watch,const ipcbus_message*message,void*userdata){
	(void)bus,(void)watch;
	if(message->type==IPCBUS_MSG_UP)*(bool*)userdata=true;
}

/* Until the daemon serves Stats, the method it makes last. */
static bool server_wait(int bus){
	bool up=false;
	int watch=ipcbus_watch_method(bus,SELFTEST_PATH,"Stats",server_up,&up);
	for(unsigned wait=0;watch>=0&&!up&&wait<SELFTEST_UP_WAITS;wait++)(void)ipcbus_poll(bus,100);
	if(watch>=0)(void)ipcbus_close(watch);
	return up;
}

static void test_server(void){
	static imaged_cache cache,unused;
	struct imaged_stats stats;
	gui_image_view first,second;
	int status=0,other;
	pid_t child;
	check(write_fixture(SELFTEST_FILE ".png",fixture_png,sizeof(fixture_png))==0,"write the served fixture");
	fflush(stdout);
	child=fork();
	if(child==0){
		int result;
		(void)signal(SIGTERM,server_signal);
		if(imaged_cache_init(&cache,8,1U<<20,&imaged_default_source)<0)_exit(2);
		result=imaged_serve(SELFTEST_PATH,&cache,&server_stopping);
		imaged_cache_destroy(&cache);
		_exit(result<0?1:0);
	}
	check(child>0,"start the daemon");
	if(child<0)return;
	check(gui_bus()>=0&&server_wait(gui_bus()),"the daemon comes up on the bus");
	other=ipcbus_create();
	check(other>=0&&imaged_open(other,SELFTEST_PATH,&unused)<0,"a second daemon cannot serve the same path");
	if(other>=0)(void)ipcbus_destroy(other);
	check(gui_image_client_attach(SELFTEST_PATH,IMAGED_REQUEST_FILE,SELFTEST_FILE ".png",0,&first)==0&&
		first.width==4&&first.height==2&&first.stride==16&&near(first.pixels[0],0xffff0000U),
		"a client maps a decoded file");
	check(gui_image_client_attach(SELFTEST_PATH,IMAGED_REQUEST_FILE,SELFTEST_FILE ".png",0,&second)==0&&
		second.pixels!=first.pixels&&second.pixels[7]==first.pixels[7],
		"a second client shares the cached pixels");
	errno=0;
	check(gui_image_client_attach(SELFTEST_PATH,IMAGED_REQUEST_FILE,SELFTEST_FILE ".none",0,&second)<0&&
		errno==ENOENT,"the daemon forwards a decode failure");
	errno=0;
	check(gui_image_client_attach(SELFTEST_PATH,IMAGED_REQUEST_FILE,"relative.png",0,&second)<0&&
		errno==EINVAL,"the daemon refuses a relative path");
	check(gui_image_client_stats(SELFTEST_PATH,&stats)==0&&stats.hits==1&&stats.misses==1&&
		stats.failures==2&&stats.entries==1,"the daemon reports its statistics");
	(void)kill(child,SIGTERM);
	check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0,"the daemon stops on SIGTERM");
	check(first.pixels[0]==second.pixels[0],"mapped pixels outlive the daemon");
	gui_image_client_detach(&first);
	gui_image_client_detach(&second);
	check(!first.pixels&&!second.pixels,"a view detached forgets its pixels");
	(void)unlink(SELFTEST_FILE ".png");
}

int main(void){
	test_cache();
	test_formats();
	test_server();
	if(failures){
		printf("imaged selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("imaged selftest: all checks passed\n");
	return 0;
}
