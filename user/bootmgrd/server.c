/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * bootmgrd on the bus. It scans for what can be booted at start, again
 * whenever the kernel's device nodes change and when asked, and publishes
 * the entries as its Entries property. Boot starts one from a child, so
 * the daemon keeps serving while the image runs; an image that exits boot
 * services never comes back, one that returns is answered with its status.
 */

#include"bootmgrd.h"
#include<aux-log.h>
#include<conf.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<sys/uio.h>
#include<efi/efi_types.h>
#include<efi/protocols/device_path.h>
#include<sys/reboot.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>

static int bootmgrd_publish(bootmgrd*state);
static const bootmenu_entry*bootmgrd_find(const bootmgrd*state,const char*id);

#define BOOTMGRD_ERROR "org.auxiliaryos.bootmgr.Error."
#define BOOTMGRD_EFI_PATH "/kernel/efi"
#define BOOTMGRD_AUTOBOOT_WAIT_MS 10000U

static int bootmgrd_reboot(void){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int bus,r,saved;
	if((bus=ipcbus_create())>=0){
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"action");
		ipcbus_write_string(&writer,"reboot");
		ipcbus_write_map_end(&writer);
		r=writer.error?-writer.error:ipcbus_call_method_writer(
			bus,"/system/esysmgr","Shutdown",&writer,&result
		);
		saved=errno;
		ipcbus_writer_fini(&writer);
		if(!r)r=result.status<0?(int)-result.status:0;
		ipcbus_result_release(bus,&result);
		(void)ipcbus_destroy(bus);
		if(!r)return 0;
		errno=saved?:r;
	}
	return reboot(RB_AUTOBOOT);
}

const bootmgrd_ops bootmgrd_default_ops={
	.scan=bootmenu_scan,
	.scan_items=bootmgrd_scan_items,
	.boot=bootmgrd_boot_entry,
	.efi_variables=bootmgrd_efi_variables,
	.efi_set_variable=bootmgrd_efi_set_variable,
	.dma_survey=bootmgrd_dma_survey_disks,
	.update_items=bootmgrd_update_items,
	.read_items=bootmgrd_read_items,
	.reboot=bootmgrd_reboot,
	.efi=BOOTMGRD_EFI_PATH,
	.devices=BOOTMGRD_DEVICES_PATH,
};

/* What the child that starts an entry writes back when the image returns. */
typedef struct bootmgrd_result{
	int32_t error;
	int32_t exit_code;
	uint64_t status;
}bootmgrd_result;

static uint64_t bootmgrd_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

int bootmgrd_autoboot_parse(
	const char*cmdline,char*entry,size_t entry_size,unsigned*delay
){
	static const char entry_key[]="bootmgr.autoboot=";
	static const char delay_key[]="bootmgr.autoboot_delay=";
	const char*at;
	bool have_entry=false;
	unsigned parsed_delay=0;
	if(!cmdline||!entry||!entry_size||!delay)return EINVAL;
	entry[0]=0;
	for(at=cmdline;*at;){
		const char*end;
		while(*at==' '||*at=='\t'||*at=='\n'||*at=='\r')at++;
		if(!*at)break;
		end=at;
		while(*end&&*end!=' '&&*end!='\t'&&*end!='\n'&&*end!='\r')end++;
		if((size_t)(end-at)>sizeof(entry_key)-1U&&
			!memcmp(at,entry_key,sizeof(entry_key)-1U)){
			size_t length=(size_t)(end-at)-(sizeof(entry_key)-1U);
			if(!length||length>=entry_size)return EINVAL;
			memcpy(entry,at+sizeof(entry_key)-1U,length);
			entry[length]=0;
			have_entry=true;
		}else if((size_t)(end-at)>sizeof(delay_key)-1U&&
			!memcmp(at,delay_key,sizeof(delay_key)-1U)){
			char value[16];
			char*finish;
			unsigned long number;
			size_t length=(size_t)(end-at)-(sizeof(delay_key)-1U);
			if(!length||length>=sizeof(value))return EINVAL;
			memcpy(value,at+sizeof(delay_key)-1U,length);
			value[length]=0;
			errno=0;
			number=strtoul(value,&finish,10);
			if(errno||*finish||number>3600U)return EINVAL;
			parsed_delay=(unsigned)number;
		}
		at=end;
	}
	if(!have_entry)return ENOENT;
	*delay=parsed_delay;
	return 0;
}

static int bootmgrd_autoboot_configure(bootmgrd*state){
	char*cmdline;
	char entry[BOOTMENU_ID_MAX];
	unsigned delay;
	ssize_t length;
	int fd,r,saved;
	if(!state)return EINVAL;
	cmdline=malloc(4096);
	if(!cmdline)return ENOMEM;
	if((fd=open("/proc/cmdline",O_RDONLY|O_CLOEXEC))<0){
		saved=errno;
		free(cmdline);
		if(saved==ENOENT||saved==ENODEV)return 0;
		errno=saved;
		return saved;
	}
	length=read(fd,cmdline,4095U);
	saved=errno;
	close(fd);
	if(length<0){
		free(cmdline);
		errno=saved;
		return saved;
	}
	cmdline[length]=0;
	r=bootmgrd_autoboot_parse(cmdline,entry,sizeof(entry),&delay);
	if(r==ENOENT){free(cmdline);return 0;}
	if(r){
		aux_log(AUX_LOG_ERR,"bootmgrd",
			"invalid bootmgr.autoboot command line: %s",strerror(r));
		state->autoboot_pending=true;
		state->autoboot_deadline_ms=bootmgrd_now_ms();
		state->autoboot_wait_deadline_ms=state->autoboot_deadline_ms+BOOTMGRD_AUTOBOOT_WAIT_MS;
		free(cmdline);
		return 0;
	}
	strlcpy(state->autoboot_id,entry,sizeof(state->autoboot_id));
	state->autoboot_pending=true;
	state->autoboot_deadline_ms=bootmgrd_now_ms()+(uint64_t)delay*1000U;
	state->autoboot_wait_deadline_ms=state->autoboot_deadline_ms+BOOTMGRD_AUTOBOOT_WAIT_MS;
	aux_log(AUX_LOG_NOTICE,"bootmgrd",
		"autoboot %s scheduled in %u seconds",state->autoboot_id,delay);
	free(cmdline);
	return 0;
}

static int32_t bootmgrd_reply_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EIO;
	switch(error){
		case ENOENT:name=BOOTMGRD_ERROR "NotFound";break;
		case EINVAL:name=BOOTMGRD_ERROR "InvalidArguments";break;
		case EBUSY:name=BOOTMGRD_ERROR "Busy";break;
		case ENOTRECOVERABLE:name=BOOTMGRD_ERROR "PartialWrite";break;
		case EACCES:
		case EPERM:name=BOOTMGRD_ERROR "AccessDenied";break;
		default:name=BOOTMGRD_ERROR "Failed";break;
	}
	(void)ipcbus_reply_error(call,-error,name,error==ENOTRECOVERABLE?
		"The update may have been partially applied":strerror(error));
	return -error;
}

static int bootmgrd_open_client_files(
	const ipcbus_message*message,const linux_boot_config*config,int files[3]
){
	typedef struct bootmgrd_file_packet{int error,count;}bootmgrd_file_packet;
	bootmgrd_file_packet packet={.error=EIO};
	int channel[2],status;
	pid_t child;
	if(!message||!config){errno=EINVAL;return -1;}
	for(size_t index=0;index<3;index++)files[index]=-1;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,channel)<0)return -1;
	if((child=fork())<0){
		int saved=errno;
		close(channel[0]);close(channel[1]);errno=saved;return -1;
	}
	if(!child){
		int opened[3]={-1,-1,-1};
		int sent[3];
		bool ok=true;
		struct msghdr packet_message={0};
		struct iovec iov={.iov_base=&packet,.iov_len=sizeof(packet)};
		char control[CMSG_SPACE(sizeof(opened))];
		close(channel[0]);
		if(setgroups(message->ngroups,message->groups)<0||
			setresgid(message->gid,message->gid,message->gid)<0||
			setresuid(message->uid,message->uid,message->uid)<0)ok=false;
		if(ok&&(opened[0]=open(config->kernel,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW))<0)ok=false;
		if(ok&&config->use_initrd&&(opened[1]=open(config->initrd,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW))<0)ok=false;
		if(ok&&config->use_dtb&&(opened[2]=open(config->dtb,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW))<0)ok=false;
		for(size_t index=0;ok&&index<3;index++)if(opened[index]>=0){
			struct stat statbuf;
			if(fstat(opened[index],&statbuf)<0||!S_ISREG(statbuf.st_mode)){
				errno=EINVAL;ok=false;
			}
		}
		packet.error=ok?0:errno;
		packet.count=ok?1+(config->use_initrd?1:0)+(config->use_dtb?1:0):0;
		packet_message.msg_iov=&iov;packet_message.msg_iovlen=1;
		if(ok){
			sent[0]=opened[0];
			packet.count=1;
			if(config->use_initrd)sent[packet.count++]=opened[1];
			if(config->use_dtb)sent[packet.count++]=opened[2];
			memset(control,0,sizeof(control));
			packet_message.msg_control=control;
			packet_message.msg_controllen=CMSG_SPACE(packet.count*sizeof(sent[0]));
			struct cmsghdr*header=CMSG_FIRSTHDR(&packet_message);
			header->cmsg_level=SOL_SOCKET;header->cmsg_type=SCM_RIGHTS;
			header->cmsg_len=CMSG_LEN(packet.count*sizeof(sent[0]));
			memcpy(CMSG_DATA(header),sent,packet.count*sizeof(sent[0]));
		}
		(void)sendmsg(channel[1],&packet_message,MSG_NOSIGNAL);
		for(size_t index=0;index<3;index++)if(opened[index]>=0)close(opened[index]);
		_exit(ok?0:1);
	}
	close(channel[1]);
	{
		int received[3]={-1,-1,-1};
		struct msghdr message={0};
		struct iovec iov={.iov_base=&packet,.iov_len=sizeof(packet)};
		char control[CMSG_SPACE(sizeof(files[0])*3)]={0};
		message.msg_iov=&iov;message.msg_iovlen=1;
		message.msg_control=control;message.msg_controllen=sizeof(control);
		if(recvmsg(channel[0],&message,MSG_CMSG_CLOEXEC)!=(ssize_t)sizeof(packet))
			packet.error=EIO;
		if(!packet.error){
			struct cmsghdr*header=CMSG_FIRSTHDR(&message);
			if(packet.count<1||packet.count>3||!header||
				header->cmsg_level!=SOL_SOCKET||header->cmsg_type!=SCM_RIGHTS||
				header->cmsg_len<CMSG_LEN(sizeof(files[0])*packet.count)||
				message.msg_flags&MSG_CTRUNC)packet.error=EIO;
			else{
				memcpy(received,CMSG_DATA(header),sizeof(files[0])*packet.count);
				if(packet.count!=1+(config->use_initrd?1:0)+(config->use_dtb?1:0))
					packet.error=EIO;
				else{
					size_t index=0;
					files[0]=received[index];received[index++]=-1;
					if(config->use_initrd){
						files[1]=received[index];received[index++]=-1;
					}
					if(config->use_dtb){
						files[2]=received[index];received[index++]=-1;
					}
				}
			}
		}
		for(size_t index=0;index<3;index++)if(received[index]>=0)close(received[index]);
	}
	close(channel[0]);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	if(!WIFEXITED(status)||WEXITSTATUS(status)||packet.error){
		for(size_t index=0;index<3;index++)if(files[index]>=0)close(files[index]);
		errno=packet.error?:EACCES;
		return -1;
	}
	return 0;
}

int bootmgrd_set_policy(bootmgrd*state,const bootmenu_view_policy*policy){
	if(!state||!policy){errno=EINVAL;return -1;}
	if(bootmenu_list_set_policy(&state->list,policy)<0)return -1;
	if(state->entries>=0&&bootmgrd_publish(state)<0)return -1;
	return 0;
}

static void bootmgrd_read_policy(bootmgrd*state){
	ipcbus_value*value=NULL;
	ipcbus_value*item;
	bootmenu_view_policy policy={0};
	const char*text;
	char order[BOOTMENU_TEXT_MAX*4U]={0};
	char hidden[BOOTMENU_TEXT_MAX*4U]={0};
	char next_id[BOOTMENU_TEXT_MAX]={0};
	if(conf_get(state->bus,CONF_NAMESPACE_SYSTEM,"/boot/menu",&value)<0){
		(void)bootmgrd_set_policy(state,&(bootmenu_view_policy){0});
		return;
	}
	item=ipcbus_value_get(value,"order");
	text=item?ipcbus_value_as_string(item,NULL):NULL;
	if(text&&strlen(text)<sizeof(order))strlcpy(order,text,sizeof(order));
	else if(text){aux_log(AUX_LOG_WARN,"bootmgrd","boot menu order is too long");goto invalid;}
	item=ipcbus_value_get(value,"hidden");
	text=item?ipcbus_value_as_string(item,NULL):NULL;
	if(text&&strlen(text)<sizeof(hidden))strlcpy(hidden,text,sizeof(hidden));
	else if(text){aux_log(AUX_LOG_WARN,"bootmgrd","boot menu hidden list is too long");goto invalid;}
	item=ipcbus_value_get(value,"next_id");
	text=item?ipcbus_value_as_string(item,NULL):NULL;
	if(text&&strlen(text)<sizeof(next_id))strlcpy(next_id,text,sizeof(next_id));
	else if(text){aux_log(AUX_LOG_WARN,"bootmgrd","boot menu next id is too long");goto invalid;}
	ipcbus_value_free(value);
	if(order[0])policy.order=order;
	if(hidden[0])policy.hidden=hidden;
	if(next_id[0])policy.next_id=next_id;
	(void)bootmgrd_set_policy(state,&policy);
	return;
invalid:
	ipcbus_value_free(value);
	(void)bootmgrd_set_policy(state,&(bootmenu_view_policy){0});
}
static int bootmgrd_publish(bootmgrd*state){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	bootmenu_wire_write(&writer,state->generation,&state->list);
	if(state->entries>=0)result=ipcbus_property_set_writer(state->entries,&writer);
	else if((result=ipcbus_create_property_writer(
		state->bus,state->path,BOOTMGR_ENTRIES,IPCBUS_PROP_READONLY,&writer,NULL,NULL
	))>=0)state->entries=result,result=0;
	ipcbus_writer_fini(&writer);
	if(result>=0&&ipcbus_chmod(state->entries,0444)<0)return -1;
	return result<0?-1:0;
}

static int bootmgrd_restrict_group(int handle,mode_t mode,gid_t gid){
	if(ipcbus_chown(handle,(uid_t)-1,gid)<0)return -1;
	return ipcbus_chmod(handle,mode);
}

static int bootmgrd_restrict(int handle,mode_t mode){
	return bootmgrd_restrict_group(handle,mode,BOOTMGRD_BOOT_GID);
}

/* The EFI runtimes bootmgrd may use, empty when the boot did not come from EFI. */
static int bootmgrd_publish_runtimes(bootmgrd*state){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	if(bootmgrd_efi_runtimes_at(state->bus,state->ops->efi,&writer)<0){
		ipcbus_writer_reset(&writer);
		ipcbus_write_array_begin(&writer);
		ipcbus_write_array_end(&writer);
	}
	if(state->runtimes>=0)result=ipcbus_property_set_writer(state->runtimes,&writer);
	else if((result=ipcbus_create_property_writer(
		state->bus,state->path,"Runtimes",IPCBUS_PROP_READONLY,&writer,NULL,NULL
	))>=0){
		state->runtimes=result;
		result=0;
	}
	if(state->runtimes>=0&&!result)result=bootmgrd_restrict(state->runtimes,0440);
	ipcbus_writer_fini(&writer);
	return result<0?-1:0;
}

/* The kernel's count of device nodes now, -1 when it keeps none. */
static int64_t bootmgrd_devices_generation(bootmgrd*state){
	ipcbus_result result={0};
	int64_t generation=-1;
	if(ipcbus_read_property(state->bus,state->ops->devices,BOOTMGRD_DEVICES_NAME,&result)<0)return -1;
	if(!ipcbus_view_int(result.value,&generation))generation=-1;
	ipcbus_result_release(state->bus,&result);
	return generation;
}

static bool bootmgrd_same(const bootmenu_list*first,const bootmenu_list*second){
	return first->count==second->count&&
		(!first->count||!memcmp(first->entries,second->entries,first->count*sizeof(*first->entries)));
}

static uint16_t read_u16(const void*data,size_t offset){
	const uint8_t*bytes=data;
	return (uint16_t)bytes[offset]|(uint16_t)bytes[offset+1U]<<8;
}

static bool bootmgrd_hex_digit(char value){
	return (value>='0'&&value<='9')||(value>='A'&&value<='F');
}

static bool bootmgrd_indexed_number(const char*name,size_t length,uint16_t*number){
	unsigned value=0;
	if(!name||length!=8U||memcmp(name,"Boot",4U))return false;
	for(size_t index=4;index<length;index++){
		if(!bootmgrd_hex_digit(name[index]))return false;
		value*=16U;
		if(name[index]>='0'&&name[index]<='9')value+=(unsigned)(name[index]-'0');
		else value+=(unsigned)(name[index]-'A'+10);
	}
	if(number)*number=(uint16_t)value;
	return true;
}

typedef struct cdecl_attr(packed) bootmgrd_disk_path{
	efi_device_path_protocol header;
	efi_guid guid;
	uint64_t id;
	uint64_t dev;
}bootmgrd_disk_path;

static bool bootmgrd_file_node(const uint8_t*node,size_t length,const char*path){
	size_t chars=strlen(path),units=(length-4U)/2U;
	if(length<4U||(length&1U)||units!=chars+1U||read_u16(node,4U+chars*2U))return false;
	for(size_t index=0;index<chars;index++){
		char want=path[index]=='/'?'\\':path[index];
		char have=(char)read_u16(node,4U+index*2U);
		if(tolower((unsigned char)have)!=tolower((unsigned char)want))return false;
	}
	return true;
}

static __attribute__((noinline)) bool bootmgrd_file_path_matches(
	bootmgrd*state,const void*data,size_t length,const char*path
){
	static const efi_guid disk_guid={0x8aa3cf85,0x81b8,0x4c8f,
		{0xa4,0x56,0x5a,0x1d,0xc8,0x59,0x47,0xa8}};
	const uint8_t*bytes=data;
	size_t offset=6U,list_length,path_end,at,device_length,file_length;
	const char*device,*relative,*parent;
	char object[IPCBUS_PATH_MAX],root[IPCBUS_PATH_MAX];
	ipcbus_result info={0},identity={0},parent_info={0};
	ipcbus_view view,parent_identity;
	bootmgrd_disk_path disk;
	harddrive_device_path partition;
	uint8_t*file=NULL;
	int64_t instance,major,minor,number,start,size,mbr_signature=0;
	const uint8_t*guid=NULL;
	size_t guid_length;
	unsigned expected=0;
	bool description=false,matched=false,gpt=false,has_partition=false;
	if(!bytes||!path||length<8U)return false;
	if(strncmp(path,"fat://[block:kernel:",20U))return false;
	device=path+20U;
	device_length=strcspn(device,"]");
	if(!device_length||device[device_length]!=']'||device[device_length+1U]!='/')return false;
	relative=device+device_length+1U;
	if(snprintf(root,sizeof(root),"%s",state->ops->block?:"/kernel/block")>=(int)sizeof(root)||
	   snprintf(object,sizeof(object),"%s/%.*s",root,(int)device_length,device)>=
		(int)sizeof(object))return false;
	if(ipcbus_read_property(state->bus,object,"Info",&info)<0||
	   ipcbus_read_property(state->bus,object,"Identity",&identity)<0)goto done;
	view=ipcbus_view_get(info.value,"parent");
	if(ipcbus_view_type(view)==IPCBUS_TYPE_NULL)parent_identity=info.value;
	else{
		if(!(parent=ipcbus_view_string(view,NULL))||
		   ipcbus_read_property(state->bus,parent,"Info",&parent_info)<0)goto done;
		parent_identity=parent_info.value;
	}
	if(!ipcbus_view_int(ipcbus_view_get(parent_identity,"instance"),&instance)||
	   !ipcbus_view_int(ipcbus_view_get(parent_identity,"major"),&major)||
	   !ipcbus_view_int(ipcbus_view_get(parent_identity,"minor"),&minor)||
	   !ipcbus_view_int(ipcbus_view_get(identity.value,"partition_number"),&number)||
	   !ipcbus_view_int(ipcbus_view_get(identity.value,"start_lba"),&start)||
	   !ipcbus_view_int(ipcbus_view_get(identity.value,"size_lba"),&size))goto done;
	view=ipcbus_view_get(identity.value,"gpt");
	if(!ipcbus_view_bool(view,&gpt)||instance<0||major<0||minor<0||
	   number<0||number>UINT32_MAX||start<0||size<0)goto done;
	has_partition=number>0;
	if(has_partition&&(start<=0||size<=0))goto done;
	if(gpt&&has_partition){
		view=ipcbus_view_get(identity.value,"partition_guid");
		if(!(guid=ipcbus_view_blob(view,&guid_length))||guid_length!=16U)goto done;
	}else if(!gpt&&has_partition&&
		(!ipcbus_view_int(ipcbus_view_get(identity.value,"mbr_disk_signature"),&mbr_signature)||
		 mbr_signature<=0||mbr_signature>UINT32_MAX))goto done;
	matched=false;
	disk=(bootmgrd_disk_path){
		.header={HARDWARE_DEVICE_PATH,HW_VENDOR_DP,sizeof(disk)},.guid=disk_guid,
		.id=(uint64_t)instance,.dev=(uint64_t)makedev((unsigned)major,(unsigned)minor),
	};
	if(has_partition){
		partition=(harddrive_device_path){
			.header={MEDIA_DEVICE_PATH,MEDIA_HARDDRIVE_DP,sizeof(partition)},
			.part_number=(uint32_t)number,.part_start=(uint64_t)start,.part_size=(uint64_t)size,
			.mbr_type=gpt?2:1,.signature_type=gpt?2:1,
		};
		if(gpt)memcpy(partition.signature,guid,sizeof(partition.signature));
		else for(size_t index=0;index<sizeof(uint32_t);index++)
			partition.signature[index]=(uint8_t)((uint32_t)mbr_signature>>(index*8U));
	}
	file_length=4U+(strlen(relative)+1U)*2U;
	if(!(file=malloc(file_length)))goto done;
	file[0]=MEDIA_DEVICE_PATH,file[1]=MEDIA_FILEPATH_DP;
	file[2]=(uint8_t)file_length,file[3]=(uint8_t)(file_length>>8);
	for(size_t index=0;index<=strlen(relative);index++){
		char value=relative[index]=='/'?'\\':relative[index];
		file[4U+index*2U]=(uint8_t)value,file[5U+index*2U]=0;
	}
	list_length=read_u16(bytes,4U);
	while(offset+2U<=length){
		if(!read_u16(bytes,offset)){description=true;offset+=2U;break;}
		offset+=2U;
	}
	if(!description||list_length>length-offset)goto done;
	path_end=offset+list_length;
	for(at=offset;at+4U<=path_end;){
		const uint8_t*node=bytes+at;
		size_t node_length=read_u16(node,2U);
		if(node_length<4U||node_length>path_end-at)goto done;
		if(expected==0&&(node_length!=sizeof(disk)||memcmp(node,&disk,sizeof(disk))))goto done;
		if(has_partition&&expected==1&&
		   (node_length!=sizeof(partition)||memcmp(node,&partition,sizeof(partition))))goto done;
		if(expected==(has_partition?2U:1U)&&
		   (node_length!=file_length||!bootmgrd_file_node(node,node_length,relative)))goto done;
		if(expected==(has_partition?3U:2U)&&(node_length!=4U||
		   node[0]!=0x7fU||node[1]!=0xffU||at+node_length!=path_end))goto done;
		if(expected>(has_partition?3U:2U))goto done;
		expected++;
		at+=node_length;
		if(expected==(has_partition?4U:3U)){matched=at==path_end;goto done;}
	}
done:
	free(file);
	ipcbus_result_release(state->bus,&parent_info);
	ipcbus_result_release(state->bus,&identity);
	ipcbus_result_release(state->bus,&info);
	return matched;
}

static const char*bootmgrd_variable_name(
	ipcbus_view value,char*buffer,size_t capacity,size_t*length
){
	size_t bytes=0,units,index;
	const uint8_t*raw;
	const char*text=ipcbus_view_string(value,length);
	if(text)return text;
	raw=ipcbus_view_blob(value,&bytes);
	if(!raw||!bytes||(bytes&1U))return NULL;
	units=bytes/2U;
	if(units>capacity||raw[bytes-2U]||raw[bytes-1U])return NULL;
	for(index=0;index+1U<units;index++){
		if(!raw[index*2U]||raw[index*2U+1U])return NULL;
		buffer[index]=(char)raw[index*2U];
	}
	buffer[index]=0;
	if(length)*length=index;
	return buffer;
}

static int bootmgrd_map_boot_numbers(bootmgrd*state,bootmenu_list*list){
	static const uint8_t boot_guid[16]={
		0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c,
	};
	ipcbus_writer raw={0};
	ipcbus_view variables,item;
	int r=0;
	ipcbus_writer_init(&raw,NULL,0);
	if(!state->ops->efi_variables)goto done;
	if((r=state->ops->efi_variables(state->bus,&raw))<0)goto done;
	if(raw.error){r=-raw.error;goto done;}
	variables=ipcbus_view_get(ipcbus_view_root(raw.buf,raw.len,NULL),"Variables");
	for(size_t at=0;ipcbus_view_type(variables)==IPCBUS_TYPE_ARRAY&&at<ipcbus_view_count(variables);at++){
		const char*name;
		char name_buffer[32];
		size_t name_len,data_len,guid_len;
		uint16_t number;
		const void*data,*guid;
		item=ipcbus_view_at(variables,at);
		name=bootmgrd_variable_name(
			ipcbus_view_get(item,"Name"),name_buffer,sizeof(name_buffer),&name_len
		);
		guid=ipcbus_view_blob(ipcbus_view_get(item,"Guid"),&guid_len);
		data=ipcbus_view_blob(ipcbus_view_get(item,"Data"),&data_len);
		if(!name||!bootmgrd_indexed_number(name,name_len,&number)||!guid||
		   guid_len!=sizeof(boot_guid)||memcmp(guid,boot_guid,sizeof(boot_guid))||!data)continue;
		if(!number&&list->count&&!list->entries[0].boot_number_valid&&
		   bootmgrd_file_path_matches(state,data,data_len,list->entries[0].path)){
			list->entries[0].boot_number=number;
			list->entries[0].boot_number_valid=true;
		}
		{
			size_t matched=list->count;
			bool ambiguous=false;
			for(size_t entry=0;entry<list->count;entry++)
				if(bootmgrd_file_path_matches(state,data,data_len,list->entries[entry].path)){
					if(matched<list->count){ambiguous=true;break;}
					matched=entry;
				}
			if(!ambiguous&&matched<list->count&&!list->entries[matched].boot_number_valid){
				list->entries[matched].boot_number=number;
				list->entries[matched].boot_number_valid=true;
			}
		}
	}
done:
	ipcbus_writer_fini(&raw);
	return r;
}

static bool bootmgrd_has_boot_number(const bootmenu_list*list,uint16_t number){
	for(size_t at=0;list&&at<list->count;at++)
		if(list->entries[at].boot_number_valid&&list->entries[at].boot_number==number)
			return true;
	return false;
}

static int bootmgrd_validate_boot_next(const bootmgrd*state,const char*name,
	const void*data,size_t length){
	uint16_t number;
	if(!name||strcmp(name,"BootNext"))return 0;
	if(length!=2U)return EINVAL;
	if(bootmenu_view_one_shot_number(data,length,&number)<0)return EINVAL;
	return bootmgrd_has_boot_number(&state->list,number)?0:ENOENT;
}

static void bootmgrd_consume_next_id(bootmgrd*state){
	if(!state->list.next_id[0])return;
	state->list.next_id[0]=0;
	if(conf_delete(state->bus,CONF_NAMESPACE_SYSTEM,"/boot/menu/next_id")<0&&errno!=ENOENT)
		aux_log(AUX_LOG_WARN,"bootmgrd","cannot consume next id: %s",strerror(errno));
	if(state->entries>=0)(void)bootmgrd_publish(state);
}

int bootmgrd_scan(bootmgrd*state){
	bootmenu_list list={0};
	if(!state){errno=EINVAL;return -1;}
	state->rescan=false;
	/* Read first: a node that comes during the scan moves it past this and scans again. */
	state->devices_seen=bootmgrd_devices_generation(state);
	bootmgrd_read_policy(state);
	if(state->ops->scan(&list)<0){
		int saved=errno;
		bootmenu_list_clear(&list);
		errno=saved;
		return -1;
	}
	if(state->ops->scan_items&&state->ops->scan_items(state->bus,&list)<0)
		aux_log(AUX_LOG_WARN,"bootmgrd","configured item scan: %s",strerror(errno));
	if(bootmgrd_map_boot_numbers(state,&list)<0)
		aux_log(AUX_LOG_DEBUG,"bootmgrd","cannot map firmware boot options: %s",strerror(errno));
	if(bootmenu_list_set_policy(&list,&(bootmenu_view_policy){
		.order=state->list.order[0]?state->list.order:NULL,
		.hidden=state->list.hidden[0]?state->list.hidden:NULL,
		.next_id=state->list.next_id[0]?state->list.next_id:NULL,
	})<0)aux_log(AUX_LOG_WARN,"bootmgrd","cannot apply menu policy: %s",strerror(errno));
	if(state->entries>=0&&bootmgrd_same(&list,&state->list)){
		bootmenu_list_clear(&list);
		return 0;
	}
	bootmenu_list_clear(&state->list);
	state->list=list;
	state->generation++;
	aux_log(AUX_LOG_DEBUG,"bootmgrd","%zu entries, generation %llu",state->list.count,(unsigned long long)state->generation);
	return bootmgrd_publish(state);
}

static void bootmgrd_on_devices(int bus,int sub,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	int64_t generation;
	(void)bus,(void)sub;
	if(message->type!=IPCBUS_MSG_CHANGED||!ipcbus_view_int(message->value,&generation))return;
	if(generation!=state->devices_seen)state->rescan=true;
}

static void bootmgrd_on_config(int bus,int sub,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	(void)bus;(void)sub;
	if(sub==state->config_watch&&
	   (message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_HANGUP))
		state->config_watch=-1;
	if(conf_changed(message,"/boot/menu"))state->rescan=true;
}

static int32_t bootmgrd_on_set_next_boot(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*userdata){
	static const uint8_t boot_guid[16]={
		0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c,
	};
	bootmgrd*state=userdata;
	const char*id=ipcbus_view_string(ipcbus_view_get(message->value,"id"),NULL);
	const bootmenu_entry*entry;
	ipcbus_writer writer;
	uint8_t payload[2];
	size_t length=sizeof(payload);
	int result;
	(void)bus;
	if(ipcbus_call_authorized(call)<0||!ipcbus_peer_in_group(message,BOOTMGRD_BOOT_GID))
		return bootmgrd_reply_error(call,EACCES);
	if(!state->ops->efi_set_variable)return bootmgrd_reply_error(call,EOPNOTSUPP);
	if(bootmgrd_scan(state)<0)return bootmgrd_reply_error(call,errno?:EIO);
	if(!id||!(entry=bootmgrd_find(state,id)))return bootmgrd_reply_error(call,ENOENT);
	if(entry->action!=BOOTMENU_ACTION_EFI||
	   bootmenu_view_one_shot_payload(entry,payload,&length)<0)
		return bootmgrd_reply_error(call,ENOENT);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"Name");
	ipcbus_write_string(&writer,"BootNext");
	ipcbus_write_key(&writer,"Guid");
	ipcbus_write_blob(&writer,boot_guid,sizeof(boot_guid));
	ipcbus_write_key(&writer,"Attributes");
	ipcbus_write_int(&writer,7);
	ipcbus_write_key(&writer,"Data");
	ipcbus_write_blob(&writer,payload,length);
	ipcbus_write_map_end(&writer);
	result=writer.error?-writer.error:state->ops->efi_set_variable(state->bus,&writer);
	ipcbus_writer_fini(&writer);
	if(result<0)return bootmgrd_reply_error(call,-result);
	bootmgrd_consume_next_id(state);
	return 0;
}

static void bootmgrd_on_efi(int bus,int sub,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	(void)bus,(void)sub,(void)message;
	state->runtimes_dirty=true;
}

static int32_t bootmgrd_on_rescan(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	(void)bus,(void)message;
	/* Scanning mounts and lets go of volumes, which an image being started may be reading. */
	if(state->child>0)return bootmgrd_reply_error(call,EBUSY);
	if(bootmgrd_scan(state)<0)return bootmgrd_reply_error(call,errno);
	return 0;
}

static const bootmenu_entry*bootmgrd_find(const bootmgrd*state,const char*id){
	for(size_t index=0;index<state->list.count;index++)
		if(!strcmp(state->list.entries[index].id,id))return &state->list.entries[index];
	return NULL;
}

int bootmgrd_start(bootmgrd*state,const bootmenu_entry*entry){
	int fds[2],saved;
	pid_t pid;
	if(!state||!entry||
		entry->action!=BOOTMENU_ACTION_EFI){
		errno=EINVAL;
		return -1;
	}
	if(state->child>0){errno=EBUSY;return -1;}
	if(pipe2(fds,O_CLOEXEC)<0)return -1;
	aux_log(AUX_LOG_NOTICE,"bootmgrd","boot %s: %s",entry->id,entry->path);
	if((pid=fork())<0){
		saved=errno;
		close(fds[0]),close(fds[1]);
		errno=saved;
		return -1;
	}
	if(!pid){
		bootmgrd_result result={0};
		close(fds[0]);
		if(state->ops->boot(entry,&result.exit_code,&result.status)<0)
			result.error=errno?errno:EIO;
		if(write(fds[1],&result,sizeof(result))!=(ssize_t)sizeof(result))_exit(1);
		_exit(0);
	}
	close(fds[1]);
	state->child=pid;
	state->child_pipe=fds[0];
	return 0;
}

static void bootmgrd_autoboot_fail(bootmgrd*state,int error,const char*reason){
	if(!state||state->autoboot_failed)return;
	state->autoboot_pending=false;
	state->autoboot_failed=true;
	aux_log(AUX_LOG_ERR,"bootmgrd","autoboot %s failed: %s",
		state->autoboot_id[0]?state->autoboot_id:"(invalid)",
		reason?reason:strerror(error?:EIO));
}

static bool bootmgrd_autoboot_wait(bootmgrd*state,int error,const char*reason){
	uint64_t now=bootmgrd_now_ms();
	if(!state->autoboot_waiting){
		state->autoboot_waiting=true;
		state->autoboot_wait_deadline_ms=now?now+BOOTMGRD_AUTOBOOT_WAIT_MS:0;
		state->autoboot_deadline_ms=state->autoboot_wait_deadline_ms;
		state->rescan=true;
		aux_log(AUX_LOG_NOTICE,"bootmgrd",
			"autoboot waiting for device enumeration after %s",reason?reason:"failure");
		return true;
	}
	if(!now||!state->autoboot_wait_deadline_ms||now<state->autoboot_wait_deadline_ms)return true;
	bootmgrd_autoboot_fail(state,error,reason);
	return false;
}

static int bootmgrd_autoboot_timeout(const bootmgrd*state){
	uint64_t now,remaining;
	if(!state||!state->autoboot_pending||state->autoboot_failed||state->autoboot_started)return -1;
	now=bootmgrd_now_ms();
	if(!now||now>=state->autoboot_deadline_ms)return 0;
	remaining=state->autoboot_deadline_ms-now;
	return remaining>INT_MAX?(int)INT_MAX:(int)remaining;
}

static void bootmgrd_autoboot_check(bootmgrd*state){
	const bootmenu_entry*entry;
	int timeout;
	if(!state||state->child>0||!state->autoboot_pending||state->autoboot_failed||state->autoboot_started)return;
	timeout=bootmgrd_autoboot_timeout(state);
	if(timeout>0)return;
	entry=bootmgrd_find(state,state->autoboot_id);
	if(!entry){
		(void)bootmgrd_autoboot_wait(state,ENOENT,"entry was not found after enumeration");
		return;
	}
	if(entry->action!=BOOTMENU_ACTION_EFI){
		(void)bootmgrd_autoboot_wait(state,EINVAL,"entry is not an EFI boot target");
		return;
	}
	if(bootmgrd_start(state,entry)<0){
		int error=errno?:EIO;
		(void)bootmgrd_autoboot_wait(state,error,strerror(error));
		return;
	}
	state->autoboot_started=true;
	state->autoboot_pending=false;
	state->autoboot_waiting=false;
	aux_log(AUX_LOG_NOTICE,"bootmgrd","autoboot %s started",entry->id);
}

static int32_t bootmgrd_on_boot(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	const bootmenu_entry*entry;
	char id[BOOTMENU_ID_MAX];
	const char*text;
	size_t length=0;
	(void)bus;
	/* The kernel checks the method's group, including supplementary groups. */
	if(ipcbus_call_authorized(call)<0||
		!ipcbus_peer_in_group(message,BOOTMGRD_BOOT_GID))
		return bootmgrd_reply_error(call,EACCES);
	text=ipcbus_view_string(ipcbus_view_get(message->value,"id"),&length);
	if(!text||!length||length>=sizeof(id))return bootmgrd_reply_error(call,EINVAL);
	memcpy(id,text,length);
	id[length]=0;
	if(state->child>0)return bootmgrd_reply_error(call,EBUSY);
	if(!(entry=bootmgrd_find(state,id)))return bootmgrd_reply_error(call,ENOENT);
	if(bootmgrd_start(state,entry)<0)return bootmgrd_reply_error(call,errno);
	state->autoboot_pending=false;
	state->autoboot_waiting=false;
	state->boot_call=ipcbus_defer(call);
	return 0;
}

static int32_t bootmgrd_on_boot_linux(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	linux_boot_config*config;
	char error[LINUX_BOOT_ERROR_MAX];
	int files[3]={-1,-1,-1};
	ipcbus_view value=message->value;
	const char*kernel,*initrd,*dtb,*commandline;
	int32_t result=0;
	if(ipcbus_call_authorized(call)<0||
		!ipcbus_peer_in_group(message,BOOTMGRD_KEXEC_GID))
		return bootmgrd_reply_error(call,EACCES);
	if(state->child>0)return bootmgrd_reply_error(call,EBUSY);
	if(!(config=malloc(sizeof(*config))))return bootmgrd_reply_error(call,errno);
	kernel=ipcbus_view_string(ipcbus_view_get(value,"kernel"),NULL);
	initrd=ipcbus_view_string(ipcbus_view_get(value,"initrd"),NULL);
	dtb=ipcbus_view_string(ipcbus_view_get(value,"dtb"),NULL);
	commandline=ipcbus_view_string(ipcbus_view_get(value,"commandline"),NULL);
	linux_boot_config_init(config);
	if(!kernel||!initrd||!dtb||!commandline||
		!ipcbus_view_bool(ipcbus_view_get(value,"use_initrd"),&config->use_initrd)||
		!ipcbus_view_bool(ipcbus_view_get(value,"use_dtb"),&config->use_dtb)||
		linux_boot_set_paths(config,kernel,initrd,error,sizeof(error))<0||
		linux_boot_set_dtb(config,dtb,error,sizeof(error))<0||
		linux_boot_set_commandline(config,commandline,error,sizeof(error))<0||
		linux_boot_validate(config,error,sizeof(error))<0||
		bootmgrd_open_client_files(message,config,files)<0||
		linux_boot_run_fds(config,files[0],files[1],files[2],error,sizeof(error))<0)
		result=bootmgrd_reply_error(call,errno?:EINVAL);
	else state->autoboot_pending=false,state->autoboot_waiting=false;
	free(config);
	(void)bus;
	return result;
}

static int32_t bootmgrd_on_cancel_autoboot(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	bootmgrd*state=userdata;
	(void)bus,(void)message;
	if(ipcbus_call_authorized(call)<0)return bootmgrd_reply_error(call,errno);
	if(state->autoboot_started)return bootmgrd_reply_error(call,EBUSY);
	state->autoboot_pending=false;
	state->autoboot_deadline_ms=0;
	state->autoboot_wait_deadline_ms=0;
	state->autoboot_cancelled=true;
	aux_log(AUX_LOG_NOTICE,"bootmgrd","autoboot cancelled by the boot menu");
	return 0;
}

static int32_t bootmgrd_on_efi_variables(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	ipcbus_writer raw;
	ipcbus_writer writer;
	int r;
	(void)bus;
	if(ipcbus_call_authorized(call)<0||
		!ipcbus_peer_in_group(message,BOOTMGRD_BOOT_GID))
		return bootmgrd_reply_error(call,EACCES);
	if(!state->ops->efi_variables)return bootmgrd_reply_error(call,EOPNOTSUPP);
	ipcbus_writer_init(&raw,NULL,0);
	r=state->ops->efi_variables(state->bus,&raw);
	if(r>=0&&raw.error)r=-raw.error;
	if(r<0){
		ipcbus_writer_fini(&raw);
		return bootmgrd_reply_error(call,-r);
	}
	ipcbus_writer_init(&writer,NULL,0);
	r=bootmgrd_efi_filter_variables(ipcbus_view_root(raw.buf,raw.len,NULL),&writer);
	ipcbus_writer_fini(&raw);
	if(r<0)r=bootmgrd_reply_error(call,-r);
	else r=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
	return r;
}

static int32_t bootmgrd_on_efi_set_variable(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	ipcbus_writer batch;
	int r;
	const char*name;
	const void*data;
	size_t data_len=0;
	(void)bus;
	if(ipcbus_call_authorized(call)<0||
		!ipcbus_peer_in_group(message,BOOTMGRD_BOOT_GID))
		return bootmgrd_reply_error(call,EACCES);
	if(!state->ops->efi_set_variable)return bootmgrd_reply_error(call,EOPNOTSUPP);
	name=ipcbus_view_string(ipcbus_view_get(message->value,"Name"),NULL);
	data=ipcbus_view_blob(ipcbus_view_get(message->value,"Data"),&data_len);
	if(name&&!strcmp(name,"BootNext")&&message->uid)
		return bootmgrd_reply_error(call,EACCES);
	r=bootmgrd_validate_boot_next(state,name,data,data_len);
	if(r)return bootmgrd_reply_error(call,r);
	ipcbus_writer_init(&batch,NULL,0);
	ipcbus_write_array_begin(&batch);
	ipcbus_write_view(&batch,message->value);
	ipcbus_write_array_end(&batch);
	if(batch.error)r=-batch.error;
	else r=bootmgrd_efi_set_variables_from_view(state->ops,state->bus,
		ipcbus_view_root(batch.buf,batch.len,NULL));
	ipcbus_writer_fini(&batch);
	if(r<0)return bootmgrd_reply_error(call,-r);
	state->rescan=true;
	return 0;
}

static int32_t bootmgrd_on_efi_set_variables(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	bootmgrd*state=userdata;
	ipcbus_view values=ipcbus_view_get(message->value,"Variables");
	int r;
	(void)bus;
	if(message->uid)return bootmgrd_reply_error(call,EACCES);
	if(!state->ops->efi_set_variable)return bootmgrd_reply_error(call,EOPNOTSUPP);
	if(ipcbus_view_type(values)!=IPCBUS_TYPE_ARRAY)return bootmgrd_reply_error(call,EINVAL);
	for(size_t index=0;index<ipcbus_view_count(values);index++){
		ipcbus_view item=ipcbus_view_at(values,index);
		const char*name=ipcbus_view_string(ipcbus_view_get(item,"Name"),NULL);
		size_t length=0;
		const void*data=ipcbus_view_blob(ipcbus_view_get(item,"Data"),&length);
		if((r=bootmgrd_validate_boot_next(state,name,data,length)))
			return bootmgrd_reply_error(call,r);
	}
	r=bootmgrd_efi_set_variables_from_view(state->ops,state->bus,values);
	if(r<0)return bootmgrd_reply_error(call,-r);
	state->rescan=true;
	return 0;
}

static int32_t bootmgrd_on_update_items(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	int result;
	(void)bus;
	if(!ipcbus_peer_in_group(message,BOOTMGRD_BOOT_GID))
		return bootmgrd_reply_error(call,EACCES);
	if(!state->ops->update_items)return bootmgrd_reply_error(call,EOPNOTSUPP);
	result=state->ops->update_items(state->bus,message->value);
	if(result==-ENOTRECOVERABLE)state->rescan=true;
	if(result<0)return bootmgrd_reply_error(call,-result);
	state->rescan=true;
	return 0;
}

static int32_t bootmgrd_on_read_items(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	bootmgrd*state=userdata;
	ipcbus_writer writer;
	int result;
	(void)bus;
	if(!ipcbus_peer_in_group(message,BOOTMGRD_BOOT_GID))
		return bootmgrd_reply_error(call,EACCES);
	if(!state->ops->read_items)return bootmgrd_reply_error(call,EOPNOTSUPP);
	ipcbus_writer_init(&writer,NULL,0);
	result=state->ops->read_items(state->bus,&writer);
	if(result<0)result=bootmgrd_reply_error(call,-result);
	else if(writer.error)result=bootmgrd_reply_error(call,writer.error);
	else result=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
	return result;
}

/* The image returned, or the child died: answer the call that waits. */
static void bootmgrd_boot_done(bootmgrd*state){
	bootmgrd_result result={.error=EIO};
	ssize_t got;
	do got=read(state->child_pipe,&result,sizeof(result));
	while(got<0&&errno==EINTR);
	if(got!=(ssize_t)sizeof(result))result=(bootmgrd_result){.error=EIO};
	close(state->child_pipe);
	state->child_pipe=-1;
	while(waitpid(state->child,NULL,0)<0&&errno==EINTR);
	state->child=0;
	if(bootmgrd_publish_runtimes(state)<0)
		aux_log(AUX_LOG_WARN,"bootmgrd","cannot refresh EFI runtimes: %s",strerror(errno));
	if(result.error)aux_log(AUX_LOG_ERR,"bootmgrd","boot failed: %s",strerror(result.error));
	else aux_log(AUX_LOG_NOTICE,"bootmgrd","image returned EFI_STATUS 0x%016llx",(unsigned long long)result.status);
	if(state->boot_call){
		if(result.error)(void)bootmgrd_reply_error(state->boot_call,result.error);
		else{
			ipcbus_writer writer;
			ipcbus_writer_init(&writer,NULL,0);
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer,"exit_code");
			ipcbus_write_int(&writer,result.exit_code);
			ipcbus_write_key(&writer,"status");
			ipcbus_write_int(&writer,(int64_t)result.status);
			ipcbus_write_map_end(&writer);
			if(writer.error)(void)bootmgrd_reply_error(state->boot_call,writer.error);
			else (void)ipcbus_reply_writer(state->boot_call,0,&writer);
			ipcbus_writer_fini(&writer);
		}
		state->boot_call=NULL;
	}else if(state->autoboot_started){
		state->autoboot_started=false;
		bootmgrd_autoboot_fail(state,result.error?:EIO,
			result.error?strerror(result.error):"the image returned before taking over");
	}
}

int bootmgrd_open(bootmgrd*state,const char*path,const bootmgrd_ops*ops){
	int method,r;
	if(!state||(path&&path[0]!='/')){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));
	state->ops=ops?ops:&bootmgrd_default_ops;
	state->path=path?path:BOOTMGR_BUS_PATH;
	state->entries=state->devices_watch=state->runtimes_watch=state->child_pipe=-1;
	state->config_watch=state->config_method_watch=-1;
	state->runtimes=-1;
	state->devices_seen=-1;
	if((state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_set_mode(state->bus,0500)<0)goto fail;
	if(ipcbus_set_policy(state->bus,state->path,0,-1)<0)goto fail;
	/* Only the boot menu group may start an image; anyone may ask for a scan. */
	if((method=ipcbus_create_method(state->bus,state->path,"Boot",bootmgrd_on_boot,state))<0||
		bootmgrd_restrict(method,0710)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"BootLinux",bootmgrd_on_boot_linux,state
		))<0||
		bootmgrd_restrict_group(method,0710,BOOTMGRD_KEXEC_GID)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"CancelAutoboot",bootmgrd_on_cancel_autoboot,state
		))<0||bootmgrd_restrict(method,0710)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"Rescan",bootmgrd_on_rescan,state
		))<0||
		ipcbus_chmod(method,0511)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"EfiVariables",bootmgrd_on_efi_variables,state
		))<0||
		bootmgrd_restrict(method,0510)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"SetNextBoot",bootmgrd_on_set_next_boot,state
		))<0||
		bootmgrd_restrict(method,0510)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"EfiSetVariable",bootmgrd_on_efi_set_variable,state
		))<0||
		bootmgrd_restrict(method,0510)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"EfiSetVariables",bootmgrd_on_efi_set_variables,state
		))<0||
		ipcbus_chmod(method,0500)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"UpdateItems",bootmgrd_on_update_items,state
		))<0||bootmgrd_restrict(method,0710)<0||
		(method=ipcbus_create_method(
			state->bus,state->path,"ReadItems",bootmgrd_on_read_items,state
		))<0||bootmgrd_restrict(method,0510)<0)goto fail;
	/* A runtime made or destroyed later changes what the menu may use. */
	if((state->runtimes_watch=ipcbus_subscribe(
		state->bus,state->ops->efi,"Changed",bootmgrd_on_efi,state
	))<0)aux_log(AUX_LOG_WARN,"bootmgrd","watch %s Changed: %s",state->ops->efi,strerror(errno));
	if(bootmgrd_publish_runtimes(state)<0)goto fail;
	if(bootmgrd_scan(state)<0){
		aux_log(AUX_LOG_WARN,"bootmgrd","scan: %s",strerror(errno));
		if(state->entries<0&&bootmgrd_publish(state)<0)goto fail;
	}
	if((r=bootmgrd_autoboot_configure(state))!=0){
		aux_log(AUX_LOG_WARN,"bootmgrd","cannot read autoboot configuration: %s",strerror(r));
	}
	/* Without the kernel's count there is no hotplug, only Rescan. */
	if((state->devices_watch=ipcbus_watch_property(
		state->bus,state->ops->devices,BOOTMGRD_DEVICES_NAME,bootmgrd_on_devices,state
	))<0)aux_log(AUX_LOG_WARN,"bootmgrd","watch %s: %s",state->ops->devices,strerror(errno));
	if((state->config_watch=conf_watch(
		state->bus,CONF_NAMESPACE_SYSTEM,bootmgrd_on_config,state
	))<0)aux_log(AUX_LOG_WARN,"bootmgrd","watch system configuration: %s",strerror(errno));
	if((state->config_method_watch=ipcbus_watch_method(
		state->bus,CONF_BUS_PATH,"Get",bootmgrd_on_config,state
	))<0)aux_log(AUX_LOG_WARN,"bootmgrd","watch %s: %s",CONF_BUS_PATH,strerror(errno));
	return 0;
fail:
	{
		int saved=errno;
		bootmgrd_close(state);
		errno=saved;
	}
	return -1;
}

void bootmgrd_close(bootmgrd*state){
	if(!state)return;
	if(state->child>0){
		(void)kill(state->child,SIGTERM);
		while(waitpid(state->child,NULL,0)<0&&errno==EINTR);
	}
	if(state->child_pipe>=0)close(state->child_pipe);
	if(state->bus>=0)(void)ipcbus_destroy(state->bus);
	bootmenu_list_clear(&state->list);
	memset(state,0,sizeof(*state));
	state->bus=state->entries=state->runtimes=state->devices_watch=state->runtimes_watch=state->child_pipe=-1;
	state->config_watch=state->config_method_watch=-1;
}

int bootmgrd_step(bootmgrd*state,int timeout_ms){
	struct pollfd ready[2];
	nfds_t count=1;
	int autoboot_timeout;
	if(!state||state->bus<0){errno=EINVAL;return -1;}
	ready[0]=(struct pollfd){.fd=state->bus,.events=POLLIN};
	if(state->child_pipe>=0)ready[count++]=(struct pollfd){.fd=state->child_pipe,.events=POLLIN};
	if(state->rescan&&state->child<=0)timeout_ms=0;
	autoboot_timeout=bootmgrd_autoboot_timeout(state);
	if(autoboot_timeout>=0&&
		(timeout_ms<0||autoboot_timeout<timeout_ms))timeout_ms=autoboot_timeout;
	/* A signal ends the wait, and the caller sees why. */
	if(poll(ready,count,timeout_ms)<0)return errno==EINTR?0:-1;
	if(ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	if(state->config_watch<0&&(state->rescan||ready[0].revents)){
		state->config_watch=conf_watch(
			state->bus,CONF_NAMESPACE_SYSTEM,bootmgrd_on_config,state
		);
		if(state->config_watch>=0)state->rescan=true;
	}
	if(state->runtimes_watch<0&&(state->runtimes_dirty||ready[0].revents)){
		state->runtimes_watch=ipcbus_subscribe(
			state->bus,state->ops->efi,"Changed",bootmgrd_on_efi,state
		);
		state->runtimes_dirty=true;
	}
	if(state->runtimes_dirty){
		state->runtimes_dirty=false;
		if(bootmgrd_publish_runtimes(state)<0)
			aux_log(AUX_LOG_WARN,"bootmgrd","cannot refresh EFI runtimes: %s",strerror(errno));
	}
	if(count>1&&ready[1].revents)bootmgrd_boot_done(state);
	if(state->rescan&&state->child<=0&&bootmgrd_scan(state)<0)
		aux_log(AUX_LOG_WARN,"bootmgrd","scan: %s",strerror(errno));
	bootmgrd_autoboot_check(state);
	return 0;
}

int bootmgrd_run(bootmgrd*state,volatile sig_atomic_t*stopping){
	while(!*stopping)if(bootmgrd_step(state,-1)<0)return -1;
	return 0;
}
