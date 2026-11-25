// SPDX-License-Identifier: LGPL-3.0-or-later
#include<aux/usb-still-image.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/pidfd.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>
#include"mtp.h"

#define FIXTURE "/tmp/mtp-export"
#define PAYLOAD (USB_STILL_IMAGE_CHUNK+512U-MTP_HEADER)

static unsigned passed,failed;
static uint8_t media[PAYLOAD];
static struct{
	uint8_t data[PAYLOAD+2*USB_STILL_IMAGE_CHUNK];
	size_t size;
	unsigned count;
	bool last[4];
}capture;

static void check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;fprintf(stderr,"FAIL: %s\n",name);}
}

static uint32_t load(const uint8_t*p,unsigned n){
	uint32_t value=0;
	for(unsigned i=0;i<n;i++)value|=(uint32_t)p[i]<<(i*8);
	return value;
}

static void store_le(uint8_t*p,uint32_t value,unsigned n){
	for(unsigned i=0;i<n;i++)p[i]=value>>(i*8);
}

static int capture_send(void*ctx,const void*data,size_t size,bool last){
	(void)ctx;
	if(size>sizeof(capture.data)-capture.size||capture.count==sizeof(capture.last))return ENOSPC;
	if(size)memcpy(capture.data+capture.size,data,size);
	capture.size+=size;
	capture.last[capture.count++]=last;
	return 0;
}

static bool command(mtp_session*s,uint16_t op,uint32_t tx,unsigned argc,uint32_t a,uint32_t b,uint32_t c){
	uint8_t cmd[24]={0};
	size_t length=MTP_HEADER+4*argc;
	store_le(cmd,length,4);store_le(cmd+4,1,2);store_le(cmd+6,op,2);store_le(cmd+8,tx,4);
	store_le(cmd+12,a,4);store_le(cmd+16,b,4);store_le(cmd+20,c,4);
	capture.size=capture.count=0;
	return !mtp_command(s,cmd,length,capture_send,NULL);
}

static bool response(unsigned offset,uint32_t tx,uint16_t code,unsigned params){
	const uint8_t*p=capture.data+offset;
	size_t size=MTP_HEADER+params*4;
	return capture.size==offset+size&&load(p,4)==size&&load(p+4,2)==3&&
		load(p+6,2)==code&&load(p+8,4)==tx&&capture.last[capture.count-1];
}

static bool dataset(uint16_t op,uint32_t tx,size_t size){
	const uint8_t*p=capture.data;
	return capture.size>=size+MTP_HEADER&&load(p,4)==size&&load(p+4,2)==2&&
		load(p+6,2)==op&&load(p+8,4)==tx&&response(size,tx,0x2001,0);
}

static bool create(const char*path,const void*data,size_t size){
	int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0)return false;
	ssize_t saved=write(fd,data,size);
	return close(fd)==0&&saved==(ssize_t)size;
}

static int call_receive(int bus,int64_t generation){
	ipcbus_result result={0};
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_map_end(&w);
	if(ipcbus_call_method_writer(bus,USB_STILL_IMAGE_PATH,"Receive",&w,&result)<0)r=errno;
	else{
		r=-result.status;
		if(!r){
			int64_t epoch;
			bool active;
			if(!ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&epoch)||epoch<=0||
			   !ipcbus_view_bool(ipcbus_view_get(result.value,"active"),&active)||active)r=EPROTO;
		}
		ipcbus_result_release(bus,&result);
	}
	ipcbus_writer_fini(&w);
	return r;
}

static void bus_test(void){
	int bus=ipcbus_create();
	check(bus>=0&&!call_receive(bus,0),"root can query the idle transport");
	check(bus>=0&&call_receive(bus,-1)==EINVAL,"reject a negative generation");
	if(bus>=0)ipcbus_destroy(bus);
	pid_t pid=fork();
	if(!pid){
		if(setgid(65534)<0||setuid(65534)<0)_exit(2);
		bus=ipcbus_create();
		if(bus<0)_exit(3);
		int r=call_receive(bus,0);
		_exit(r==EACCES||r==EPERM?0:4);
	}
	int status;
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"deny an unprivileged endpoint reader");
}

static void service_test(void){
	int fd[2],status;
	if(pipe(fd)<0){check(false,"open service startup pipe");return;}
	pid_t pid=fork();
	if(!pid){
		char value[16];
		close(fd[0]);
		snprintf(value,sizeof(value),"%d",fd[1]);
		if(setenv("ESYSMGR_STARTUP_FD",value,1)<0)_exit(2);
		char*const argv[]={"mtpd",NULL};
		execv("/bin/mtpd",argv);
		_exit(127);
	}
	close(fd[1]);
	struct pollfd ready={.fd=fd[0],.events=POLLIN};
	char message[3];
	check(pid>0&&poll(&ready,1,10000)==1&&read(fd[0],message,sizeof(message))==sizeof(message)&&
		!memcmp(message,"OK\n",sizeof(message)),"start the packaged responder and connect to IPCBUS");
	close(fd[0]);
	if(pid>0){
		struct pollfd exited={.fd=pidfd_open(pid,0),.events=POLLIN};
		bool done=!kill(pid,SIGTERM)&&exited.fd>=0&&poll(&exited,1,10000)==1;
		if(exited.fd>=0)close(exited.fd);
		if(!done)(void)kill(pid,SIGKILL);
		check(waitpid(pid,&status,0)==pid&&done&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGTERM,
			"stop the responder while it waits for a USB host");
	}
}

static void protocol_test(mtp_session*s){
	uint8_t malformed[MTP_HEADER]={0};
	unsigned handle;
	capture.size=capture.count=0;
	store_le(malformed,24,4);store_le(malformed+4,1,2);
	check(!mtp_command(s,malformed,sizeof(malformed),capture_send,NULL)&&!capture.count,
		"discard a truncated command without answering");
	check(command(s,0x1001,0,0,0,0,0)&&dataset(0x1001,0,load(capture.data,4))&&
		load(capture.data+MTP_HEADER+2,4)==6,"MTP device information advertises extension");
	check(command(s,0x1004,1,0,0,0,0)&&response(0,1,0x2003,0),"reject enumeration before OpenSession");
	check(command(s,0x1002,1,1,7,0,0)&&response(0,1,0x2004,0),"reject a nonzero OpenSession transaction");
	check(command(s,0x1002,0,1,0,0,0)&&response(0,0,0x201d,0),"reject session zero");
	check(command(s,0x1002,0,1,7,0,0)&&response(0,0,0x2001,0),"open an MTP session");
	check(command(s,0x1002,0,1,8,0,0)&&response(0,0,0x201e,1)&&load(capture.data+12,4)==7,
		"keep the original session on duplicate open");
	check(command(s,0x1004,1,0,0,0,0)&&dataset(0x1004,1,20)&&load(capture.data+12,4)==1&&
		load(capture.data+16,4)==MTP_STORAGE_ID,"enumerate the designated storage");
	check(command(s,0x1005,2,1,MTP_STORAGE_ID,0,0)&&dataset(0x1005,2,load(capture.data,4))&&
		load(capture.data+16,2)==1,"report read-only access on the storage");
	check(command(s,0x1007,3,3,MTP_STORAGE_ID,0,0)&&dataset(0x1007,3,24)&&load(capture.data+12,4)==2,
		"enumerate regular files but exclude symlinks, hidden files and directories");
	check(command(s,0x1007,4,3,MTP_STORAGE_ID,PTP_JPEG,UINT32_MAX)&&dataset(0x1007,4,20)&&
		load(capture.data+12,4)==1,"filter the root by JPEG format");
	handle=load(capture.data+16,4);
	check(command(s,0x1008,5,1,handle,0,0)&&dataset(0x1008,5,load(capture.data,4))&&
		load(capture.data+16,2)==PTP_JPEG&&load(capture.data+20,4)==sizeof(media),"read matching ObjectInfo");
	check(command(s,0x9801,6,1,PTP_JPEG,0,0)&&dataset(0x9801,6,32)&&load(capture.data+12,4)==8,
		"enumerate MTP object properties");
	check(command(s,0x9802,7,2,0xdc04,PTP_JPEG,0)&&dataset(0x9802,7,30)&&
		load(capture.data+14,2)==8&&!capture.data[16],"describe a read-only UINT64 object size");
	check(command(s,0x9803,8,2,handle,0xdc04,0)&&dataset(0x9803,8,20)&&
		load(capture.data+12,4)==sizeof(media),"read the MTP object size");
	check(rename(FIXTURE "/photo.jpg",FIXTURE "/moved.jpg")==0&&create(FIXTURE "/photo.jpg","wrong",5),
		"replace the photo name after enumeration");
	check(command(s,0x1009,9,1,handle,0,0)&&dataset(0x1009,9,PAYLOAD+MTP_HEADER)&&capture.count==3&&
		!capture.last[0]&&capture.last[1]&&!memcmp(capture.data+MTP_HEADER,media,sizeof(media)),
		"download the pinned object across multiple chunks with a final data boundary");
	check(command(s,0x1009,9,1,handle,0,0)&&response(0,9,0x2004,0),"reject a replayed transaction");
	check(command(s,0x1009,10,1,0,0,0)&&response(0,10,0x2009,0),"reject an invalid object handle");
	check(command(s,0x100c,11,1,handle,0,0)&&response(0,11,0x2005,0),"refuse deletion");
	check(command(s,0x100d,12,3,MTP_STORAGE_ID,0,0)&&response(0,12,0x2005,0),"refuse upload");
	check(command(s,0x1007,13,3,4,0,0)&&response(0,13,0x2008,0),"reject an invalid storage ID");
	check(command(s,0x1007,14,3,MTP_STORAGE_ID,0,44)&&response(0,14,0x201a,0),"reject a non-root parent");
	check(command(s,0x1003,15,0,0,0,0)&&response(0,15,0x2001,0)&&!s->count,"close and drop object handles");
}

int main(void){
	static mtp_session s={.directory=FIXTURE,.mtp=true};
	bus_test();
	service_test();
	for(size_t i=0;i<sizeof(media);i++)media[i]=(i*31U)^(i>>5);
	if(mkdir(FIXTURE,0700)<0||mkdir(FIXTURE "/hidden-dir",0700)<0||
	   !create(FIXTURE "/photo.jpg",media,sizeof(media))||!create(FIXTURE "/note.txt","text",4)||
	   !create(FIXTURE "/.hidden.jpg","secret",6)||
	   symlink(FIXTURE "/photo.jpg",FIXTURE "/escape.jpg")<0){
		check(false,"create export fixtures");
		goto out;
	}
	protocol_test(&s);
	mtp_close(&s);
	s.mtp=false;
	check(command(&s,0x1001,0,0,0,0,0)&&dataset(0x1001,0,load(capture.data,4))&&
		load(capture.data+MTP_HEADER+2,4)==0,"PTP device information has no MTP extension");
	check(command(&s,0x1002,0,1,1,0,0)&&response(0,0,0x2001,0),"open a PTP session");
	check(command(&s,0x1006,1,3,UINT32_MAX,0,0)&&response(0,1,0x2001,1)&&load(capture.data+12,4)==2,
		"PTP exposes both JPEGs and hides the non-image object");
	check(command(&s,0x9801,2,1,PTP_JPEG,0,0)&&response(0,2,0x2005,0),"PTP rejects MTP-only requests");
	mtp_close(&s);
	check(chmod(FIXTURE,0777)==0&&command(&s,0x1002,0,1,1,0,0)&&response(0,0,0x2002,0),
		"reject a world-writable export directory");
	s.directory=FIXTURE "/missing";
	check(command(&s,0x1002,0,1,1,0,0)&&response(0,0,0x2001,0)&&
		command(&s,0x1004,1,0,0,0,0)&&dataset(0x1004,1,16)&&load(capture.data+12,4)==0,
		"missing export directory exposes no storage");
out:
	mtp_close(&s);
	printf("MTP/PTP selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
