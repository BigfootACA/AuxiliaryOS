/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The block devices the kernel publishes, described the way the mount
 * manager wants to see them: what they are, whether they can be taken
 * away, and where they are mounted.
 */

#include"storaged-private.h"
#include"../toolbox/mount_table.h"
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<sys/stat.h>
#include<unistd.h>

#define STORAGED_BLOCK_PATH "/kernel/block"
#define STORAGED_BLOCK_LIST "BlockListPage"
#define STORAGED_CURSOR_MAX 256
#define STORAGED_PROBE_BYTES 512
#define STORAGED_PROBE_TIMEOUT_MS 2000

void storaged_volumes_clear(storaged_volumes*volumes){
	if(!volumes)return;
	free(volumes->entries);
	volumes->entries=NULL,volumes->count=0,volumes->capacity=0;
}

int storaged_volumes_add(storaged_volumes*volumes,const storaged_volume*volume){
	if(!volumes||!volume){errno=EINVAL;return -1;}
	if(volumes->count==volumes->capacity){
		size_t capacity=volumes->capacity?volumes->capacity*2U:8U;
		storaged_volume*entries;
		if(capacity<volumes->capacity||capacity>SIZE_MAX/sizeof(*entries)){
			errno=EOVERFLOW;
			return -1;
		}
		if(!(entries=realloc(volumes->entries,capacity*sizeof(*entries))))return -1;
		volumes->entries=entries,volumes->capacity=capacity;
	}
	volumes->entries[volumes->count++]=*volume;
	return 0;
}

storaged_volume*storaged_volumes_find(storaged_volumes*volumes,const char*device){
	if(!volumes||!device)return NULL;
	for(size_t i=0;i<volumes->count;i++)
		if(!strcmp(volumes->entries[i].device,device))return &volumes->entries[i];
	return NULL;
}

/* The kernel names a device; the device node is that name under /dev. */
static void volume_device(const char*name,char*out,size_t size){
	int used=snprintf(out,size,"/dev/%s",name?name:"");
	if(used<0||(size_t)used>=size)out[0]=0;
}

/*
 * A mounted volume is named by the device it was mounted from. The
 * mount table says the device as a path, and the caller may say it
 * either way round, so the two are told apart by their last name.
 */
static bool volume_source_matches(const char*source,const char*name){
	const char*source_base,*name_base;
	if(!source||!name)return false;
	source_base=strrchr(source,'/');
	source_base=source_base?source_base+1:source;
	name_base=strrchr(name,'/');
	name_base=name_base?name_base+1:name;
	return !strcmp(source_base,name_base);
}

static bool volume_read_string(ipcbus_view map,const char*key,char*out,size_t size){
	ipcbus_view value=ipcbus_view_get(map,key);
	size_t length=0;
	const char*text;
	if(ipcbus_view_is_null(value))return false;
	text=ipcbus_view_string(value,&length);
	if(!text||!length||length>=size)return false;
	memcpy(out,text,length+1U);
	return true;
}

static int storaged_probe_filesystem_bounded(
	const char*device,char*out,size_t size,char*label,size_t label_size
);

static int volume_from_info(ipcbus_view map,storaged_volume*volume){
	const char*name;
	int64_t number=0;
	name=ipcbus_view_string(ipcbus_view_get(map,"name"),NULL);
	memset(volume,0,sizeof(*volume));
	if(!name||!name[0]){errno=EINVAL;return -1;}
	strlcpy(volume->name,name,sizeof(volume->name));
	volume_device(name,volume->device,sizeof(volume->device));
	if(!volume->device[0]){errno=ENAMETOOLONG;return -1;}
	if(ipcbus_view_int(ipcbus_view_get(map,"size_bytes"),&number)&&number>0)
		volume->size=(uint64_t)number;
	if(!ipcbus_view_bool(ipcbus_view_get(map,"removable"),&volume->removable))
		volume->removable=false;
	if(!ipcbus_view_bool(ipcbus_view_get(map,"read_only"),&volume->read_only))
		volume->read_only=false;
	/* A partition is told apart from the disk it is on. */
	{
		int64_t partition=0;
		if(ipcbus_view_int(ipcbus_view_get(map,"partition"),&partition)&&partition>0)
			volume->partition=(int)partition;
		else
			volume->partition=0;
	}
	/* The kernel's label is the partition's; a filesystem one is found below. */
	(void)volume_read_string(map,"label",volume->label,sizeof(volume->label));
	/*
	 * The filesystem of a device is not in the kernel's description of it,
	 * so it is read from the device itself: the superblock says what it
	 * holds, and a FAT one says what it is called.
	 */
	if(volume->removable&&!storaged_device_mounted(volume->device)&&
		!volume->filesystem[0]){
		char type[STORAGED_FILESYSTEM_MAX];
		char label[STORAGED_LABEL_MAX];
		if(storaged_probe_filesystem_bounded(
			volume->device,type,sizeof(type),label,sizeof(label)
		)==0){
			strlcpy(volume->filesystem,type,sizeof(volume->filesystem));
			if(!volume->label[0])
				strlcpy(volume->label,label,sizeof(volume->label));
		}
	}
	{
		char parent[STORAGED_DEVICE_MAX];
		if(volume_read_string(map,"parent",parent,sizeof(parent))){
			const char*base=strrchr(parent,'/');
			base=base?base+1:parent;
			volume_device(base,volume->parent,sizeof(volume->parent));
		}
	}
	return 0;
}

/* What the mount table says about the devices that are mounted. */
static void volume_apply_mounts(storaged_volumes*volumes){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	if(mount_table_snapshot(&entries,&count)<0)return;
	for(size_t i=0;i<count;i++){
		const char*source=entries[i].source;
		if(!source||!source[0])continue;
		for(size_t v=0;v<volumes->count;v++){
			storaged_volume*volume=&volumes->entries[v];
			if(!volume_source_matches(source,volume->name))continue;
			volume->mounted=true;
			strlcpy(
				volume->mount_point,entries[i].target,
				sizeof(volume->mount_point)
			);
			strlcpy(
				volume->filesystem,entries[i].filesystemtype,
				sizeof(volume->filesystem)
			);
			if(entries[i].flags&(unsigned long)MS_RDONLY)volume->read_only=true;
		}
	}
	free(entries);
}

/*
 * Whether the kernel's mount table says a device is mounted right now.
 * The table is read at the moment it is asked about: what was true when
 * the volumes were listed may not be true now, and a device that is
 * mounted is one that may not be written to.
 */
bool storaged_device_mounted(const char*device){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	bool mounted=false;
	if(!device||!device[0])return false;
	if(mount_table_snapshot(&entries,&count)<0)return false;
	for(size_t index=0;index<count;index++){
		const char*source=entries[index].source;
		if(!source||!source[0])continue;
		if(!volume_source_matches(source,device))continue;
		mounted=true;
		break;
	}
	free(entries);
	return mounted;
}

/*
 * One page of the kernel's inventory of the block devices. The kernel
 * hands it out in pages that a cursor walks, and says which page comes
 * next; the entries themselves say what every device is.
 */
static int scan_page(
	int bus,storaged_volumes*volumes,const char*cursor_id,int64_t generation,
	char*next_id,size_t next_size,int64_t*next_generation,bool*more
){
	ipcbus_writer writer;
	ipcbus_result page={0};
	ipcbus_view entries,next;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(cursor_id&&cursor_id[0]){
		ipcbus_write_key(&writer,"cursor");
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,cursor_id);
		ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,generation);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_map_end(&writer);
	result=ipcbus_call_method_writer(bus,STORAGED_BLOCK_PATH,STORAGED_BLOCK_LIST,&writer,&page);
	ipcbus_writer_fini(&writer);
	if(result<0)return result;
	if(page.status<0||(page.flags&IPCBUS_MSGF_ERROR)){
		result=page.status<0?page.status:-EIO;
		ipcbus_result_release(bus,&page);
		errno=-result;
		return result;
	}
	entries=ipcbus_view_get(page.value,"entries");
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		storaged_volume volume;
		if(volume_from_info(ipcbus_view_at(entries,i),&volume)==0)
			(void)storaged_volumes_add(volumes,&volume);
	}
	next=ipcbus_view_get(page.value,"next");
	*more=!ipcbus_view_is_null(next);
	if(*more){
		const char*id=ipcbus_view_string(ipcbus_view_get(next,"id"),NULL);
		int64_t next_gen=0;
		if(!id||!id[0]||strlen(id)>=next_size||
			!ipcbus_view_int(ipcbus_view_get(next,"generation"),&next_gen)||next_gen<0){
			ipcbus_result_release(bus,&page);
			errno=EINVAL;
			return -EINVAL;
		}
		strlcpy(next_id,id,next_size);
		*next_generation=next_gen;
	}
	ipcbus_result_release(bus,&page);
	return 0;
}

/*
 * The block devices the kernel knows, as they are now. The inventory is
 * read a page at a time; a page that says the inventory changed under it
 * is read again from the beginning.
 */
int storaged_scan(int bus,storaged_volumes*volumes){
	char cursor_id[STORAGED_CURSOR_MAX]={0};
	int64_t generation=0;
	unsigned attempts=0;
	if(!volumes){errno=EINVAL;return -1;}
	storaged_volumes_clear(volumes);
	for(;;){
		char next_id[STORAGED_CURSOR_MAX]={0};
		int64_t next_generation=0;
		bool more=false;
		int result=scan_page(
			bus,volumes,cursor_id,generation,
			next_id,sizeof(next_id),&next_generation,&more
		);
		if(result==-EAGAIN){
			/* The devices changed while they were read: read them again. */
			cursor_id[0]=0;
			generation=0;
			if(++attempts>4){
				storaged_volumes_clear(volumes);
				errno=EAGAIN;
				return -1;
			}
			storaged_volumes_clear(volumes);
			continue;
		}
		if(result<0){
			storaged_volumes_clear(volumes);
			return -1;
		}
		if(!more)break;
		strlcpy(cursor_id,next_id,sizeof(cursor_id));
		generation=next_generation;
	}
	volume_apply_mounts(volumes);
	return 0;
}

/* The little endian numbers the superblocks are written with. */
static uint16_t volume_le16(const uint8_t*at){
	return (uint16_t)(at[0]|(uint16_t)at[1]<<8);
}

static uint32_t volume_le32(const uint8_t*at){
	return (uint32_t)at[0]|(uint32_t)at[1]<<8|
		(uint32_t)at[2]<<16|(uint32_t)at[3]<<24;
}

/*
 * The label a FAT volume carries, which lives in the first entry of its
 * root directory. The directory sits at a fixed place for FAT16 and at the
 * root cluster for FAT32.
 */
static void volume_fat_label(
	int fd,const uint8_t*boot,char*label,size_t label_size
){
	uint8_t entry[32];
	uint32_t bytes=volume_le16(boot+11);
	uint32_t reserved=volume_le16(boot+14);
	uint32_t fats=boot[16];
	uint32_t spc=boot[13];
	uint32_t spf=volume_le16(boot+22);
	uint64_t offset;
	bool fat32;
	if(bytes<512||bytes>4096||!spc||!fats||!reserved)return;
	if(!spf)spf=volume_le32(boot+36);
	if(!spf)return;
	fat32=!volume_le16(boot+17);
	if(fat32){
		uint32_t cluster=volume_le32(boot+44)&0x0fffffffU;
		if(cluster<2U)return;
		offset=(uint64_t)(reserved+fats*spf+(cluster-2U)*spc)*bytes;
	}else{
		/* FAT16: the root directory follows the tables. */
		offset=(uint64_t)(reserved+fats*spf)*bytes;
	}
	/* The volume label is the entry whose attribute says so. */
	if(pread(fd,entry,sizeof(entry),(off_t)offset)==(ssize_t)sizeof(entry)&&
	   entry[11]==0x08&&label_size>=12U){
		memcpy(label,entry,11);
		label[11]=0;
		for(size_t index=0;index<11U;index++)
			if(label[index]==' ')label[index]=0;
		return;
	}
	/* The boot sector holds the label when the root directory has none. */
	{
		const uint8_t*at=boot+(fat32?71U:43U);
		size_t length=11;
		while(length&&(at[length-1]==' '||!at[length-1]))length--;
		if(!length||!memcmp(at,"NO NAME    ",11U)||label_size<length+1U)return;
		memcpy(label,at,length);
		label[length]=0;
	}
}

/*
 * The filesystem of a device that is not mounted, read from its superblock.
 * Only the kinds the kernel can mount are named; anything else is left
 * unknown rather than guessed at.
 */
int storaged_probe_filesystem(
	const char*device,char*out,size_t size,char*label,size_t label_size
){
	uint8_t boot[STORAGED_PROBE_BYTES];
	uint8_t descriptor[8];
	ssize_t length;
	int fd;
	if(!device||!out||!size){errno=EINVAL;return -1;}
	out[0]=0;
	if(label&&label_size)label[0]=0;
	if((fd=open(device,O_RDONLY|O_CLOEXEC))<0)return -1;
	length=read(fd,boot,sizeof(boot));
	if(length<0){
		(void)close(fd);
		return -1;
	}
	if((size_t)length<sizeof(boot))memset(boot+length,0,sizeof(boot)-length);
	/* A FAT volume: the boot sector ends with the signature it always has. */
	if(length>=512&&boot[510]==0x55&&boot[511]==0xaa){
		uint16_t bytes=volume_le16(boot+11);
		uint16_t reserved=volume_le16(boot+14);
		if(bytes>=512&&bytes<=4096&&!(bytes&(bytes-1))&&
		   boot[13]&&!(boot[13]&(boot[13]-1))&&reserved){
			uint32_t total=volume_le16(boot+19);
			if(!total)total=volume_le32(boot+32);
			if(total){
				strlcpy(out,"vfat",size);
				if(label&&label_size)volume_fat_label(fd,boot,label,label_size);
				(void)close(fd);
				return 0;
			}
		}
	}
	/* An ext2, ext3 or ext4 volume: its magic sits in the superblock. */
	if(pread(fd,descriptor,2,1080)==2&&descriptor[0]==0x53&&descriptor[1]==0xef){
		strlcpy(out,"ext4",size);
		(void)close(fd);
		return 0;
	}
	/* An ISO 9660 image: its descriptor sits at a fixed place. */
	if(pread(fd,descriptor,sizeof(descriptor),32769)==(ssize_t)sizeof(descriptor)&&
	   !memcmp(descriptor,"CD001",5)){
		strlcpy(out,"iso9660",size);
		(void)close(fd);
		return 0;
	}
	/* An NTFS or exFAT volume. */
	if(length>=11&&!memcmp(boot+3,"NTFS    ",8)){
		strlcpy(out,"ntfs",size);
		(void)close(fd);
		return 0;
	}
	if(length>=11&&!memcmp(boot+3,"EXFAT   ",8)){
		strlcpy(out,"exfat",size);
		(void)close(fd);
		return 0;
	}
	(void)close(fd);
	errno=ENODATA;
	return -1;
}

typedef struct storaged_probe_result{
	int result,error;
	char filesystem[STORAGED_FILESYSTEM_MAX];
	char label[STORAGED_LABEL_MAX];
}storaged_probe_result;

/* A removable device may stall while it is being read: keep that off poll. */
static int storaged_probe_filesystem_bounded(
	const char*device,char*out,size_t size,char*label,size_t label_size
){
	storaged_probe_result probe={0};
	struct pollfd ready;
	pid_t worker,waited;
	int result_pipe[2],status=0,result,saved;
	size_t used=0;
	if(!device||!out||!size){errno=EINVAL;return -1;}
	if(pipe(result_pipe)<0)return -1;
	worker=fork();
	if(worker<0){
		saved=errno;
		close(result_pipe[0]);close(result_pipe[1]);
		errno=saved;
		return -1;
	}
	if(!worker){
		close(result_pipe[0]);
		probe.result=storaged_probe_filesystem(
			device,probe.filesystem,sizeof(probe.filesystem),
			probe.label,sizeof(probe.label)
		);
		probe.error=errno;
		if(write(result_pipe[1],&probe,sizeof(probe))!=(ssize_t)sizeof(probe))_exit(1);
		close(result_pipe[1]);
		_exit(0);
	}
	close(result_pipe[1]);
	ready=(struct pollfd){.fd=result_pipe[0],.events=POLLIN|POLLHUP};
	result=poll(&ready,1,STORAGED_PROBE_TIMEOUT_MS);
	if(result<=0){
		saved=result?errno:ETIMEDOUT;
		(void)kill(worker,SIGKILL);
		do waited=waitpid(worker,&status,0);while(waited<0&&errno==EINTR);
		close(result_pipe[0]);
		errno=saved;
		return -1;
	}
	do waited=waitpid(worker,&status,0);while(waited<0&&errno==EINTR);
	if(waited!=worker||!WIFEXITED(status)||WEXITSTATUS(status)){
		close(result_pipe[0]);
		errno=EIO;
		return -1;
	}
	while(used<sizeof(probe)){
		ssize_t length=read(result_pipe[0],(uint8_t*)&probe+used,sizeof(probe)-used);
		if(length<0&&errno==EINTR)continue;
		if(length<=0)break;
		used+=(size_t)length;
	}
	close(result_pipe[0]);
	if(used!=sizeof(probe)){
		errno=EIO;
		return -1;
	}
	if(probe.result<0){errno=probe.error?probe.error:EIO;return -1;}
	strlcpy(out,probe.filesystem,size);
	if(label&&label_size)strlcpy(label,probe.label,label_size);
	return 0;
}
