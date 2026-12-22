/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * storaged on the bus. It lists the volumes the kernel publishes, mounts
 * and unmounts them, and formats a device when it is asked to. The generic
 * in-tree busctl client can call the service as a seat process; mount-manager
 * keeps its separate broker for arbitrary mounts and RAM disks.
 */

#include"storaged-private.h"
#include"../toolbox/mount_table.h"
#include<aux-log.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/posix_acl.h>
#include<linux/posix_acl_xattr.h>
#include<poll.h>
#include<signal.h>
#include<stdarg.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>

#define STORAGED_ERROR "org.auxiliaryos.storage.Error."
#define STORAGED_TAG "storaged"
#define STORAGED_EVENTS "Events"
#define STORAGED_VOLUMES "Volumes"

static uint64_t storaged_now_ms(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0||time.tv_sec<0)return 0;
	return (uint64_t)time.tv_sec*1000U+(uint64_t)time.tv_nsec/1000000U;
}

static int storaged_default_mount(
	const char*source,const char*target,const char*type,
	unsigned long flags,const char*data
){
	return mount(source,target,type,flags,data);
}

static int storaged_default_unmount(const char*target,unsigned long flags){
	/* The target is one the service made itself: it is never followed. */
	return umount2(target,(int)flags|(int)UMOUNT_NOFOLLOW);
}

static int storaged_default_format(
	const storaged_volume*volume,const char*type,const char*label
){
	int fd;
	off_t size;
	int result;
	(void)type;
	if((fd=open(volume->device,O_RDWR|O_CLOEXEC))<0)return -1;
	size=lseek(fd,0,SEEK_END);
	if(size<=0){
		close(fd);
		errno=EINVAL;
		return -1;
	}
	result=storaged_format_fat(fd,(uint64_t)size,label);
	if(close(fd)<0&&result==0)result=-1;
	return result;
}

const storaged_ops storaged_default_ops={
	.scan=storaged_scan,
	.mount=storaged_default_mount,
	.unmount=storaged_default_unmount,
	.format=storaged_default_format,
	.is_mounted=storaged_device_mounted,
};

static int32_t storaged_reply_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EIO;
	switch(error){
		case ENOENT:name=STORAGED_ERROR "NotFound";break;
		case EINVAL:name=STORAGED_ERROR "InvalidArguments";break;
		case EACCES:
		case EPERM:name=STORAGED_ERROR "AccessDenied";break;
		case EBUSY:name=STORAGED_ERROR "Busy";break;
		case ENOTSUP:name=STORAGED_ERROR "NotSupported";break;
		default:name=STORAGED_ERROR "Failed";break;
	}
	(void)ipcbus_reply_error(call,-error,name,strerror(error));
	return -error;
}

/*
 * What happened to a volume, on the channel the front end listens to.
 * A device that comes or goes is told apart from one that is mounted.
 */
static void storaged_send_event(
	storaged*state,const char*action,const storaged_volume*volume,const char*path
){
	ipcbus_writer writer;
	if(!state||state->events<0)return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"action");
	ipcbus_write_string(&writer,action);
	ipcbus_write_key(&writer,"device");
	if(volume&&volume->device[0])ipcbus_write_string(&writer,volume->device);
	else ipcbus_write_null(&writer);
	ipcbus_write_key(&writer,"name");
	if(volume&&volume->name[0])ipcbus_write_string(&writer,volume->name);
	else ipcbus_write_null(&writer);
	ipcbus_write_key(&writer,"removable");
	ipcbus_write_bool(&writer,volume?volume->removable:false);
	ipcbus_write_key(&writer,"path");
	if(path&&path[0])ipcbus_write_string(&writer,path);
	else ipcbus_write_null(&writer);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_send_channel_writer(state->events,&writer);
	ipcbus_writer_fini(&writer);
}

void storaged_write_volumes(ipcbus_writer*writer,const storaged_volumes*volumes){
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<volumes->count;index++){
		const storaged_volume*volume=&volumes->entries[index];
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"device");
		ipcbus_write_string(writer,volume->device);
		ipcbus_write_key(writer,"name");
		ipcbus_write_string(writer,volume->name);
		ipcbus_write_key(writer,"label");
		if(volume->label[0])ipcbus_write_string(writer,volume->label);
		else ipcbus_write_null(writer);
		ipcbus_write_key(writer,"parent");
		if(volume->parent[0])ipcbus_write_string(writer,volume->parent);
		else ipcbus_write_null(writer);
		ipcbus_write_key(writer,"filesystem");
		if(volume->filesystem[0])ipcbus_write_string(writer,volume->filesystem);
		else ipcbus_write_null(writer);
		ipcbus_write_key(writer,"mount_point");
		if(volume->mount_point[0])ipcbus_write_string(writer,volume->mount_point);
		else ipcbus_write_null(writer);
		ipcbus_write_key(writer,"size");
		ipcbus_write_int(writer,(int64_t)volume->size);
		ipcbus_write_key(writer,"removable");
		ipcbus_write_bool(writer,volume->removable);
		ipcbus_write_key(writer,"read_only");
		ipcbus_write_bool(writer,volume->read_only);
		ipcbus_write_key(writer,"mounted");
		ipcbus_write_bool(writer,volume->mounted);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
}

/* The volumes the service knows, published for the front end to watch. */
static void storaged_publish_volumes(storaged*state){
	ipcbus_writer writer;
	int result;
	if(state->volumes<0)return;
	ipcbus_writer_init(&writer,NULL,0);
	storaged_write_volumes(&writer,&state->list);
	result=ipcbus_property_set_writer(state->volumes,&writer);
	ipcbus_writer_fini(&writer);
	if(result<0)
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"cannot publish volumes: %s",strerror(errno));
}

/* The list of volumes, the same shape the property holds. */
static int32_t storaged_on_list(int bus,ipcbus_call*call,const ipcbus_message*msg,void*userdata){
	storaged*state=userdata;
	ipcbus_writer writer;
	int32_t result;
	(void)bus;
	(void)msg;
	ipcbus_writer_init(&writer,NULL,0);
	storaged_write_volumes(&writer,&state->list);
	result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

/* What a request says, as a string; NULL when it does not say it. */
static const char*storaged_request_string(
	const ipcbus_message*msg,const char*key
){
	const char*text;
	if(!msg)return NULL;
	text=ipcbus_view_string(ipcbus_view_get(msg->value,key),NULL);
	return text&&text[0]?text:NULL;
}

/* ------------------------------------------------------------------ */
/* The mounts the service made, and may undo.                          */
/* ------------------------------------------------------------------ */

static storaged_mount*storaged_mount_find(storaged*state,const char*device){
	if(!state||!device)return NULL;
	for(size_t index=0;index<state->mount_count;index++)
		if(!strcmp(state->mounts[index].device,device))return &state->mounts[index];
	return NULL;
}

static storaged_mount*storaged_mount_find_target(storaged*state,const char*target){
	if(!state||!target)return NULL;
	for(size_t index=0;index<state->mount_count;index++)
		if(!strcmp(state->mounts[index].target,target))return &state->mounts[index];
	return NULL;
}

static int storaged_mount_record(storaged*state,const char*device,const char*target,
		uid_t uid,gid_t gid){
	storaged_mount*mounts;
	size_t capacity;
	if(!state||!device||!target){errno=EINVAL;return -1;}
	if(state->mount_count>=state->mount_capacity){
		capacity=state->mount_capacity?state->mount_capacity*2U:8U;
		if(capacity>STORAGED_MOUNTS_MAX)capacity=STORAGED_MOUNTS_MAX;
		if(capacity<=state->mount_count){errno=ENOSPC;return -1;}
		if(!(mounts=realloc(state->mounts,capacity*sizeof(*mounts))))return -1;
		state->mounts=mounts;
		state->mount_capacity=capacity;
	}
	strlcpy(state->mounts[state->mount_count].device,device,
		sizeof(state->mounts[state->mount_count].device));
	strlcpy(state->mounts[state->mount_count].target,target,
		sizeof(state->mounts[state->mount_count].target));
	state->mounts[state->mount_count].uid=uid;
	state->mounts[state->mount_count].gid=gid;
	state->mount_count++;
	return 0;
}

static void storaged_mount_forget(storaged*state,const storaged_mount*mount){
	size_t index;
	if(!state||!mount)return;
	for(index=0;index<state->mount_count;index++){
		if(&state->mounts[index]!=mount)continue;
		memmove(&state->mounts[index],&state->mounts[index+1],
			(state->mount_count-index-1U)*sizeof(state->mounts[0]));
		state->mount_count--;
		return;
	}
}

/*
 * Whether a volume is in use: it is mounted itself, or one of the
 * partitions of the disk is. A whole disk whose partition is mounted is
 * in use as well: writing to it would take the partition table away.
 */
static bool storaged_volume_in_use(
	storaged*state,const storaged_volume*volume
){
	if(!state||!volume)return true;
	if(state->ops->is_mounted(volume->device))return true;
	for(size_t index=0;index<state->list.count;index++){
		const storaged_volume*other=&state->list.entries[index];
		if(!other->parent[0])continue;
		if(strcmp(other->parent,volume->device))continue;
		if(state->ops->is_mounted(other->device))return true;
	}
	return false;
}

/* ------------------------------------------------------------------ */
/* Where a volume is mounted.                                          */
/* ------------------------------------------------------------------ */

/*
 * The filesystem a volume holds: what the media says it is, and not what
 * a caller names. A caller may repeat the name the media has, but it may
 * not choose another.
 */
static int storaged_volume_filesystem(
	const storaged_volume*volume,const char*asked,char*out,size_t size
){
	if(!volume->filesystem[0]){
		if(storaged_probe_filesystem(volume->device,out,size,NULL,0)<0)return -1;
	}else strlcpy(out,volume->filesystem,size);
	if(!out[0]){errno=ENODATA;return -1;}
	if(asked&&!storaged_filesystem_same(asked,out)){
		errno=EINVAL;
		return -1;
	}
	return 0;
}

/*
 * The directory the volume is mounted in: the service names it after the
 * label the media carries, and two volumes that share a label do not
 * share a directory.
 */
static int storaged_volume_target(
	storaged*state,const storaged_volume*volume,char*out,size_t size
){
	char name[STORAGED_LABEL_MAX];
	char base[STORAGED_LABEL_MAX];
	int used;
	if(storaged_mount_point(volume,out,size)<0)return -1;
	if(!storaged_target_valid(out)){errno=EPERM;return -1;}
	/* The name is the service's own: a caller does not choose it. */
	if(!storaged_mount_find_target(state,out))return 0;
	/*
	 * Another volume with the same label gets a name of its own: the
	 * label and the name of the device behind it, and a number if even
	 * that is taken. Two volumes never share a mount point.
	 */
	{
		const char*tail=strrchr(out,'/');
		tail=tail?tail+1:out;
		if(storaged_label_name(volume->name,name,sizeof(name))<0)return -1;
		used=snprintf(base,sizeof(base),"%s-%s",tail,name);
		if(used<0||(size_t)used>=sizeof(base)){errno=ENAMETOOLONG;return -1;}
	}
	for(unsigned int number=2;number<1000U;number++){
		used=snprintf(out,size,"%s/%s",STORAGED_MEDIA_ROOT,base);
		if(used<0||(size_t)used>=size){errno=ENAMETOOLONG;return -1;}
		if(!storaged_mount_find_target(state,out))return 0;
		used=snprintf(out,size,"%s/%s-%u",STORAGED_MEDIA_ROOT,base,number);
		if(used<0||(size_t)used>=size){errno=ENAMETOOLONG;return -1;}
		if(!storaged_mount_find_target(state,out))return 0;
	}
	errno=ENOSPC;
	return -1;
}

/* The mount point is the service's own, and it is taken away again. */
static void storaged_drop_target(const char*target){
	if(!target||!target[0])return;
	/* The directory is empty once the volume is gone: it is removed. */
	(void)rmdir(target);
}

/* ------------------------------------------------------------------ */
/* What the service does.                                              */
/* ------------------------------------------------------------------ */

static int32_t storaged_on_mount(int bus,ipcbus_call*call,const ipcbus_message*msg,void*userdata){
	storaged*state=userdata;
	const char*device=storaged_request_string(msg,"device");
	const char*asked=storaged_request_string(msg,"path");
	const char*options=storaged_request_string(msg,"options");
	const char*asked_fs=storaged_request_string(msg,"filesystem");
	char target[STORAGED_PATH_MAX],type[STORAGED_FILESYSTEM_MAX];
	char data[STORAGED_OPTIONS_MAX];
	unsigned long flags=0;
	storaged_volume*volume;
	size_t length;
	bool asked_write,default_write=false;
	int error,result;
	(void)bus;
	if(!device)return storaged_reply_error(call,EINVAL);
	/*
	 * The mount point is the service's to name: a caller that asks for
	 * one is refused, so that no request can name a place of its own.
	 */
	if(asked)return storaged_reply_error(call,EINVAL);
	if(!(volume=storaged_volumes_find(&state->list,device)))
		return storaged_reply_error(call,ENOENT);
	/*
	 * Only media that can be taken away is mounted. A fixed disk is the
	 * system's own: it holds what the system runs on, and it is not the
	 * caller's to mount.
	 */
	if(!volume->removable)return storaged_reply_error(call,EPERM);
	/* A volume that is mounted, or claimed by one that is, is not twice. */
	if(storaged_mount_find(state,volume->device))return storaged_reply_error(call,EBUSY);
	if(state->ops->is_mounted(volume->device))return storaged_reply_error(call,EBUSY);
	/* The filesystem is the one the media holds. */
	if(storaged_volume_filesystem(volume,asked_fs,type,sizeof(type))<0)
		return storaged_reply_error(call,errno);
	if(!storaged_filesystem_allowed(type))return storaged_reply_error(call,ENOTSUP);
	if(storaged_parse_mount_options(&flags,data,sizeof(data),options,&asked_write)<0)
		return storaged_reply_error(call,errno);
	/*
	 * The files on the media belong to the one who asked for the mount:
	 * the service says so, and the caller cannot name another owner.
	 */
	if(storaged_owner_options(msg->uid,msg->gid,data,sizeof(data))<0)
		return storaged_reply_error(call,errno);
	/*
	 * What is on the media is the one who asked for the mount and not
	 * everybody: the service says which bits are taken away.
	 */
	if(storaged_mode_options(data,sizeof(data))<0)
		return storaged_reply_error(call,errno);
	if(volume->read_only)flags|=(unsigned long)MS_RDONLY;
	/*
	 * Removable media that is not read-only is mounted to be written
	 * unless the caller says ro. The kernel wants that said. Nobody asked
	 * for a repair, so media that needs one is not written.
	 */
	length=strlen(data);
	if(!asked_write&&!(flags&(unsigned long)MS_RDONLY)){
		if(length+sizeof(",rw,norecovery")>sizeof(data))
			return storaged_reply_error(call,ENAMETOOLONG);
		strlcat(data,",rw,norecovery",sizeof(data));
		default_write=true;
	}
	if(storaged_volume_target(state,volume,target,sizeof(target))<0)
		return storaged_reply_error(call,errno);
	if(storaged_make_target(STORAGED_MEDIA_ROOT,target)<0)
		return storaged_reply_error(call,errno);
	result=state->ops->mount(
		volume->device,target,type,flags,data[0]?data:NULL
	);
	/*
	 * Media the kernel will not write, a dirty or a cut short one for
	 * example, is still read, unless the caller asked to write it.
	 */
	if(result<0&&default_write&&(errno==EROFS||errno==EUCLEAN||errno==EIO)){
		data[length]=0;
		aux_log(AUX_LOG_DEBUG,STORAGED_TAG,
			"%s cannot be written, mounting it read-only",volume->device);
		result=state->ops->mount(
			volume->device,target,type,flags|(unsigned long)MS_RDONLY,data
		);
	}
	if(result<0){
		/* The volume is not mounted: the directory goes away with it. */
		error=errno;
		storaged_drop_target(target);
		return storaged_reply_error(call,error);
	}
	if(storaged_mount_record(state,volume->device,target,msg->uid,msg->gid)<0){
		/*
		 * The volume is mounted, but the service does not know of it:
		 * a mount that cannot be remembered is a mount that cannot
		 * be undone, so it is taken down again and the directory the
		 * service made goes with it.
		 */
		error=errno;
		if(state->ops->unmount(target,0)<0&&
			state->ops->unmount(target,(unsigned long)MNT_DETACH)<0)
			aux_log(AUX_LOG_WARN,STORAGED_TAG,
				"cannot unmount %s: %s",target,strerror(errno));
		storaged_drop_target(target);
		return storaged_reply_error(call,error);
	}
	aux_log(AUX_LOG_INFO,STORAGED_TAG,"mounted %s on %s",volume->device,target);
	/*
	 * The event is sent before the list is read again: the refresh
	 * replaces the list, and the volume it holds would be gone then.
	 */
	storaged_send_event(state,"mounted",volume,target);
	if(storaged_refresh(state)<0)
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"cannot refresh: %s",strerror(errno));
	storaged_publish_volumes(state);
	return 0;
}

static int32_t storaged_on_unmount(int bus,ipcbus_call*call,const ipcbus_message*msg,void*userdata){
	storaged*state=userdata;
	const char*asked=storaged_request_string(msg,"path");
	const char*device=storaged_request_string(msg,"device");
	storaged_mount*mount=NULL;
	storaged_volume*volume=NULL;
	char target[STORAGED_PATH_MAX];
	(void)bus;
	/*
	 * Only what this service mounted may be unmounted by it: a target
	 * it does not know is not the caller's to take down either.
	 */
	if(asked){
		if(!storaged_target_valid(asked))return storaged_reply_error(call,EPERM);
		if(!(mount=storaged_mount_find_target(state,asked)))
			return storaged_reply_error(call,EPERM);
	}else if(device){
		if(!(mount=storaged_mount_find(state,device)))
			return storaged_reply_error(call,ENOENT);
	}else return storaged_reply_error(call,EINVAL);
	if(msg->uid&&(mount->uid!=msg->uid||mount->gid!=msg->gid))
		return storaged_reply_error(call,EPERM);
	strlcpy(target,mount->target,sizeof(target));
	volume=storaged_volumes_find(&state->list,mount->device);
	if(state->ops->unmount(target,0)<0)return storaged_reply_error(call,errno);
	storaged_mount_forget(state,mount);
	/* The directory the service made is taken away with the volume. */
	storaged_drop_target(target);
	aux_log(AUX_LOG_INFO,STORAGED_TAG,"unmounted %s",target);
	/* The event goes before the refresh, for the reason given above. */
	storaged_send_event(state,"unmounted",volume,target);
	if(storaged_refresh(state)<0)
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"cannot refresh: %s",strerror(errno));
	storaged_publish_volumes(state);
	return 0;
}

static int32_t storaged_on_format(int bus,ipcbus_call*call,const ipcbus_message*msg,void*userdata){
	storaged*state=userdata;
	const char*device=storaged_request_string(msg,"device");
	const char*asked=storaged_request_string(msg,"filesystem");
	const char*label=storaged_request_string(msg,"label");
	char type[STORAGED_FILESYSTEM_MAX];
	storaged_volume*volume;
	(void)bus;
	if(!device)return storaged_reply_error(call,EINVAL);
	/* Formatting destroys the device; only root may ask for it. */
	if(!storaged_format_allowed(msg->uid))return storaged_reply_error(call,EPERM);
	if(!(volume=storaged_volumes_find(&state->list,device)))
		return storaged_reply_error(call,ENOENT);
	/*
	 * Only media that can be taken away is written to. A fixed disk is
	 * the system's own, and writing to it would end the system.
	 */
	if(!volume->removable)return storaged_reply_error(call,EPERM);
	if(!asked)return storaged_reply_error(call,EINVAL);
	if(!storaged_format_filesystem_allowed(asked))return storaged_reply_error(call,ENOTSUP);
	strlcpy(type,asked,sizeof(type));
	/*
	 * A device that is mounted, or a disk whose partition is mounted, is
	 * not written to: the format would take away what is in use.
	 */
	if(storaged_volume_in_use(state,volume))return storaged_reply_error(call,EBUSY);
	if(volume->read_only)return storaged_reply_error(call,EPERM);
	if(state->ops->format(volume,type,label)<0)return storaged_reply_error(call,errno);
	aux_log(AUX_LOG_NOTICE,STORAGED_TAG,"formatted %s as %s",volume->device,type);
	if(storaged_refresh(state)<0)
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"cannot refresh: %s",strerror(errno));
	return 0;
}

/* The kernel's device changes: a block device came or went. */
static void storaged_on_uevent(int bus,int sub,const ipcbus_message*msg,void*userdata){
	storaged*state=userdata;
	const char*action,*subsystem;
	(void)bus;
	(void)sub;
	action=storaged_request_string(msg,"ACTION");
	subsystem=storaged_request_string(msg,"SUBSYSTEM");
	if(!action||!subsystem)return;
	if(strcmp(subsystem,"block"))return;
	if(strcmp(action,"add")&&strcmp(action,"remove"))return;
	state->dirty=true;
	state->retry_due=0;
}

/*
 * The media is gone: what was mounted on it is unmounted, lazily, and the
 * directory the service made for it is taken away with it.
 */
static void storaged_forget_device(storaged*state,const char*device){
	storaged_mount*mount;
	char target[STORAGED_PATH_MAX];
	if(!state||!device)return;
	if(!(mount=storaged_mount_find(state,device)))return;
	strlcpy(target,mount->target,sizeof(target));
	/* The media is gone: the mount is let go of, not waited for. */
	if(state->ops->unmount(target,(unsigned long)MNT_DETACH)<0){
		/*
		 * The mount is still there: the record stays, so that the
		 * mount can be taken down again later, and the directory the
		 * service made stays with it.
		 */
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"cannot unmount %s: %s",target,strerror(errno));
		return;
	}
	storaged_mount_forget(state,mount);
	storaged_drop_target(target);
}

/* Rebuild ownership for /media mounts left behind by a service restart. */
static void storaged_restore_mounts(storaged*state){
	if(!state)return;
	for(size_t index=0;index<state->list.count;index++){
		const storaged_volume*volume=&state->list.entries[index];
		if(!volume->mounted||!volume->mount_point[0]||
			!storaged_target_valid(volume->mount_point)||
			storaged_mount_find(state,volume->device))continue;
		if(storaged_mount_record(state,volume->device,volume->mount_point,0,0)<0)
			aux_log(AUX_LOG_WARN,STORAGED_TAG,
				"cannot restore mount record for %s: %s",
				volume->device,strerror(errno));
	}
}

int storaged_refresh(storaged*state){
	storaged_volumes volumes={0};
	storaged_volumes previous;
	if(!state){errno=EINVAL;return -1;}
	if(state->ops->scan(state->bus,&volumes)<0){
		uint64_t now=storaged_now_ms();
		state->dirty=false;
		if(!state->retry_delay_ms)state->retry_delay_ms=100;
		else if(state->retry_delay_ms<30000)state->retry_delay_ms*=2;
		if(state->retry_delay_ms>30000)state->retry_delay_ms=30000;
		state->retry_due=now+state->retry_delay_ms;
		return -1;
	}
	/*
	 * The list the service holds is kept aside while the new one is
	 * put in its place: a device that came and one that went are told
	 * apart with the two of them, and the volume that is gone is still
	 * to be described.
	 */
	previous=state->list;
	state->list=volumes;
	state->generation++;
	state->dirty=false;
	state->retry_due=0;
	state->retry_delay_ms=100;
	storaged_restore_mounts(state);
	/*
	 * The list is replaced before the front end is told: a front end
	 * that hears that a device came and asks for it right away must
	 * find it in the list that is published.
	 */
	for(size_t index=0;index<state->list.count;index++){
		const storaged_volume*volume=&state->list.entries[index];
		if(storaged_volumes_find(&previous,volume->device))continue;
		storaged_send_event(state,"added",volume,NULL);
	}
	for(size_t index=0;index<previous.count;index++){
		const storaged_volume*volume=&previous.entries[index];
		if(storaged_volumes_find(&state->list,volume->device))continue;
		/* The media is gone: what was mounted on it goes with it. */
		storaged_forget_device(state,volume->device);
		storaged_send_event(state,"removed",volume,NULL);
	}
	storaged_volumes_clear(&previous);
	storaged_publish_volumes(state);
	return 0;
}

/*
 * The property the front end watches: it starts out empty and is written
 * again whenever the volumes change.
 */
static int storaged_create_volumes(int bus,const char*path){
	ipcbus_writer writer;
	int handle;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	ipcbus_write_array_end(&writer);
	handle=ipcbus_create_property_writer(
		bus,path,STORAGED_VOLUMES,IPCBUS_PROP_READONLY,&writer,NULL,NULL
	);
	ipcbus_writer_fini(&writer);
	return handle;
}

/*
 * Who may mount and unmount: the account the service runs as, and the
 * members of the group of the accounts that manage the volumes, which is
 * where the account of whoever sits at the seat belongs. Root may always.
 * The list of the volumes is what everyone may read.
 *
 * When the group cannot be found the list is kept to what the service
 * itself owns, so that nobody is let in by mistake.
 */
static int storaged_chmod_caller(int handle){
	struct posix_acl_xattr_entry entries[5];
	struct posix_acl_xattr_header header={.a_version=POSIX_ACL_XATTR_VERSION};
	uint8_t buffer[256];
	size_t count=0;
	gid_t gid=0;
	entries[count++]=(struct posix_acl_xattr_entry){
		ACL_USER_OBJ,ACL_READ|ACL_WRITE|ACL_EXECUTE,ACL_UNDEFINED_ID};
	entries[count++]=(struct posix_acl_xattr_entry){
		ACL_GROUP_OBJ,ACL_READ|ACL_EXECUTE,ACL_UNDEFINED_ID};
	if(storaged_group_id(STORAGED_STORAGE_GROUP,&gid)){
		entries[count++]=(struct posix_acl_xattr_entry){
			ACL_GROUP,ACL_READ|ACL_EXECUTE,(uint32_t)gid};
		entries[count++]=(struct posix_acl_xattr_entry){
			ACL_MASK,ACL_READ|ACL_EXECUTE,ACL_UNDEFINED_ID};
	}
	entries[count++]=(struct posix_acl_xattr_entry){ACL_OTHER,0,ACL_UNDEFINED_ID};
	memcpy(buffer,&header,sizeof(header));
	memcpy(buffer+sizeof(header),entries,count*sizeof(*entries));
	return ipcbus_set_acl(handle,buffer,posix_acl_xattr_size(count));
}

int storaged_open(storaged*state,const char*path,const storaged_ops*ops){
	int method;
	if(!state||(path&&path[0]!='/')){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));
	state->ops=ops?ops:&storaged_default_ops;
	state->path=path?path:STORAGED_BUS_PATH;
	state->bus=state->volumes=state->events=state->uevents=-1;
	if((state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_set_mode(state->bus,0555)<0)goto fail;
	/*
	 * The namespace of the service is the manager's to keep: only root
	 * may hand it out, and a service that runs as an account of its own
	 * is given the names by the manager that started it.
	 */
	if(!geteuid()&&ipcbus_set_policy(state->bus,state->path,0,-1)<0)goto fail;
	/*
	 * The list only reads, so everyone may ask for it; mounting and
	 * unmounting are the account of the service and the group of the
	 * accounts that manage the volumes.
	 */
	if((method=ipcbus_create_method(state->bus,state->path,"List",storaged_on_list,state))<0||
		ipcbus_chmod(method,0555)<0)goto fail;
	if((method=ipcbus_create_method(state->bus,state->path,"Mount",storaged_on_mount,state))<0||
		storaged_chmod_caller(method)<0)goto fail;
	if((method=ipcbus_create_method(
		state->bus,state->path,"Unmount",storaged_on_unmount,state
	))<0||
		storaged_chmod_caller(method)<0)goto fail;
	/* Formatting destroys a device, so only root may ask for it. */
	if((method=ipcbus_create_method(
		state->bus,state->path,"Format",storaged_on_format,state
	))<0||
		ipcbus_chmod(method,0500)<0)goto fail;
	if((state->volumes=storaged_create_volumes(state->bus,state->path))<0)goto fail;
	if(ipcbus_chmod(state->volumes,0444)<0)goto fail;
	if((state->events=ipcbus_create_channel(
		state->bus,state->path,STORAGED_EVENTS
	))<0)goto fail;
	if(ipcbus_chmod(state->events,0444)<0)goto fail;
	/* The kernel's device changes are what the volumes are made of. */
	if((state->uevents=ipcbus_subscribe(
		state->bus,STORAGED_UEVENT_PATH,STORAGED_UEVENT_NAME,storaged_on_uevent,state
	))<0)aux_log(AUX_LOG_WARN,STORAGED_TAG,"watch %s: %s",STORAGED_UEVENT_PATH,strerror(errno));
	if(storaged_refresh(state)<0){
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"cannot list volumes: %s",strerror(errno));
	}
	return 0;
fail:
	{
		int saved=errno;
		storaged_close(state);
		errno=saved;
	}
	return -1;
}

void storaged_close(storaged*state){
	if(!state)return;
	if(state->bus>=0)(void)ipcbus_destroy(state->bus);
	storaged_volumes_clear(&state->list);
	free(state->mounts);
	memset(state,0,sizeof(*state));
	state->bus=state->volumes=state->events=state->uevents=-1;
}

int storaged_step(storaged*state,int timeout_ms){
	struct pollfd ready;
	uint64_t now,due;
	int wait_ms=timeout_ms;
	if(!state||state->bus<0){errno=EINVAL;return -1;}
	ready=(struct pollfd){.fd=state->bus,.events=POLLIN};
	now=storaged_now_ms();
	due=state->retry_due;
	if(due&&due<=now)state->dirty=true;
	if(state->dirty)wait_ms=0;
	else if(due&&due>now){
		uint64_t remaining=due-now;
		if(wait_ms<0||(uint64_t)wait_ms>remaining)wait_ms=(int)remaining;
	}
	if(poll(&ready,1,wait_ms)<0)return errno==EINTR?0:-1;
	if(ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	now=storaged_now_ms();
	if(state->retry_due&&state->retry_due<=now)state->dirty=true;
	if(state->dirty&&storaged_refresh(state)<0)
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"cannot refresh: %s",strerror(errno));
	return 0;
}

int storaged_run(storaged*state,volatile sig_atomic_t*stopping){
	while(!*stopping)if(storaged_step(state,-1)<0)return -1;
	return 0;
}
