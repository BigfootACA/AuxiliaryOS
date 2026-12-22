/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The service on the bus: what a caller may ask for, what it does with the
 * request, and what it tells the front end when a device comes or goes.
 */

#include"../storaged-private.h"
#include"../../toolbox/mount_table.h"
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

#define TEST_BUS_PATH "/test/storage"
#define TEST_UID 2001U
#define TEST_GID 2001U
#define TEST_WAIT_MS 5000
#define TEST_EVENT_WAIT 250

/* What the server did with a request, told back to the test. */
enum test_report_kind{TEST_REPORT_NONE,TEST_REPORT_MOUNT,TEST_REPORT_UNMOUNT,
	TEST_REPORT_FORMAT};

typedef struct test_report{
	int kind;
	int error;
	unsigned long flags;
	char source[128];
	char target[256];
	char type[64];
	char data[128];
}test_report;

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

/* A check that says what the call was answered with. */
static void check_status(bool condition,int status,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s (status %d)\n",message,status);
}

/*
 * The options the media is mounted with: the owner the mount names, and
 * the masks the policy says. The owner is compared as a number rather
 * than looked for in the text, and an option nobody knows is not one the
 * service passed on.
 */
static bool mount_data_exact(const char*data,uid_t uid,gid_t gid){
	const char*at=data;
	char owner[32],group[32];
	bool have_uid=false,have_gid=false,have_fmask=false,have_dmask=false;
	if(!data||!data[0])return false;
	snprintf(owner,sizeof(owner),"%u",(unsigned)uid);
	snprintf(group,sizeof(group),"%u",(unsigned)gid);
	for(at=data;;){
		const char*comma=strchr(at,',');
		size_t length=comma?(size_t)(comma-at):strlen(at);
		char option[64];
		if(!length||length>=sizeof(option))return false;
		memcpy(option,at,length);
		option[length]=0;
		if(!strncmp(option,"uid=",4U)){
			if(have_uid||strcmp(option+4,owner))return false;
			have_uid=true;
		}else if(!strncmp(option,"gid=",4U)){
			if(have_gid||strcmp(option+4,group))return false;
			have_gid=true;
		}else if(!strncmp(option,"fmask=",6U)){
			if(have_fmask||strcmp(option+6,"0077"))return false;
			have_fmask=true;
		}else if(!strncmp(option,"dmask=",6U)){
			if(have_dmask||strcmp(option+6,"0077"))return false;
			have_dmask=true;
		}else return false;
		if(!comma)break;
		at=comma+1;
	}
	return have_uid&&have_gid&&have_fmask&&have_dmask;
}

/* ------------------------------------------------------------------ */
/* The server: a scripted device and a record of what was done.      */
/* ------------------------------------------------------------------ */

/* The list of devices the server is asked to hold. */
enum scripted_mode{
	/* Nothing at all. */
	SCRIPTED_NONE,
	/* Only the removable stick. */
	SCRIPTED_STICK,
	/* The stick and one more. */
	SCRIPTED_TWO,
	/* The stick and a fixed disk of the system. */
	SCRIPTED_FIXED,
	/* The stick and a volume of a filesystem the service does not know. */
	SCRIPTED_OTHER,
	/* The stick, a whole disk and the partition on it. */
	SCRIPTED_DISK,
};

static enum scripted_mode scripted_mode=SCRIPTED_STICK;
static storaged_volume scripted[8];
static size_t scripted_count;
static int report_fd=-1;
/*
 * The devices the kernel's mount table is said to hold. The names are
 * copied: the list of the volumes is replaced by every refresh, and a
 * name that is only a pointer into it would point at nothing.
 */
static char mounted_devices[8][64];
static size_t mounted_count;
/* Whether the partition on the whole disk is mounted: the mount table is
 * the server's own, so it is the server that is told about it. */
static bool scripted_partition_mounted;
/* Whether the kernel refuses the mount, or refuses to let it go. */
static bool scripted_mount_fails;
static bool scripted_unmount_fails;
/* Whether the kernel refuses to write the media. */
static bool scripted_write_refused;
/* The mounts the service is said to have made. */
static struct{
	char source[128];
	char target[256];
}scripted_mounts[8];
static size_t scripted_mount_count;

static void scripted_volume(
	size_t index,const char*device,const char*name,const char*label,
	const char*parent,const char*filesystem,bool removable
){
	storaged_volume*volume=&scripted[index];
	memset(volume,0,sizeof(*volume));
	strlcpy(volume->device,device,sizeof(volume->device));
	strlcpy(volume->name,name,sizeof(volume->name));
	if(label)strlcpy(volume->label,label,sizeof(volume->label));
	if(parent)strlcpy(volume->parent,parent,sizeof(volume->parent));
	if(filesystem)strlcpy(volume->filesystem,filesystem,sizeof(volume->filesystem));
	volume->removable=removable;
	volume->size=16U*1024U*1024U;
	volume->partition=(parent)?1:0;
}

static void scripted_setup(void){
	memset(scripted,0,sizeof(scripted));
	scripted_volume(0,"/dev/sda1","sda1","STICK",NULL,"vfat",true);
	scripted_volume(1,"/dev/sdb1","sdb1",NULL,NULL,"vfat",true);
	scripted_volume(2,"/dev/sdc1","sdc1",NULL,NULL,"vfat",false);
	scripted_volume(3,"/dev/sdd1","sdd1",NULL,NULL,"ext4",true);
	scripted_volume(4,"/dev/sde1","sde1",NULL,NULL,"vfat",true);
	scripted_volume(5,"/dev/sde1p1","sde1p1",NULL,"/dev/sde1","vfat",true);
	scripted_count=1;
	mounted_count=0;
	scripted_mount_count=0;
	scripted_partition_mounted=false;
	scripted_mode=SCRIPTED_STICK;
}

static void scripted_list(void){
	switch(scripted_mode){
		case SCRIPTED_NONE:scripted_count=0;break;
		case SCRIPTED_TWO:scripted_count=2;break;
		case SCRIPTED_FIXED:scripted_count=3;break;
		case SCRIPTED_OTHER:scripted_count=4;break;
		case SCRIPTED_DISK:scripted_count=6;break;
		default:scripted_count=1;break;
	}
}

static int scripted_scan(int bus,storaged_volumes*volumes){
	(void)bus;
	storaged_volumes_clear(volumes);
	for(size_t index=0;index<scripted_count;index++)
		if(storaged_volumes_add(volumes,&scripted[index])<0)return -1;
	return 0;
}

static bool scripted_is_mounted(const char*device){
	if(!device)return false;
	if(scripted_partition_mounted&&!strcmp(device,"/dev/sde1p1"))return true;
	for(size_t index=0;index<mounted_count;index++)
		if(!strcmp(mounted_devices[index],device))return true;
	return false;
}

static void scripted_mounted_add(const char*device){
	if(mounted_count>=sizeof(mounted_devices)/sizeof(*mounted_devices))return;
	strlcpy(mounted_devices[mounted_count],device?device:"",
		sizeof(mounted_devices[0]));
	mounted_count++;
}

static void scripted_mounted_drop(const char*device){
	for(size_t index=0;index<mounted_count;index++){
		if(strcmp(mounted_devices[index],device))continue;
		for(size_t rest=index;rest+1<mounted_count;rest++)
			strlcpy(mounted_devices[rest],mounted_devices[rest+1],
				sizeof(mounted_devices[0]));
		mounted_count--;
		return;
	}
}

static void report_send(const test_report*report){
	if(report_fd>=0)(void)write(report_fd,report,sizeof(*report));
}

static int scripted_mount(
	const char*source,const char*target,const char*type,
	unsigned long flags,const char*data
){
	test_report report={.kind=TEST_REPORT_MOUNT,.flags=flags};
	strlcpy(report.source,source?source:"",sizeof(report.source));
	strlcpy(report.target,target?target:"",sizeof(report.target));
	strlcpy(report.type,type?type:"",sizeof(report.type));
	strlcpy(report.data,data?data:"",sizeof(report.data));
	report_send(&report);
	/* The kernel refuses the mount: nothing is mounted. */
	if(scripted_mount_fails){
		errno=EIO;
		return -1;
	}
	if(scripted_write_refused&&!(flags&(unsigned long)MS_RDONLY)){
		errno=EROFS;
		return -1;
	}
	scripted_mounted_add(source);
	if(scripted_mount_count<sizeof(scripted_mounts)/sizeof(*scripted_mounts)){
		strlcpy(scripted_mounts[scripted_mount_count].source,source?source:"",
			sizeof(scripted_mounts[scripted_mount_count].source));
		strlcpy(scripted_mounts[scripted_mount_count].target,target?target:"",
			sizeof(scripted_mounts[scripted_mount_count].target));
		scripted_mount_count++;
	}
	return 0;
}

static int scripted_unmount(const char*target,unsigned long flags){
	test_report report={.kind=TEST_REPORT_UNMOUNT,.flags=flags};
	strlcpy(report.target,target?target:"",sizeof(report.target));
	report_send(&report);
	/* The kernel refuses to let the mount go: it stays where it is. */
	if(scripted_unmount_fails){
		errno=EIO;
		return -1;
	}
	for(size_t index=0;index<scripted_mount_count;index++){
		if(strcmp(scripted_mounts[index].target,target?target:""))continue;
		scripted_mounted_drop(scripted_mounts[index].source);
		for(size_t rest=index;rest+1<scripted_mount_count;rest++)
			scripted_mounts[rest]=scripted_mounts[rest+1];
		scripted_mount_count--;
		break;
	}
	return 0;
}

static int scripted_format(const storaged_volume*volume,const char*type,const char*label){
	test_report report={.kind=TEST_REPORT_FORMAT};
	strlcpy(report.source,volume?volume->device:"",sizeof(report.source));
	strlcpy(report.type,type?type:"",sizeof(report.type));
	strlcpy(report.data,label?label:"",sizeof(report.data));
	report_send(&report);
	return 0;
}

static const storaged_ops scripted_ops={
	.scan=scripted_scan,
	.mount=scripted_mount,
	.unmount=scripted_unmount,
	.format=scripted_format,
	.is_mounted=scripted_is_mounted,
};

static int failed_scan(int bus,storaged_volumes*volumes){
	(void)bus;
	storaged_volumes_clear(volumes);
	errno=EIO;
	return -1;
}

static void test_failed_refresh_stops_hot_loop(void){
	static const storaged_ops ops={.scan=failed_scan};
	storaged state={.ops=&ops,.bus=-1,.dirty=true};
	check(storaged_refresh(&state)<0&&!state.dirty,
		"a failed refresh clears dirty state before its retry");
}

/*
 * The table of the mounts the service made is full: nothing more may be
 * recorded, and a mount that cannot be recorded has to be undone again.
 */
static void fill_mount_table(storaged*state){
	storaged_mount*mounts;
	size_t index;
	if(!(mounts=calloc(STORAGED_MOUNTS_MAX,sizeof(*mounts))))return;
	for(index=0;index<STORAGED_MOUNTS_MAX;index++){
		snprintf(mounts[index].device,sizeof(mounts[index].device),
			"/dev/filler%u",(unsigned int)index);
		snprintf(mounts[index].target,sizeof(mounts[index].target),
			"/media/filler%u",(unsigned int)index);
	}
	free(state->mounts);
	state->mounts=mounts;
	state->mount_count=STORAGED_MOUNTS_MAX;
	state->mount_capacity=STORAGED_MOUNTS_MAX;
}

/* The table is empty again: the mounts that follow may be recorded. */
static void empty_mount_table(storaged*state){
	free(state->mounts);
	state->mounts=NULL;
	state->mount_count=0;
	state->mount_capacity=0;
}

/*
 * The server: it serves the bus and follows what the test asks it to do
 * with the device list, so the hotplug path can be walked without a real
 * device coming and going.
 */
static int server_main(const storaged_ops*ops,int command_fd,int ready_fd){
	storaged state;
	char ready='r';
	char done='c';
	if(fcntl(command_fd,F_SETFL,O_NONBLOCK)<0)_exit(3);
	if(storaged_open(&state,TEST_BUS_PATH,ops)<0){
		fprintf(stderr,"storaged service test: the server: %s\n",strerror(errno));
		_exit(1);
	}
	if(write(ready_fd,&ready,1)!=1)_exit(2);
	for(;;){
		char command;
		if(ipcbus_poll(state.bus,20)<0&&errno!=EINTR)break;
		if(read(command_fd,&command,1)==1){
			switch(command){
				case 'a':scripted_mode=SCRIPTED_TWO;break;
				case 'r':scripted_mode=SCRIPTED_STICK;break;
				case 'x':scripted_mode=SCRIPTED_NONE;break;
				case 'f':scripted_mode=SCRIPTED_FIXED;break;
				case 'o':scripted_mode=SCRIPTED_OTHER;break;
				case 'd':scripted_mode=SCRIPTED_DISK;break;
				/* The partition on the whole disk is mounted. */
				case 'm':scripted_partition_mounted=true;break;
				case 'u':scripted_partition_mounted=false;break;
				/* The kernel refuses the mount, or lets it go. */
				case 'e':scripted_mount_fails=true;break;
				case 'g':scripted_mount_fails=false;break;
				case 'n':scripted_unmount_fails=true;break;
				case 'p':scripted_unmount_fails=false;break;
				/* The media may not be written, or may again. */
				case 's':scripted_write_refused=true;break;
				case 't':scripted_write_refused=false;break;
				/* The table of the mounts is full, or empty again. */
				case 'q':fill_mount_table(&state);break;
				case 'z':empty_mount_table(&state);break;
				default:break;
			}
			scripted_list();
			(void)storaged_refresh(&state);
			/* The test waits for this before it goes on. */
			if(write(ready_fd,&done,1)!=1)break;
		}
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* The client.                                                         */
/* ------------------------------------------------------------------ */

/* The pipe the server answers on: a word when a command is carried out. */
static int server_ready=-1;

static int client_bus=-1;
static unsigned events;
static char last_action[32];
/*
 * The actions the front end has heard, in the order they came: an event
 * that is late is not the one that is waited for, and the test must not
 * mistake one for the other.
 */
#define EVENT_HISTORY 64
static char actions[EVENT_HISTORY][32];
static size_t action_count;

static void on_event(int bus,int sub,const ipcbus_message*msg,void*userdata){
	const char*action;
	(void)bus;(void)sub;(void)userdata;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	action=ipcbus_view_string(ipcbus_view_get(msg->value,"action"),NULL);
	if(!action)return;
	strlcpy(last_action,action,sizeof(last_action));
	events++;
	if(action_count<EVENT_HISTORY)
		strlcpy(actions[action_count++],action,sizeof(actions[0]));
}

/* Ask the server to do something, and wait until it has done it. */
static bool tell_server(int command_fd,char command){
	char done=0;
	if(write(command_fd,&command,1)!=1)return false;
	if(read(server_ready,&done,1)!=1)return false;
	return done=='c';
}

/* Forget what the front end has heard, so that what comes next is new. */
static void forget_actions(void){
	events=0;
	action_count=0;
	last_action[0]=0;
}

/*
 * Wait for an action to be heard. Every event that is late is taken in,
 * and only the action that is wanted ends the wait.
 */
static bool wait_for_action(const char*action,int rounds){
	size_t from=action_count;
	for(int round=0;round<rounds;round++){
		for(size_t index=from;index<action_count;index++)
			if(!strcmp(actions[index],action))return true;
		if(ipcbus_poll(client_bus,20)<0&&errno!=EINTR)break;
	}
	for(size_t index=from;index<action_count;index++)
		if(!strcmp(actions[index],action))return true;
	return false;
}

static void map_string(ipcbus_writer*writer,const char*key,const char*value){
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

/* One call with a map of strings as its arguments. */
static int call_strings(
	int bus,const char*name,const char*const*keys,const char*const*values,
	size_t count,int*status,ipcbus_result*reply
){
	ipcbus_writer writer;
	int result;
	reply->timeout_ms=TEST_WAIT_MS;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_write_map_begin(&writer)<0){
		ipcbus_writer_fini(&writer);
		return -1;
	}
	for(size_t index=0;index<count;index++)
		map_string(&writer,keys[index],values[index]);
	ipcbus_write_map_end(&writer);
	result=ipcbus_call_method_writer(bus,TEST_BUS_PATH,name,&writer,reply);
	ipcbus_writer_fini(&writer);
	if(result<0)return result;
	*status=reply->status;
	return 0;
}

static int read_report(test_report*report){
	ssize_t length=read(report_fd,report,sizeof(*report));
	return length==(ssize_t)sizeof(*report)?0:-1;
}

/* Take every report that is waiting, and forget them. */
static void drain_reports(void){
	test_report report;
	while(read_report(&report)==0){}
}

/* ------------------------------------------------------------------ */
/* The service, asked the things a caller may ask.                     */
/* ------------------------------------------------------------------ */

static void test_list(void){
	ipcbus_result reply={0};
	int status=0;
	const char*const*keys=NULL;
	const char*const*values=NULL;
	if(call_strings(client_bus,"List",keys,values,0,&status,&reply)<0){
		check(false,"the list of volumes is answered");
		return;
	}
	check(status==0,"the list of volumes is answered");
	if(status==0){
		ipcbus_view entry=ipcbus_view_at(reply.value,0);
		const char*device=ipcbus_view_string(ipcbus_view_get(entry,"device"),NULL);
		bool removable=false;
		check(ipcbus_view_count(reply.value)==1,"the list holds the one scripted volume");
		check(device&&!strcmp(device,"/dev/sda1"),"the list names the device");
		check(ipcbus_view_bool(ipcbus_view_get(entry,"removable"),&removable)&&removable,
			"the list says the volume can be taken away");
	}
	ipcbus_result_release(client_bus,&reply);
}

static void test_mount_refused(const char*device,const char*path,const char*options,
	int expected,const char*message
){
	ipcbus_result reply={0};
	int status=0;
	const char*keys[4];
	const char*values[4];
	size_t count=0;
	keys[count]="device",values[count++]=device;
	if(path){keys[count]="path",values[count++]=path;}
	if(options){keys[count]="options",values[count++]=options;}
	if(call_strings(client_bus,"Mount",keys,values,count,&status,&reply)<0){
		check(false,message);
		return;
	}
	check_status(status==-expected,status,message);
	ipcbus_result_release(client_bus,&reply);
}

/* A mount with a filesystem of its own. */
static void test_mount_filesystem(const char*device,const char*filesystem,
	int expected,const char*message
){
	ipcbus_result reply={0};
	int status=0;
	const char*keys[]={"device","filesystem"};
	const char*values[]={device,filesystem};
	if(call_strings(client_bus,"Mount",keys,values,2,&status,&reply)<0){
		check(false,message);
		return;
	}
	check_status(status==-expected,status,message);
	ipcbus_result_release(client_bus,&reply);
}

/*
 * A caller may not ask for what the policy holds: media that runs, media
 * that carries a setuid bit and media that brings device files along are
 * refused outright, not quietly mounted without them.
 */
static void test_mount_exec_refused(void){
	const char*const options[]={"exec","suid","dev","exec,suid,dev"};
	for(size_t index=0;index<sizeof(options)/sizeof(*options);index++){
		ipcbus_result reply={0};
		int status=0;
		const char*keys[]={"device","options"};
		const char*values[]={"/dev/sda1",options[index]};
		if(call_strings(client_bus,"Mount",keys,values,2,&status,&reply)<0){
			check(false,"media that can be taken away may not be asked to run programs");
			continue;
		}
		check_status(status==-EINVAL,status,
			"media that can be taken away may not be asked to run programs");
		ipcbus_result_release(client_bus,&reply);
	}
}

static void test_mount_flags(void){
	ipcbus_result reply={0};
	int status=0;
	test_report report;
	const char*keys[]={"device","options"};
	const char*values[]={"/dev/sda1","ro"};
	events=0;
	last_action[0]=0;
	if(call_strings(client_bus,"Mount",keys,values,2,&status,&reply)<0){
		check(false,"a volume is mounted when it is asked for");
		return;
	}
	check(status==0,"a volume is mounted when it is asked for");
	ipcbus_result_release(client_bus,&reply);
	if(status!=0)return;
	if(read_report(&report)<0){
		check(false,"the mount reached the kernel");
		return;
	}
	check(report.kind==TEST_REPORT_MOUNT,"the mount reached the kernel");
	check(report.flags&(unsigned long)MS_NOSUID,
		"media that can be taken away is mounted nosuid");
	check(report.flags&(unsigned long)MS_NODEV,
		"media that can be taken away is mounted nodev");
	check(report.flags&(unsigned long)MS_NOEXEC,
		"media that can be taken away is mounted noexec");
	check(!strcmp(report.source,"/dev/sda1"),"the device is the one that was asked for");
	check(!strcmp(report.target,"/media/STICK"),
		"the mount point is one the service named, not one the caller named");
	check(mount_data_exact(report.data,getuid(),getgid()),
		"the media is mounted for the one who asked for it, and for nobody else");
	/* The front end is told that the volume is mounted. */
	check(wait_for_action("mounted",TEST_EVENT_WAIT),"the mount is announced");
}

/* The same volume is not mounted twice, and not under another name. */
static void test_mount_twice(void){
	ipcbus_result reply={0};
	int status=0;
	const char*keys[]={"device"};
	const char*values[]={"/dev/sda1"};
	if(call_strings(client_bus,"Mount",keys,values,1,&status,&reply)<0){
		check(false,"a volume that is mounted is not mounted again");
		return;
	}
	check_status(status==-EBUSY,status,"a volume that is mounted is not mounted again");
	ipcbus_result_release(client_bus,&reply);
}

/* The volume is unmounted again, and the front end is told about it. */
static void test_unmount(void){
	ipcbus_result reply={0};
	int status=0;
	test_report report;
	const char*keys[]={"path"};
	const char*values[]={"/media/STICK"};
	events=0;
	last_action[0]=0;
	if(call_strings(client_bus,"Unmount",keys,values,1,&status,&reply)<0){
		check(false,"a volume is unmounted when it is asked for");
		return;
	}
	check_status(status==0,status,"a volume is unmounted when it is asked for");
	ipcbus_result_release(client_bus,&reply);
	if(status!=0)return;
	if(read_report(&report)<0){
		check(false,"the unmount reached the kernel");
		return;
	}
	check(report.kind==TEST_REPORT_UNMOUNT,"the unmount reached the kernel");
	check(!strcmp(report.target,"/media/STICK"),
		"the mount point is the one that was asked for");
	check(wait_for_action("unmounted",TEST_EVENT_WAIT),"the unmount is announced");
}

/* What the service did not mount is not the caller's to take down. */
static void test_unmount_refused(void){
	ipcbus_result reply={0};
	int status=0;
	const char*keys[]={"path"};
	const char*values[]={"/media/not-ours"};
	if(call_strings(client_bus,"Unmount",keys,values,1,&status,&reply)<0){
		check(false,"a mount point the service did not make is not unmounted");
		return;
	}
	check_status(status==-EPERM,status,
		"a mount point the service did not make is not unmounted");
	ipcbus_result_release(client_bus,&reply);
}

static void test_format(
	const char*device,const char*filesystem,const char*label,int expected,
	const char*message,bool want_report
){
	ipcbus_result reply={0};
	int status=0;
	const char*keys[]={"device","filesystem","label"};
	const char*values[]={device,filesystem,label};
	if(call_strings(client_bus,"Format",keys,values,3,&status,&reply)<0){
		check(false,message);
		return;
	}
	check_status(status==-expected,status,message);
	ipcbus_result_release(client_bus,&reply);
	if(!want_report||expected)return;
	{
		test_report report;
		if(read_report(&report)<0){
			check(false,"the format reached the device");
			return;
		}
		check(report.kind==TEST_REPORT_FORMAT,"the format reached the device");
		check(!strcmp(report.type,filesystem),
			"the format is made with the filesystem that was asked for");
		check(!strcmp(report.data,label),
			"the format is made with the label that was asked for");
	}
}

/*
 * The Format method is root's alone: an ordinary user is turned away. The
 * method that only reads is what everyone may use, and mounting is what
 * the account of the seat may do.
 */
typedef struct test_user_answer{
	/* Whether the call was turned away, and how it was answered. */
	bool format_refused;
	int format_status;
	int list_status;
	int mount_status;
	int unmount_status;
	/* Why a call did not get through at all. */
	int format_errno;
	int list_errno;
	int mount_errno;
	int unmount_errno;
	/* What the child could not do, zero when it could. */
	int error;
	bool answered;
}test_user_answer;

/*
 * A child that is nobody but a member of the group of the accounts that
 * manage the volumes, or not even that, and what it could do.
 */
static void test_user_calls(gid_t storage_gid,bool in_group){
	int pipefd[2];
	pid_t child;
	test_user_answer answer={0};
	if(pipe(pipefd)<0){
		check(false,"a pipe for the user's answer");
		return;
	}
	fflush(stdout);
	if((child=fork())<0){
		close(pipefd[0]),close(pipefd[1]);
		check(false,"the test forks for the ordinary user");
		return;
	}
	if(!child){
		ipcbus_result reply={0};
		const char*format_keys[]={"device","filesystem"};
		const char*format_values[]={"/dev/sda1","vfat"};
		const char*mount_keys[]={"device"};
		const char*mount_values[]={"/dev/sda1"};
		const char*unmount_keys[]={"path"};
		const char*unmount_values[]={"/media/STICK"};
		int status=0;
		int bus;
		close(pipefd[0]);
		/*
		 * A bus belongs to the process that made it: the one forked
		 * since may not use it. The ordinary user makes its own, once
		 * it is no longer root.
		 */
		if(setgid(in_group?storage_gid:TEST_GID)<0)answer.error=10;
		else if(setuid(TEST_UID)<0)answer.error=11;
		else if((bus=ipcbus_create())<0)answer.error=13;
		else{
			if(call_strings(bus,"Format",format_keys,format_values,2,&status,&reply)<0){
				/*
				 * The bus turns the call away before it reaches the
				 * service, so there is no answer at all: a refusal
				 * is a refusal, and a reply that carries an error is
				 * one too.
				 */
				answer.format_refused=true;
				answer.format_status=-errno;
				answer.format_errno=errno;
			}else{
				answer.format_refused=status<0;
				answer.format_status=status;
				ipcbus_result_release(bus,&reply);
			}
			if(call_strings(bus,"List",NULL,NULL,0,&status,&reply)<0){
				answer.error=12;
				answer.list_errno=errno;
			}else{
				answer.list_status=status;
				ipcbus_result_release(bus,&reply);
			}
			if(call_strings(bus,"Mount",mount_keys,mount_values,1,&status,&reply)<0){
				answer.mount_status=-errno;
				answer.mount_errno=errno;
			}else{
				answer.mount_status=status;
				ipcbus_result_release(bus,&reply);
			}
			if(call_strings(bus,"Unmount",unmount_keys,unmount_values,1,&status,&reply)<0){
				answer.unmount_status=-errno;
				answer.unmount_errno=errno;
			}else{
				answer.unmount_status=status;
				ipcbus_result_release(bus,&reply);
			}
			ipcbus_destroy(bus);
		}
		answer.answered=true;
		if(write(pipefd[1],&answer,sizeof(answer))!=(ssize_t)sizeof(answer))_exit(12);
		_exit(0);
	}
	close(pipefd[1]);
	if(read(pipefd[0],&answer,sizeof(answer))==(ssize_t)sizeof(answer)){
		if(answer.error)
			printf("storaged: the ordinary user could not call (error %d, errno %d)\n",
				answer.error,answer.list_errno);
		else
			printf("storaged: the ordinary user asked to format (refused %d, status %d)\n",
				answer.format_refused?1:0,answer.format_status);
		check(answer.error==0,"the ordinary user could make its calls");
		check(answer.format_refused&&
			(answer.format_status==-EACCES||answer.format_status==-EPERM),
			"an ordinary user cannot ask for a device to be formatted");
		check(answer.list_status==0,
			"an ordinary user may ask for the list of volumes");
		if(in_group){
			check(answer.mount_status==0,
				"the account of the seat may mount a volume");
			check(answer.unmount_status==0,
				"the account of the seat may unmount a volume");
		}else{
			check(answer.mount_status==-EACCES||answer.mount_status==-EPERM,
				"an ordinary user that is not of the seat may not mount a volume");
			check(answer.unmount_status==-EACCES||answer.unmount_status==-EPERM,
				"an ordinary user that is not of the seat may not unmount a volume");
		}
	}else
		check(false,"the ordinary user answered");
	close(pipefd[0]);
	(void)waitpid(child,NULL,0);
}

/* A device that comes and one that goes are told apart. */
static void test_hotplug(int command_fd){
	forget_actions();
	if(!tell_server(command_fd,'a')){
		check(false,"the test asks for a device to come");
		return;
	}
	check(wait_for_action("added",TEST_EVENT_WAIT),
		"a device that comes is announced as added");
	forget_actions();
	if(!tell_server(command_fd,'r')){
		check(false,"the test asks for a device to go");
		return;
	}
	check(wait_for_action("removed",TEST_EVENT_WAIT),
		"a device that goes is announced as removed");
}

/*
 * The media is taken away: what was mounted on it is let go of by the
 * service itself, and the directory it made is taken away with it.
 */
static void test_hotplug_unmount(int command_fd){
	ipcbus_result reply={0};
	int status=0;
	test_report report;
	const char*keys[]={"device"};
	const char*values[]={"/dev/sda1"};
	struct stat status_of_target;
	/* The reports that are late are not the one this test waits for. */
	drain_reports();
	if(call_strings(client_bus,"Mount",keys,values,1,&status,&reply)<0){
		check(false,"a volume is mounted before the media is taken away");
		return;
	}
	check_status(status==0,status,"a volume is mounted before the media is taken away");
	ipcbus_result_release(client_bus,&reply);
	if(status!=0)return;
	if(read_report(&report)<0){
		check(false,"the mount reached the kernel");
		return;
	}
	/* The device goes, and with it the list the service holds. */
	memset(&report,0,sizeof(report));
	if(!tell_server(command_fd,'x')){
		check(false,"the test asks for the media to be taken away");
		return;
	}
	for(int round=0;round<TEST_EVENT_WAIT;round++){
		if(ipcbus_poll(client_bus,20)<0&&errno!=EINTR)break;
		if(read_report(&report)==0&&report.kind==TEST_REPORT_UNMOUNT)break;
	}
	check(report.kind==TEST_REPORT_UNMOUNT,
		"the service lets go of the mount when the media is taken away");
	check(report.flags&(unsigned long)MNT_DETACH,
		"the mount is let go of lazily, so that nothing is left holding it");
	check(stat("/media/STICK",&status_of_target)<0,
		"the directory the service made is taken away with the media");
}

/* The stick is in the list the service holds again. */
static bool bring_stick_back(int command_fd){
	forget_actions();
	if(!tell_server(command_fd,'r'))return false;
	(void)wait_for_action("added",TEST_EVENT_WAIT);
	return true;
}

/*
 * A mount point the service does not remember is not the service's to
 * take down: the volume was never mounted, so it is not there.
 */
static void check_not_remembered(const char*target,const char*message){
	ipcbus_result reply={0};
	int status=0;
	const char*keys[]={"path"};
	const char*values[]={target};
	if(call_strings(client_bus,"Unmount",keys,values,1,&status,&reply)<0){
		check(false,message);
		return;
	}
	check_status(status==-EPERM,status,message);
	ipcbus_result_release(client_bus,&reply);
}

/*
 * A mount that fails leaves nothing behind: the directory the service
 * made is taken away again, and the volume is not remembered.
 */
static void test_mount_failure_leaves_nothing(int command_fd){
	ipcbus_result reply={0};
	int status=0;
	test_report report;
	const char*keys[]={"device"};
	const char*values[]={"/dev/sda1"};
	struct stat info;
	drain_reports();
	if(!bring_stick_back(command_fd)){
		check(false,"the test asks for the stick to come back");
		return;
	}
	/* The kernel refuses the mount. */
	if(!tell_server(command_fd,'e')){
		check(false,"the test asks for the mount to fail");
		return;
	}
	if(call_strings(client_bus,"Mount",keys,values,1,&status,&reply)<0){
		check(false,"a mount that fails is answered");
		return;
	}
	check_status(status==-EIO,status,
		"a mount that fails is answered with the error the kernel gave");
	ipcbus_result_release(client_bus,&reply);
	if(read_report(&report)<0){
		check(false,"the mount reached the kernel");
		return;
	}
	check(report.kind==TEST_REPORT_MOUNT,"the mount reached the kernel");
	check(stat(report.target,&info)<0,
		"the directory the service made is taken away when the mount fails");
	check_not_remembered(report.target,
		"a volume that was not mounted is not remembered");
	/* The mount works again: nothing was left behind. */
	if(!tell_server(command_fd,'g'))
		check(false,"the test asks for the mount to work again");
}

/*
 * Removable media is mounted to be written without being asked. What the
 * kernel will not write is read, but not for a caller that asked to write.
 */
static void test_mount_write_refused(int command_fd){
	ipcbus_result reply={0};
	int status=0;
	test_report report;
	const char*keys[]={"device","options"};
	const char*values[]={"/dev/sda1","rw"};
	drain_reports();
	if(!tell_server(command_fd,'s')){
		check(false,"the test asks for media that cannot be written");
		return;
	}
	if(call_strings(client_bus,"Mount",keys,values,2,&status,&reply)<0){
		check(false,"a write mount that is refused is answered");
		goto out;
	}
	check_status(status==-EROFS,status,
		"a caller that asks to write is told the media cannot be written");
	ipcbus_result_release(client_bus,&reply);
	check(!read_report(&report)&&!strncmp(report.data,"rw,",3U)&&
		!strstr(report.data,"norecovery"),
		"a caller that asks to write gets the media repaired as usual");
	drain_reports();
	if(call_strings(client_bus,"Mount",keys,values,1,&status,&reply)<0){
		check(false,"media that cannot be written is still mounted");
		goto out;
	}
	check_status(status==0,status,"media that cannot be written is still mounted");
	ipcbus_result_release(client_bus,&reply);
	check(!read_report(&report)&&strstr(report.data,",rw,norecovery")!=NULL&&
		!(report.flags&(unsigned long)MS_RDONLY),
		"removable media is first asked to be written, without repair");
	check(!read_report(&report)&&(report.flags&(unsigned long)MS_RDONLY)&&
		mount_data_exact(report.data,getuid(),getgid()),
		"and is then mounted read-only, without write consent");
	test_unmount();
out:
	if(!tell_server(command_fd,'t'))
		check(false,"the test asks for the media to be written again");
}

/*
 * A mount that cannot be remembered is taken down again: the service
 * leaves no mount behind that it cannot undo, and the directory it made
 * goes with it.
 */
static void test_record_failure_rolls_back(int command_fd){
	ipcbus_result reply={0};
	int status=0;
	test_report report;
	const char*keys[]={"device"};
	const char*values[]={"/dev/sda1"};
	const char*unmount_keys[]={"path"};
	const char*unmount_values[]={"/media/STICK"};
	struct stat info;
	bool undone=false;
	drain_reports();
	/* The table of the mounts the service made is full. */
	if(!tell_server(command_fd,'q')){
		check(false,"the test fills the table of the mounts");
		return;
	}
	if(call_strings(client_bus,"Mount",keys,values,1,&status,&reply)<0){
		check(false,"a mount that cannot be remembered is answered");
		return;
	}
	check_status(status==-ENOSPC,status,
		"a mount that cannot be remembered is answered with the error the table gave");
	ipcbus_result_release(client_bus,&reply);
	/* The mount is taken down again: the service undoes what it cannot keep. */
	for(int round=0;round<TEST_EVENT_WAIT;round++){
		if(ipcbus_poll(client_bus,20)<0&&errno!=EINTR)break;
		if(read_report(&report)==0&&report.kind==TEST_REPORT_UNMOUNT){
			undone=true;
			break;
		}
	}
	check(undone,"the mount that cannot be remembered is taken down again");
	check(stat("/media/STICK",&info)<0,
		"the directory the service made is taken away when the mount is undone");
	check_not_remembered("/media/STICK",
		"a mount that was taken down is not remembered");
	/* The table is empty again for the mounts that follow. */
	if(!tell_server(command_fd,'z')){
		check(false,"the test empties the table of the mounts");
		return;
	}
	/* The volume may be mounted again: nothing was left behind. */
	if(call_strings(client_bus,"Mount",keys,values,1,&status,&reply)<0){
		check(false,"the volume is mounted again once the table is empty");
		return;
	}
	check_status(status==0,status,
		"the volume is mounted again once the table is empty");
	ipcbus_result_release(client_bus,&reply);
	if(status!=0)return;
	if(call_strings(client_bus,"Unmount",unmount_keys,unmount_values,1,&status,&reply)<0){
		check(false,"the volume is unmounted again");
		return;
	}
	check_status(status==0,status,"the volume is unmounted again");
	ipcbus_result_release(client_bus,&reply);
}

/*
 * The media is taken away and the mount cannot be let go of: the service
 * keeps the record, so that the mount can be taken down again later, and
 * the directory it made stays as well.
 */
static void test_hotplug_unmount_failure(int command_fd){
	ipcbus_result reply={0};
	int status=0;
	const char*mount_keys[]={"device"};
	const char*mount_values[]={"/dev/sdb1"};
	const char*unmount_keys[]={"path"};
	const char*unmount_values[]={"/media/sdb1"};
	struct stat info;
	drain_reports();
	/* A second device is there as well, and it is not mounted yet. */
	forget_actions();
	if(!tell_server(command_fd,'a')){
		check(false,"the test asks for a second device");
		return;
	}
	(void)wait_for_action("added",TEST_EVENT_WAIT);
	if(call_strings(client_bus,"Mount",mount_keys,mount_values,1,&status,&reply)<0){
		check(false,"a volume is mounted before the media is taken away");
		return;
	}
	check_status(status==0,status,
		"a volume is mounted before the media is taken away");
	ipcbus_result_release(client_bus,&reply);
	if(status!=0)return;
	/* The mount cannot be let go of. */
	if(!tell_server(command_fd,'n')){
		check(false,"the test asks for the unmount to fail");
		return;
	}
	/* The device goes, and with it the list the service holds. */
	if(!tell_server(command_fd,'x')){
		check(false,"the test asks for the media to be taken away");
		return;
	}
	/* The service still knows the mount, and tries to take it down. */
	if(call_strings(client_bus,"Unmount",unmount_keys,unmount_values,1,&status,&reply)<0){
		check(false,"the service still knows the mount it could not let go of");
		return;
	}
	check_status(status==-EIO,status,
		"the service still knows the mount it could not let go of");
	ipcbus_result_release(client_bus,&reply);
	check(stat("/media/sdb1",&info)>=0,
		"the directory the service made stays while the mount is there");
	/* The unmount works again, and the mount goes. */
	if(!tell_server(command_fd,'p')){
		check(false,"the test asks for the unmount to work again");
		return;
	}
	if(call_strings(client_bus,"Unmount",unmount_keys,unmount_values,1,&status,&reply)<0){
		check(false,"the mount is taken down when the kernel lets it go");
		return;
	}
	check_status(status==0,status,
		"the mount is taken down when the kernel lets it go");
	ipcbus_result_release(client_bus,&reply);
}

/* The list the front end watches holds what the service knows. */
static void test_volumes_property(void){
	ipcbus_result reply={0};
	reply.timeout_ms=TEST_WAIT_MS;
	if(ipcbus_read_property(client_bus,TEST_BUS_PATH,"Volumes",&reply)<0){
		check(false,"the volumes are published");
		return;
	}
	check(reply.status==0,"the volumes are published");
	if(reply.status==0)
		check(ipcbus_view_count(reply.value)==1,"the published volumes are the ones that are known");
	ipcbus_result_release(client_bus,&reply);
}

/* The service, asked the things a caller may ask.  The failures are the
 * ones this test found; the caller adds them to its own.
 */
int storaged_service_test(void){
	int command[2],report[2],ready[2];
	pid_t child;
	char marker=0;
	gid_t storage_gid=0;
	bool have_storage_group=false;
	test_failed_refresh_stops_hot_loop();
	scripted_setup();
	if(mkdir(STORAGED_MEDIA_ROOT,0755)<0&&errno!=EEXIST){
		printf("FAIL: the media root: %s\n",strerror(errno));
		return 1;
	}
	if(pipe(command)<0||pipe(report)<0||pipe(ready)<0){
		printf("FAIL: the pipes for the server\n");
		return 1;
	}
	fflush(stdout);
	if((child=fork())<0){
		printf("FAIL: the test forks for the server\n");
		return 1;
	}
	if(!child){
		close(command[1]);
		close(report[0]);
		close(ready[0]);
		report_fd=report[1];
		(void)server_main(&scripted_ops,command[0],ready[1]);
		_exit(0);
	}
	close(command[0]);
	close(report[1]);
	close(ready[1]);
	report_fd=report[0];
	server_ready=ready[0];
	/*
	 * The reports are read without waiting: a report that is late is
	 * not the one that is waited for, and the test must not stop at it.
	 */
	if(fcntl(report_fd,F_SETFL,O_NONBLOCK)<0){
		printf("FAIL: the reports cannot be read without waiting\n");
		return 1;
	}
	if(read(server_ready,&marker,1)!=1){
		printf("FAIL: the server did not come up\n");
		return 1;
	}
	if((client_bus=ipcbus_create())<0){
		printf("FAIL: the test cannot reach the bus\n");
		return 1;
	}
	if(ipcbus_subscribe(client_bus,TEST_BUS_PATH,"Events",on_event,NULL)<0)
		check(false,"the front end can listen for the changes");
	have_storage_group=storaged_group_id(STORAGED_STORAGE_GROUP,&storage_gid);
	test_list();
	/* A caller may not name the place to mount on. */
	test_mount_refused("/dev/sda1","/media/stick",NULL,EINVAL,
		"a caller may not name the place to mount on");
	/* The filesystem is the media's own. */
	test_mount_filesystem("/dev/sda1","tmpfs",EINVAL,
		"a caller may not name a filesystem the media does not hold");
	test_mount_filesystem("/dev/sda1","9p",EINVAL,
		"a caller may not name a filesystem the media does not hold");
	/* A fixed disk is the system's own. */
	if(!tell_server(command[1],'f'))check(false,"the test asks for a fixed disk");
	else{
		forget_actions();
		(void)wait_for_action("added",TEST_EVENT_WAIT);
		test_mount_refused("/dev/sdc1",NULL,NULL,EPERM,
			"a fixed disk is not mounted");
		if(!tell_server(command[1],'r'))check(false,"the test asks for the stick back");
		else{
			forget_actions();
			(void)wait_for_action("removed",TEST_EVENT_WAIT);
		}
	}
	/* A filesystem the service does not know is not mounted. */
	if(!tell_server(command[1],'o'))check(false,"the test asks for another filesystem");
	else{
		forget_actions();
		(void)wait_for_action("added",TEST_EVENT_WAIT);
		test_mount_filesystem("/dev/sdd1","ext4",ENOTSUP,
			"a filesystem the service does not know is not mounted");
		if(!tell_server(command[1],'r'))check(false,"the test asks for the stick back");
		else{
			forget_actions();
			(void)wait_for_action("removed",TEST_EVENT_WAIT);
		}
	}
	/* A caller may not ask for what the policy holds. */
	test_mount_exec_refused();
	/* A volume that is mounted is not mounted again. */
	test_mount_flags();
	test_mount_twice();
	test_unmount_refused();
	test_unmount();
	/* A volume that is mounted is not formatted either. */
	test_mount_flags();
	test_format("/dev/sda1","vfat","",EBUSY,
		"a volume that is mounted is not formatted",false);
	test_unmount();
	test_format("/dev/sda1","ext4","",ENOTSUP,
		"a filesystem the formatter does not write is refused",false);
	test_format("/dev/sda1","vfat","AUXTEST",0,
		"a device is formatted when it is asked for",true);
	/* A whole disk whose partition is mounted is not written to. */
	if(!tell_server(command[1],'d'))check(false,"the test asks for a whole disk");
	else{
		forget_actions();
		(void)wait_for_action("added",TEST_EVENT_WAIT);
		/*
		 * The partition on the disk is mounted: the mount table is
		 * the server's own, and the server is the one that is told.
		 */
		if(!tell_server(command[1],'m'))check(false,"the test mounts the partition");
		test_format("/dev/sde1","vfat","",EBUSY,
			"a whole disk whose partition is mounted is not written to",false);
		if(!tell_server(command[1],'u'))check(false,"the test unmounts the partition");
		if(!tell_server(command[1],'r'))check(false,"the test asks for the stick back");
		else{
			forget_actions();
			(void)wait_for_action("removed",TEST_EVENT_WAIT);
		}
	}
	/* A fixed disk is not written to either. */
	if(!tell_server(command[1],'f'))check(false,"the test asks for a fixed disk");
	else{
		forget_actions();
		(void)wait_for_action("added",TEST_EVENT_WAIT);
		test_format("/dev/sdc1","vfat","",EPERM,
			"a fixed disk is not formatted",false);
		if(!tell_server(command[1],'r'))check(false,"the test asks for the stick back");
		else{
			forget_actions();
			(void)wait_for_action("removed",TEST_EVENT_WAIT);
		}
	}
	/* Who may mount and unmount. */
	if(have_storage_group){
		test_user_calls(storage_gid,true);
		test_user_calls(storage_gid,false);
	}else
		printf("storaged: the group of the accounts that manage the volumes is not there\n");
	test_volumes_property();
	test_hotplug(command[1]);
	test_hotplug_unmount(command[1]);
	/* A mount that fails leaves nothing behind. */
	test_mount_failure_leaves_nothing(command[1]);
	/* Media the kernel will not write. */
	test_mount_write_refused(command[1]);
	/* A mount that cannot be remembered is taken down again. */
	test_record_failure_rolls_back(command[1]);
	/* A mount that cannot be let go of is kept in the record. */
	test_hotplug_unmount_failure(command[1]);
	ipcbus_destroy(client_bus);
	close(command[1]);
	close(report_fd);
	{
		int status;
		(void)kill(child,SIGKILL);
		(void)waitpid(child,&status,0);
	}
	if(failures){
		printf("storaged service test: %u failure(s)\n",failures);
		return (int)failures;
	}
	puts("storaged service test: all checks passed");
	return 0;
}
