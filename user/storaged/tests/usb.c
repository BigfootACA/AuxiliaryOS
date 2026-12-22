/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The removable media path, on the device the QEMU USB fixture brings up:
 * the disk is formatted, mounted the way the policy mounts media that can
 * be taken away, read and written, and unmounted again.
 */

#include"../storaged-private.h"
#include"../../toolbox/mount_table.h"
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

#define USB_TEST_MOUNT_POINT "/media/storaged-usb"
#define USB_TEST_FILE "/media/storaged-usb/storaged.txt"
#define USB_TEST_PAYLOAD "storaged removable media fixture"
/* The account the media is mounted for: not root, so that it is seen. */
#define USB_TEST_OWNER 1234
/* The bus the service under test answers on. */
#define USB_TEST_BUS_PATH "/test/storage-usb"
/* A mount made outside the service, as another program would make it. */
#define USB_TEST_EXTERNAL "/media/usb-external"
#define USB_TEST_WAIT_CALL_MS 10000
/* The service is asked for things only once it is on the bus. */
#define USB_TEST_WAIT_SERVICE_MS 10000
/* The controller is reset first and the disk follows it, so the test waits. */
#define USB_TEST_WAIT_MS 10000
#define USB_TEST_POLL_MS 100

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

/* The removable volume the fixture brought up, if there is one. */
static storaged_volume*find_removable(storaged_volumes*volumes){
	for(size_t index=0;index<volumes->count;index++){
		storaged_volume*volume=&volumes->entries[index];
		if(volume->removable&&volume->size)return volume;
	}
	return NULL;
}

/* The partition of a removable disk, when the disk has one. */
static storaged_volume*find_partition(storaged_volumes*volumes){
	for(size_t index=0;index<volumes->count;index++){
		storaged_volume*volume=&volumes->entries[index];
		if(volume->removable&&volume->partition)return volume;
	}
	return NULL;
}

/* What the mount table says about the mount that was made. */
static bool find_mount(const char*target,struct toolbox_mount_info*out){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	bool found=false;
	if(mount_table_snapshot(&entries,&count)<0)return false;
	for(size_t index=0;index<count;index++){
		if(strcmp(entries[index].target,target))continue;
		*out=entries[index];
		found=true;
		break;
	}
	free(entries);
	return found;
}

static bool other_uid_cannot_read(const char*path){
	int status;
	pid_t child;
	child=fork();
	if(child<0)return false;
	if(!child){
		int fd;
		if(setgroups(0,NULL)||setresgid(1235,1235,1235)||
			setresuid(1235,1235,1235))_exit(2);
		fd=open(path,O_RDONLY|O_CLOEXEC);
		if(fd>=0){close(fd);_exit(0);}
		_exit(errno==EACCES?1:2);
	}
	if(waitpid(child,&status,0)<0)return false;
	return WIFEXITED(status)&&WEXITSTATUS(status)==1;
}

/* The mount of a device, wherever the service put it. */
static bool find_mount_of(const char*device,struct toolbox_mount_info*out){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	bool found=false;
	const char*base=strrchr(device,'/');
	base=base?base+1:device;
	if(mount_table_snapshot(&entries,&count)<0)return false;
	for(size_t index=0;index<count;index++){
		const char*source=entries[index].source;
		const char*source_base;
		if(!source||!source[0])continue;
		source_base=strrchr(source,'/');
		source_base=source_base?source_base+1:source;
		if(strcmp(source_base,base))continue;
		*out=entries[index];
		found=true;
		break;
	}
	free(entries);
	return found;
}

/* What the kernel publishes, so that a failure says what was there. */
static void print_volumes(const storaged_volumes*volumes){
	for(size_t index=0;index<volumes->count;index++){
		const storaged_volume*volume=&volumes->entries[index];
		printf("storaged: volume %s name %s size %llu removable %d partition %d fs %s\n",
			volume->device,volume->name,(unsigned long long)volume->size,
			volume->removable?1:0,volume->partition,volume->filesystem);
	}
}

/*
 * The disk the fixture brings up is a real block device of the kernel, but
 * it takes a moment to appear: the controller is reset first and the disk
 * follows it. The test waits for it rather than giving up at once.
 */
static storaged_volume*wait_for_volume(
	int bus,storaged_volumes*volumes,storaged_volume*(*find)(storaged_volumes*)
){
	size_t last=(size_t)-1;
	for(int waited=0;waited<USB_TEST_WAIT_MS;waited+=USB_TEST_POLL_MS){
		storaged_volume*volume;
		storaged_volumes_clear(volumes);
		if(storaged_scan(bus,volumes)==0){
			if(volumes->count!=last){
				last=volumes->count;
				print_volumes(volumes);
			}
			if((volume=find(volumes)))return volume;
		}
		usleep((unsigned)USB_TEST_POLL_MS*1000U);
	}
	return NULL;
}

/* The disk the fixture brought up is a real block device of the kernel. */
static void test_device_present(int bus){
	storaged_volumes volumes={0};
	storaged_volume*volume=wait_for_volume(bus,&volumes,find_removable);
	check(volume!=NULL,"the USB fixture brought up a removable disk");
	if(volume){
		printf("storaged: removable %s (%llu bytes, partition %d)\n",
			volume->device,(unsigned long long)volume->size,volume->partition);
	}
	storaged_volumes_clear(&volumes);
}

/*
 * The device is given a filesystem the kernel can read back. The partition
 * is the one that is formatted: the disk holds the table that names it.
 */
static storaged_volume format_device(int bus){
	storaged_volumes volumes={0};
	storaged_volume copy;
	storaged_volume*volume;
	memset(&copy,0,sizeof(copy));
	volume=wait_for_volume(bus,&volumes,find_partition);
	if(!volume){
		check(false,"the USB fixture brought up a removable disk with a partition");
		storaged_volumes_clear(&volumes);
		return copy;
	}
	copy=*volume;
	if(storaged_default_ops.format(volume,"vfat","AUXUSB")<0){
		check(false,"the removable disk is given a filesystem");
		storaged_volumes_clear(&volumes);
		memset(&copy,0,sizeof(copy));
		return copy;
	}
	/*
	 * The media carries a name now, and the service mounts it under a
	 * name of its own that is taken from it. The test looks where the
	 * service will mount it, and that is where the media says it is:
	 * the volume is read again, for the label the format wrote on it.
	 */
	storaged_volumes_clear(&volumes);
	volume=wait_for_volume(bus,&volumes,find_partition);
	if(volume)copy=*volume;
	storaged_volumes_clear(&volumes);
	return copy;
}

/* The disk is mounted the way the policy mounts media that can be taken
 * away, and it is mounted with the flags the policy asked for.
 */
static void test_mount(const storaged_volume*volume){
	unsigned long flags=0;
	int fd;
	char buffer[64];
	char data[64];
	ssize_t length;
	struct stat status;
	struct toolbox_mount_info mount;
	if(storaged_parse_options(&flags,data,sizeof(data),"rw")<0){
		check(false,"the media mount asks for writable policy flags");
		return;
	}
	if(!(flags&MS_NOSUID)||!(flags&MS_NODEV)||!(flags&MS_NOEXEC)){
		check(false,
			"the policy asks for nosuid, nodev and noexec on removable media");
		return;
	}
	if(mkdir(STORAGED_MEDIA_ROOT,0755)<0&&errno!=EEXIST){
		check(false,"the media root is there");
		return;
	}
	if(mkdir(USB_TEST_MOUNT_POINT,0755)<0&&errno!=EEXIST){
		check(false,"the mount point is there");
		return;
	}
	/*
	 * The media is mounted for the one who asked for it, and the owner
	 * is the service's own doing: a caller never names it. The owner
	 * named here is an account of its own, so that the media is seen to
	 * take the owner the mount says.
	 */
	if(storaged_owner_options(USB_TEST_OWNER,USB_TEST_OWNER,data,sizeof(data))<0){
		check(false,"the owner of the media is named");
		return;
	}
	if(storaged_mode_options(data,sizeof(data))<0){
		check(false,"the media masks are narrowed by policy");
		return;
	}
	if(storaged_default_ops.mount(
		volume->device,USB_TEST_MOUNT_POINT,"vfat",flags,data
	)<0){
		check(false,"the removable disk is mounted");
		return;
	}
	check(true,"the removable disk is mounted");
	if(!find_mount(USB_TEST_MOUNT_POINT,&mount)){
		check(false,"the mount table holds the mount that was made");
		return;
	}
	check(mount.flags&(unsigned long)MS_NOSUID,
		"the mount the kernel made has nosuid");
	check(mount.flags&(unsigned long)MS_NODEV,
		"the mount the kernel made has nodev");
	check(mount.flags&(unsigned long)MS_NOEXEC,
		"the mount the kernel made has noexec");
	check(!(mount.flags&(unsigned long)MS_RDONLY),
		"the mount the kernel made is writable");
	/* The media holds what was written to it. */
	if((fd=open(USB_TEST_FILE,O_WRONLY|O_CREAT|O_TRUNC,0644))<0){
		check(false,"a file is written to the mounted media");
		return;
	}
	length=write(fd,USB_TEST_PAYLOAD,sizeof(USB_TEST_PAYLOAD)-1U);
	check(length==(ssize_t)(sizeof(USB_TEST_PAYLOAD)-1U),
		"the file on the mounted media is written");
	close(fd);
	if((fd=open(USB_TEST_FILE,O_RDONLY))<0){
		check(false,"the file on the mounted media is read back");
		return;
	}
	length=read(fd,buffer,sizeof(buffer)-1U);
	close(fd);
	check(length==(ssize_t)(sizeof(USB_TEST_PAYLOAD)-1U)&&
		!memcmp(buffer,USB_TEST_PAYLOAD,sizeof(USB_TEST_PAYLOAD)-1U),
		"the file on the mounted media holds what was written to it");
	if(stat(USB_TEST_FILE,&status)==0){
		check(status.st_size==(off_t)(sizeof(USB_TEST_PAYLOAD)-1U),
			"the file on the mounted media has the size it was given");
		check(status.st_uid==(uid_t)USB_TEST_OWNER,
			"the file on the mounted media belongs to the one it was mounted for");
	}else check(false,"the file on the mounted media is there to be looked at");
	check(other_uid_cannot_read(USB_TEST_FILE),
		"a different local account cannot read the mounted media");
}

/* The media is unmounted again, and it is gone from the mount table. */
static void test_unmount(void){
	struct toolbox_mount_info mount;
	if(storaged_default_ops.unmount(USB_TEST_MOUNT_POINT,0)<0){
		check(false,"the removable disk is unmounted");
		return;
	}
	check(true,"the removable disk is unmounted");
	check(!find_mount(USB_TEST_MOUNT_POINT,&mount),
		"the mount table no longer holds the mount");
}

/* ------------------------------------------------------------------ */
/* The service itself, with the real kernel behind it.                */
/* ------------------------------------------------------------------ */

static volatile sig_atomic_t service_stopping;

static void service_stop(int signal_number){
	(void)signal_number;
	service_stopping=1;
}

/* The read end of the pipe the service says it is on the bus with. */
static int service_ready_fd=-1;

/*
 * The service, in a child of its own: it answers on the bus, and the
 * kernel is asked for real mounts. The child says when it is there, so
 * that the test does not ask a service that has not come up yet: a
 * method that is not there is answered with ENOENT, and that would say
 * nothing of the service at all.
 */
static pid_t start_service(void){
	pid_t pid;
	int ready[2];
	if(pipe(ready)<0)return -1;
	if((pid=fork())<0){
		close(ready[0]);
		close(ready[1]);
		return -1;
	}
	if(pid==0){
		char here='r';
		storaged state;
		struct sigaction action={0};
		action.sa_handler=service_stop;
		sigaction(SIGTERM,&action,NULL);
		close(ready[0]);
		if(storaged_open(&state,USB_TEST_BUS_PATH,&storaged_default_ops)){
			/*
			 * The reason is written to the console: the test
			 * cannot see it, and a service that does not come
			 * up must say why.
			 */
			fprintf(
				stderr,"storaged: the service does not come up: %s\n",
				strerror(errno)
			);
			_exit(3);
		}
		/* The service is on the bus now, and the test may ask. */
		(void)write(ready[1],&here,1);
		while(!service_stopping)if(storaged_step(&state,100)<0)break;
		storaged_close(&state);
		_exit(0);
	}
	close(ready[1]);
	service_ready_fd=ready[0];
	return pid;
}

/* Whether the service is on the bus, and may be asked for things. */
static bool wait_for_service(void){
	struct pollfd ready;
	char here=0;
	ssize_t length;
	if(service_ready_fd<0)return false;
	ready=(struct pollfd){.fd=service_ready_fd,.events=POLLIN};
	if(poll(&ready,1,USB_TEST_WAIT_SERVICE_MS)<1)return false;
	length=read(service_ready_fd,&here,1);
	close(service_ready_fd);
	service_ready_fd=-1;
	return length==1&&here=='r';
}

static void stop_service(pid_t pid){
	int status;
	if(pid<=0)return;
	(void)kill(pid,SIGTERM);
	(void)waitpid(pid,&status,0);
}

/* One call to the service, and the status it answered with. */
static int service_call(
	int bus,const char*name,const char*const*keys,const char*const*values,
	size_t count,int*status
){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_write_map_begin(&writer)<0){
		ipcbus_writer_fini(&writer);
		return -1;
	}
	for(size_t index=0;index<count;index++){
		ipcbus_write_key(&writer,keys[index]);
		ipcbus_write_string(&writer,values[index]);
	}
	ipcbus_write_map_end(&writer);
	reply.timeout_ms=USB_TEST_WAIT_CALL_MS;
	result=ipcbus_call_method_writer(bus,USB_TEST_BUS_PATH,name,&writer,&reply);
	ipcbus_writer_fini(&writer);
	if(result<0)return result;
	*status=reply.status;
	ipcbus_result_release(bus,&reply);
	return 0;
}

/*
 * The media is mounted by the handler that answers on the bus, and the
 * kernel is asked for a real mount: the media is claimed by the kernel,
 * and what is on it belongs to the one the mount was made for.
 */
static void test_service_mount(int bus,const storaged_volume*volume){
	int status=0;
	const char*keys[]={"device"};
	const char*values[]={volume->device};
	char target[STORAGED_PATH_MAX];
	char path[STORAGED_PATH_MAX+64];
	struct toolbox_mount_info mount;
	struct stat info;
	if(storaged_mount_point(volume,target,sizeof(target))<0){
		check(false,"the service names a mount point for the media");
		return;
	}
	if(service_call(bus,"Mount",keys,values,1,&status)<0){
		printf("storaged: the service did not answer the mount (errno %d)\n",errno);
		check(false,"the service mounts the removable media when it is asked for");
		return;
	}
	if(status){
		printf("storaged: the service refused the mount with status %d\n",status);
		check(false,"the service mounts the removable media when it is asked for");
		return;
	}
	if(!find_mount(target,&mount)){
		/*
		 * The service names the mount point itself: the device says
		 * where the mount is, when the name the media carries is not
		 * the one the test read.
		 */
		if(!find_mount_of(volume->device,&mount)){
			check(false,"the mount table holds the mount the service made");
			return;
		}
		printf(
			"storaged: the service mounted on %s, the media is called %s\n",
			mount.target,target
		);
		strlcpy(target,mount.target,sizeof(target));
	}
	check(mount.flags&(unsigned long)MS_NOSUID,
		"the mount the service made has nosuid");
	check(mount.flags&(unsigned long)MS_NODEV,
		"the mount the service made has nodev");
	check(mount.flags&(unsigned long)MS_NOEXEC,
		"the mount the service made has noexec");
	/* A writable descriptor is allowed, but writes through the claim are not. */
	{
		char sector[512]={0};
		int fd=open(volume->device,O_RDWR|O_CLOEXEC);
		if(fd<0)check(false,"a claimed volume permits a writable descriptor");
		else{
			ssize_t written=write(fd,sector,sizeof(sector));
			check(written<0&&errno==EBUSY,
				"a raw write overlapping a mounted range is rejected");
			close(fd);
		}
	}
	/* What is on the media is not everybody's to write. */
	if(stat(target,&info)==0)
		check((info.st_mode&07777)==0700,
			"the directory on the media is not everybody's to write");
	else check(false,"the directory on the media is there to be looked at");
	snprintf(path,sizeof(path),"%s/service-file",target);
	{
		int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
		if(fd<0){
			check(false,"a file is written to the media the service mounted");
			return;
		}
		close(fd);
	}
	if(stat(path,&info)==0){
		check((info.st_mode&07777)==0600,
			"the file on the media is not everybody's to write");
		check(info.st_gid==getgid(),
			"the file on the media belongs to the group the mount named");
	}else check(false,"the file on the media is there to be looked at");
	/* The service takes it down again, and the directory goes with it. */
	if(service_call(bus,"Unmount",keys,values,1,&status)<0){
		check(false,"the service unmounts the removable media when it is asked for");
		return;
	}
	check(status==0,"the service unmounts the removable media when it is asked for");
	check(!find_mount(target,&mount),"the mount table no longer holds the mount");
	check(stat(target,&info)<0,"the directory the service made is taken away");
}

/* A digest of everything on the device. */
static bool device_digest(const char*device,uint64_t*digest){
	static unsigned char buffer[65536];
	uint64_t hash=14695981039346656037ULL;
	ssize_t length;
	size_t total=0;
	int fd=open(device,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	while((length=read(fd,buffer,sizeof(buffer)))>0){
		for(ssize_t i=0;i<length;i++)hash=(hash^buffer[i])*1099511628211ULL;
		/* The device is read slowly: the runner is told it goes on. */
		total+=(size_t)length;
		if(!(total&0x7fffff))printf("storaged: read %zu MiB of the device\n",total>>20);
	}
	close(fd);
	*digest=hash;
	return length==0;
}

/*
 * The dirty state of a FAT32 volume: the bit of FAT entry 1 is clear, in
 * every copy of the table, when the volume was not unmounted.
 */
static bool set_dirty(const char*device,bool dirty){
	unsigned char boot[512],entry[4];
	uint32_t reserved,fats,sectors;
	bool ok=false;
	int fd=open(device,O_RDWR|O_CLOEXEC);
	if(fd<0)return false;
	if(pread(fd,boot,sizeof(boot),0)!=(ssize_t)sizeof(boot))goto out;
	reserved=(uint32_t)boot[14]|(uint32_t)boot[15]<<8;
	fats=boot[16];
	sectors=(uint32_t)boot[36]|(uint32_t)boot[37]<<8|
		(uint32_t)boot[38]<<16|(uint32_t)boot[39]<<24;
	if(!fats||!sectors)goto out;
	for(uint32_t copy=0;copy<fats;copy++){
		off_t offset=(off_t)(reserved+copy*sectors)*512+4;
		if(pread(fd,entry,sizeof(entry),offset)!=(ssize_t)sizeof(entry))goto out;
		if(dirty)entry[3]&=(unsigned char)~0x08U;
		else entry[3]|=0x08U;
		if(pwrite(fd,entry,sizeof(entry),offset)!=(ssize_t)sizeof(entry))goto out;
	}
	ok=fsync(fd)==0;
out:
	close(fd);
	return ok;
}

/*
 * A dirty volume that nobody asked to write is mounted read-only, and not
 * one byte of it changes: it is not repaired.
 */
static void test_service_dirty(int bus,const storaged_volume*volume){
	int status=0;
	const char*keys[]={"device"};
	const char*values[]={volume->device};
	uint64_t before=0,after=0;
	struct toolbox_mount_info mount;
	if(!set_dirty(volume->device,true)||!device_digest(volume->device,&before)){
		check(false,"the media is left dirty");
		return;
	}
	if(service_call(bus,"Mount",keys,values,1,&status)<0||status){
		printf("storaged: mounting dirty media answered status %d\n",status);
		check(false,"dirty media is mounted");
		goto out;
	}
	check(find_mount_of(volume->device,&mount)&&(mount.flags&(unsigned long)MS_RDONLY),
		"dirty media is mounted read-only");
	check(service_call(bus,"Unmount",keys,values,1,&status)==0&&!status,
		"the dirty media is unmounted");
	check(device_digest(volume->device,&after)&&after==before,
		"mounting dirty media leaves every byte of it alone");
out:
	check(set_dirty(volume->device,false),"the media is marked clean again");
}

/*
 * A volume that is mounted outside the service is in use: the service
 * believes the mount table, and it neither mounts it again nor writes
 * to it.
 */
static void test_service_busy(int bus,const storaged_volume*volume){
	int status=0;
	const char*device_keys[]={"device"};
	const char*device_values[]={volume->device};
	const char*format_keys[]={"device","filesystem"};
	const char*format_values[]={volume->device,"vfat"};
	char target[STORAGED_PATH_MAX];
	struct stat info;
	if(storaged_mount_point(volume,target,sizeof(target))<0){
		check(false,"the service names a mount point for the media");
		return;
	}
	if(mkdir(USB_TEST_EXTERNAL,0755)<0&&errno!=EEXIST){
		check(false,"the mount point outside the service is there");
		return;
	}
	/* The media is mounted by another program, outside the service. */
	if(mount(
		volume->device,USB_TEST_EXTERNAL,"vfat",
		(unsigned long)(MS_NOSUID|MS_NODEV|MS_NOEXEC),"uid=0,gid=0"
	)<0){
		check(false,"the media is mounted outside the service");
		return;
	}
	/*
	 * The mount table is what says the media is in use, and the
	 * service reads it: the device is named by its path, and the table
	 * names it the same way.
	 */
	check(storaged_device_mounted(volume->device),
		"the service sees that the media is mounted");
	if(service_call(bus,"Mount",device_keys,device_values,1,&status)<0){
		check(false,"the service is asked to mount the media that is in use");
		goto out;
	}
	check(status==-EBUSY,
		"a volume that is mounted is not mounted again by the service");
	check(stat(target,&info)<0,
		"the service makes no mount point for a volume it refuses to mount");
	status=0;
	if(service_call(bus,"Format",format_keys,format_values,2,&status)<0){
		check(false,"the service is asked to format the media that is in use");
		goto out;
	}
	check(status==-EBUSY,
		"a volume that is mounted is not formatted by the service");
out:
	(void)umount2(USB_TEST_EXTERNAL,0);
	(void)rmdir(USB_TEST_EXTERNAL);
}

int main(int argc,char**argv){
	static storaged_volume volume;
	pid_t service;
	int bus;
	(void)argc;(void)argv;
	if((bus=ipcbus_create())<0){
		check(false,"the test can reach the bus");
		printf("storaged usb test: %u failure(s)\n",failures);
		return 1;
	}
	test_device_present(bus);
	volume=format_device(bus);
	if(volume.device[0]){
		test_mount(&volume);
		test_unmount();
	}
	/* The service on the bus, with the real kernel behind it. */
	service=start_service();
	if(service<=0)check(false,"the service starts on the bus");
	else if(!wait_for_service())check(false,"the service comes up on the bus");
	else if(volume.device[0]){
		test_service_mount(bus,&volume);
		test_service_dirty(bus,&volume);
		test_service_busy(bus,&volume);
	}
	if(service>0)stop_service(service);
	ipcbus_destroy(bus);
	if(failures){
		printf("storaged usb test: %u failure(s)\n",failures);
		return 1;
	}
	puts("storaged usb test: all checks passed");
	return 0;
}
