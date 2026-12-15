/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ipc/uevent.h>
#include<kernel/ns/capable.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include"block-inventory-private.h"

#define BLOCK_PAGE_MAX 64
#define BLOCK_PAGE_BYTES 65536U
#define BLOCK_PATH "/kernel/block"

enum{
	BLK_PROP_NAME,BLK_PROP_DEVICE,BLK_PROP_INSTANCE,BLK_PROP_GENERATION,
	BLK_PROP_CAPABILITIES,BLK_PROP_INFO,BLK_PROP_IDENTITY,BLK_PROP_MEDIA,
	BLK_PROP_STATE,BLK_PROP_STATISTICS,
};

typedef struct block_object{
	uint64_t id,instance,generation;
	char name[FILE_NAME_MAX];
	kobject_bus*bus;
	bool seen;
	struct block_object*next;
}block_object;

static block_object*block_objects;
static mutex block_objects_lock;
static mutex block_raw_write_policy_lock=mutex_initiator("block-raw-write-policy");
static bool block_objects_ready;
#ifdef CONFIG_FULL_SELFTEST
static void(*block_raw_write_test_hook)(void);
void block_raw_write_test_set_hook(void(*hook)(void)){
	block_raw_write_test_hook=hook;
}
#endif
static void block_objects_workfn(work_struct*work);
static DECLARE_WORK(block_objects_work,block_objects_workfn);
#ifdef CONFIG_FULL_SELFTEST
static bool block_objects_test_paused;
static void(*block_objects_test_snapshot_hook_fn)(void);

void block_objects_test_pause(bool pause){
	__atomic_store_n(&block_objects_test_paused,pause,__ATOMIC_RELEASE);
	if(pause)cancel_work_sync(&block_objects_work);
}

void block_objects_test_snapshot_hook(void(*hook)(void)){
	__atomic_store_n(&block_objects_test_snapshot_hook_fn,hook,__ATOMIC_RELEASE);
}
#endif

static bool block_path(char*path,size_t size,const char*name){
	return !kobject_bus_path(path,size,BLOCK_PATH,name);
}

static block_object*block_object_find(uint64_t id){
	for(block_object*object=block_objects;object;object=object->next)
		if(object->id==id)return object;
	return NULL;
}

static int block_record(block_object*object,blk_disk_record*record){
	gendisk*disk=blk_disk_get_by_id(object->id);
	if(!disk)return ENODEV;
	int r=blk_disk_record_get(disk,record);
	blk_disk_put(disk);
	return r;
}

static const char*block_parent_name(const blk_disk_record*records,size_t count,uint64_t id){
	for(size_t i=0;i<count;i++)if(records[i].id==id)return records[i].name;
	return NULL;
}

static void block_guid(const uint8_t*guid,char*out,size_t size){
	static const char hex[]="0123456789abcdef";
	static const uint8_t order[]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
	size_t at=0;
	if(size<37)return;
	for(size_t i=0;i<ARRAY_SIZE(order);i++){
		if(i==4||i==6||i==8||i==10)out[at++]='-';
		out[at++]=hex[guid[order[i]]>>4];
		out[at++]=hex[guid[order[i]]&15];
	}
	out[at]=0;
}

static void block_write_alias(void*priv,const char*alias){
	char path[FILE_PATH_MAX];
	size_t len=strlen(alias);
	if(len+6>sizeof(path))return;
	memcpy(path,"/dev/",5);
	memcpy(path+5,alias,len+1);
	(void)ipcbus_write_string(priv,path);
}

static void block_write_info(ipcbus_writer*w,const blk_disk_record*record,
	const blk_disk_record*records,size_t count){
	char path[IPCBUS_PATH_MAX],parent[IPCBUS_PATH_MAX],guid[40];
	const char*parent_name=record->parent_id?block_parent_name(records,count,record->parent_id):NULL;
	block_path(path,sizeof(path),record->name);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"path");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"device");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"instance");ipcbus_write_int(w,record->id);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,record->name);
	ipcbus_write_key(w,"major");ipcbus_write_int(w,major(record->dev));
	ipcbus_write_key(w,"minor");ipcbus_write_int(w,minor(record->dev));
	ipcbus_write_key(w,"diskseq");ipcbus_write_int(w,record->diskseq);
	ipcbus_write_key(w,"parent");
	if(parent_name&&block_path(parent,sizeof(parent),parent_name))ipcbus_write_string(w,parent);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"partition");
	if(record->partition.scheme!=BLK_PARTITION_NONE)ipcbus_write_int(w,record->partition.number);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"start_bytes");ipcbus_write_int(w,record->start_sector*BLOCK_SECTOR_SIZE);
	ipcbus_write_key(w,"size_bytes");ipcbus_write_int(w,record->capacity*BLOCK_SECTOR_SIZE);
	ipcbus_write_key(w,"logical_block_bytes");ipcbus_write_int(w,record->logical_block_size);
	ipcbus_write_key(w,"physical_block_bytes");ipcbus_write_int(w,record->physical_block_size);
	ipcbus_write_key(w,"read_only");ipcbus_write_bool(w,record->read_only);
	ipcbus_write_key(w,"lun");
	if(record->lun_valid)ipcbus_write_int(w,record->lun);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"write_protected");
	if(record->protection_valid)ipcbus_write_bool(w,record->write_protected);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"boot_lun");
	if(record->boot_lun_valid)ipcbus_write_int(w,record->boot_lun);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"boot_lun_enabled");
	if(record->boot_lun_valid)ipcbus_write_bool(w,record->boot_lun_enabled);
	else ipcbus_write_null(w);
	ipcbus_write_key(w, "ufs_device_descriptor_crc");
	if (record->boot_lun_valid)
		ipcbus_write_int(w, record->ufs_device_descriptor_crc);
	else
		ipcbus_write_null(w);
	ipcbus_write_key(w, "ufs_unit_descriptor_crc");
	if (record->boot_lun_valid)
		ipcbus_write_int(w, record->ufs_unit_descriptor_crc);
	else
		ipcbus_write_null(w);
	ipcbus_write_key(w,"discard_bytes");ipcbus_write_int(w,
		record->max_discard_sectors*BLOCK_SECTOR_SIZE);
	ipcbus_write_key(w,"discard_granularity");ipcbus_write_int(w,
		record->discard_granularity);
	ipcbus_write_key(w,"secure_erase_bytes");ipcbus_write_int(w,
		record->max_secure_erase_sectors*BLOCK_SECTOR_SIZE);
	ipcbus_write_key(w,"secure_erase_granularity");ipcbus_write_int(w,
		record->secure_erase_granularity);
	ipcbus_write_key(w,"removable");ipcbus_write_bool(w,record->removable);
	ipcbus_write_key(w,"uuid");ipcbus_write_null(w);
	ipcbus_write_key(w,"partuuid");
	if(record->partition.scheme==BLK_PARTITION_GPT&&record->partition.unique_guid[0]){
		block_guid(record->partition.unique_guid,guid,sizeof(guid));
		ipcbus_write_string(w,guid);
	}else ipcbus_write_null(w);
	ipcbus_write_key(w,"parttype");
	if(record->partition.scheme==BLK_PARTITION_GPT&&record->partition.type_guid[0]){
		block_guid(record->partition.type_guid,guid,sizeof(guid));
		ipcbus_write_string(w,guid);
	}else ipcbus_write_null(w);
	ipcbus_write_key(w,"label");
	if(record->part_label[0])ipcbus_write_string(w,record->part_label);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"aliases");ipcbus_write_array_begin(w);
	block_links_foreach_alias(record->id,block_write_alias,w);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static void block_write_state(ipcbus_writer*w,const blk_disk_record*record){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"online");ipcbus_write_bool(w,record->media_present);
	ipcbus_write_key(w,"read_only");ipcbus_write_bool(w,record->read_only);
	ipcbus_write_key(w,"media_generation");ipcbus_write_int(w,record->generation);
	ipcbus_write_map_end(w);
}

static void block_write_identity(ipcbus_writer*w,const blk_disk_record*record){
	uint64_t capacity=record->capacity*BLOCK_SECTOR_SIZE;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"diskseq");ipcbus_write_int(w,record->diskseq);
	ipcbus_write_key(w,"capacity_bytes");ipcbus_write_int(w,capacity);
	ipcbus_write_key(w,"start_lba");ipcbus_write_int(w,record->partition.start_lba);
	ipcbus_write_key(w,"size_lba");ipcbus_write_int(w,record->partition.size_lba);
	ipcbus_write_key(w,"partition_number");ipcbus_write_int(w,record->partition.number);
	ipcbus_write_key(w,"logical_block_bytes");ipcbus_write_int(w,
		record->logical_block_size?:BLOCK_SECTOR_SIZE);
	ipcbus_write_key(w,"gpt");ipcbus_write_bool(w,
		record->partition.scheme==BLK_PARTITION_GPT);
	ipcbus_write_key(w,"mbr_disk_signature");ipcbus_write_int(w,
		record->partition.mbr_disk_signature);
	ipcbus_write_key(w,"disk_guid");ipcbus_write_blob(w,
		record->partition.disk_guid,sizeof(record->partition.disk_guid));
	ipcbus_write_key(w,"partition_guid");ipcbus_write_blob(w,
		record->partition.unique_guid,sizeof(record->partition.unique_guid));
	ipcbus_write_map_end(w);
}

static void block_write_media(ipcbus_writer*w,const blk_disk_record*record){
	bool virtio=!strcmp(record->identity.bus,"virtio");
	bool ufs=!record->removable&&record->lun_valid&&record->lun<128;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"supported");ipcbus_write_bool(w,!record->parent_id);
	ipcbus_write_key(w,"virtio");ipcbus_write_bool(w,virtio);
	ipcbus_write_key(w,"ufs");ipcbus_write_bool(w,ufs);
	ipcbus_write_key(w,"lun");ipcbus_write_int(w,record->lun);
	ipcbus_write_key(w,"ufs_device_crc");ipcbus_write_int(w,
		record->ufs_device_descriptor_crc);
	ipcbus_write_key(w,"ufs_unit_crc");ipcbus_write_int(w,
		record->ufs_unit_descriptor_crc);
	ipcbus_write_key(w,"writable_ufs");ipcbus_write_bool(w,ufs&&
		record->protection_valid&&!record->write_protected&&!record->read_only);
	ipcbus_write_map_end(w);
}

int block_object_info(ipcbus_writer*w,const char*name){
	gendisk*disk=blk_disk_get_by_name(name);
	blk_disk_record *records=NULL,record;
	size_t total=0,written=0;
	int r;
	if(!disk)return ENODEV;
	r=blk_disk_record_get(disk,&record);
	blk_disk_put(disk);
	if(r)return r;
	if(!record.media_present)return ENODEV;
	r=blk_registry_snapshot(NULL,0,&written,&total);
	if(!r&&total)r=blk_registry_snapshot(records=malloc(total*sizeof(*records)),
		total,&written,&total);
	if(r){free(records);return r;}
	block_write_info(w,&record,records,written);
	free(records);
	return w->error;
}

int block_object_state(ipcbus_writer*w,const char*name){
	gendisk*disk=blk_disk_get_by_name(name);
	blk_disk_record record;
	int r;
	if(!disk)return ENODEV;
	r=blk_disk_record_get(disk,&record);
	blk_disk_put(disk);
	if(r)return r;
	block_write_state(w,&record);
	return w->error;
}

static void block_write_statistics(ipcbus_writer*w,const blk_disk_record*record){
	uint64_t tick=timer_read_tick(),freq=timer_read_freq();
	uint64_t sample=freq?tick/freq*1000000000ULL+tick%freq*1000000000ULL/freq:0;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,sample);
	ipcbus_write_key(w,"read_bytes");ipcbus_write_int(w,record->read_bytes);
	ipcbus_write_key(w,"write_bytes");ipcbus_write_int(w,record->write_bytes);
	ipcbus_write_key(w,"read_ops");ipcbus_write_int(w,record->read_ops);
	ipcbus_write_key(w,"write_ops");ipcbus_write_int(w,record->write_ops);
	ipcbus_write_key(w,"errors");ipcbus_write_int(w,record->errors);
	ipcbus_write_map_end(w);
}

static void block_object_capabilities(ipcbus_writer*w){
	static const char*const properties[]={
		"Name","Device","Instance","Generation","Capabilities","Info",
		"Identity","Media","State","Statistics",
	};
	static const char*const methods[]={"Rescan","Flush","SetReadOnly","Snapshot",
		"UfsBootLunRead","UfsBootLunWrite","ClaimRange","ReleaseRange",
		"DowngradeRange","UpgradeRange"};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int block_object_read(ipcbus_writer*w,void*data,unsigned int id){
	block_object*object=data;
	blk_disk_record record;
	int r=block_record(object,&record);
	if(r)return r;
	if(id==BLK_PROP_INFO&&!record.media_present)return ENODEV;
	blk_disk_record*records=NULL;
	size_t written=0,total=0;
	if(id==BLK_PROP_INFO){
		r=blk_registry_snapshot(NULL,0,&written,&total);
		if(!r&&total){
			if(!(records=malloc(total*sizeof(*records))))r=ENOMEM;
			else r=blk_registry_snapshot(records,total,&written,&total);
		}
		if(r){free(records);return r;}
	}
	switch(id){
		case BLK_PROP_NAME:ipcbus_write_string(w,record.name);break;
		case BLK_PROP_DEVICE:{
			char path[IPCBUS_PATH_MAX];
			if(!block_path(path,sizeof(path),record.name))r=EINVAL;
			else ipcbus_write_string(w,path);
		}break;
		case BLK_PROP_INSTANCE:ipcbus_write_int(w,object->instance);break;
		case BLK_PROP_GENERATION:ipcbus_write_int(w,__atomic_load_n(&object->generation,__ATOMIC_ACQUIRE));break;
		case BLK_PROP_CAPABILITIES:block_object_capabilities(w);break;
		case BLK_PROP_INFO:block_write_info(w,&record,records,written);break;
		case BLK_PROP_IDENTITY:block_write_identity(w,&record);break;
		case BLK_PROP_MEDIA:block_write_media(w,&record);break;
		case BLK_PROP_STATE:block_write_state(w,&record);break;
		case BLK_PROP_STATISTICS:block_write_statistics(w,&record);break;
		default:r=EINVAL;
	}
	free(records);
	return r?:w->error;
}

static int block_request_instance(
	ipcbus_kcall*call,block_object*object,ipcbus_view*value_out,bool need_value
){
	ipcbus_view request=ipcbus_kcall_request(call);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	int64_t instance;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"instance")&&(!need_value||strcmp(key,"value"))))
			return -EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"instance"),&instance)||instance<0||
		(uint64_t)instance!=object->instance)return -ESTALE;
	if(need_value){
		ipcbus_view value=ipcbus_view_get(request,"value");
		if(!value.at||ipcbus_view_is_null(value))return -EINVAL;
		if(value_out)*value_out=value;
	}else if(value_out)*value_out=(ipcbus_view){0};
	return 0;
}

static int block_object_rescan(ipcbus_kcall*call,void*data){
	block_object*object=data;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	int r=block_request_instance(call,object,NULL,false);
	if(r)return r;
	gendisk*disk=blk_disk_get_by_id(object->id);
	if(!disk)return -ENODEV;
	r=blk_rescan_partitions(disk);
	blk_disk_put(disk);
	if(!r)block_objects_schedule();
	return r?-r:0;
}

static int block_object_flush(ipcbus_kcall*call,void*data){
	block_object*object=data;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	int r=block_request_instance(call,object,NULL,false);
	if(r)return r;
	gendisk*disk=blk_disk_get_by_id(object->id);
	if(!disk)return -ENODEV;
	r=blk_flush(disk);
	blk_disk_put(disk);
	return r?-r:0;
}

static int block_object_set_read_only(ipcbus_kcall*call,void*data){
	block_object*object=data;
	ipcbus_view value;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	int r=block_request_instance(call,object,&value,true);
	if(r)return r;
	bool read_only;
	if(!ipcbus_view_bool(value,&read_only))return -EINVAL;
	gendisk*disk=blk_disk_get_by_id(object->id);
	if(!disk)return -ENODEV;
	r=blk_disk_set_read_only(disk,read_only);
	blk_disk_put(disk);
	if(!r)block_objects_schedule();
	return r?-r:0;
}

static int block_object_ufs_boot_lun_read(ipcbus_kcall*call,void*data){
	block_object*object=data;
	uint8_t value;
	int r=block_request_instance(call,object,NULL,false);
	if(r)return r;
	gendisk*disk=blk_disk_get_by_id(object->id);
	if(!disk)return -ENODEV;
	if(disk->parent||!disk->ops||!disk->ops->boot_lun_read)
		r=ENOTSUP;
	else r=disk->ops->boot_lun_read(disk,&value);
	blk_disk_put(disk);
	if(r)return -r;
	ipcbus_writer reply;
	const void*bytes;
	size_t length;
	ipcbus_writer_init(&reply,NULL,0);
	ipcbus_write_int(&reply,value);
	r=ipcbus_writer_finish(&reply,&bytes,&length);
	if(!r)r=ipcbus_kcall_reply(call,bytes,length);
	ipcbus_writer_fini(&reply);
	return r?-r:0;
}

static int block_object_ufs_boot_lun_write(ipcbus_kcall*call,void*data){
	block_object*object=data;
	ipcbus_view value;
	int r=block_request_instance(call,object,&value,true);
	int64_t number;
	if(r)return r;
	if(!ipcbus_view_int(value,&number)||number<1||number>2)return -EINVAL;
	gendisk*disk=blk_disk_get_by_id(object->id);
	if(!disk)return -ENODEV;
	if(disk->parent||!disk->ops||!disk->ops->boot_lun_write)
		r=ENOTSUP;
	else r=disk->ops->boot_lun_write(disk,(uint8_t)number);
	blk_disk_put(disk);
	return r?-r:0;
}

static int block_range_request(ipcbus_kcall*call,block_object*object,
	bool write_required,int operation){
	ipcbus_view request=ipcbus_kcall_request(call);
	file*fo=NULL;
	gendisk*disk=NULL;
	int64_t start,count;
	int r=0;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"instance")&&strcmp(key,"disk")&&
			strcmp(key,"start")&&strcmp(key,"count")))return EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"instance"),&start) ||
		start<0||(uint64_t)start!=object->instance)return ESTALE;
	if(!ipcbus_view_int(ipcbus_view_get(request,"start"),&start)||start<0)
		return EINVAL;
	if(!ipcbus_view_int(ipcbus_view_get(request,"count"),&count)||count<0)
		return EINVAL;
	fo=ipcbus_kcall_file(call,ipcbus_view_get(request,"disk"));
	if(!fo)return EBADF;
	if(write_required&&!(fo->flags&FILE_WRITE)){r=EBADF;goto out;}
	disk=blk_disk_get_by_id(object->id);
	if(!disk){r=ENODEV;goto out;}
	if(blk_file_disk(fo)!=disk){r=EXDEV;goto out;}
	switch(operation){
	case 0:r=blk_claim_range(disk,fo,(sector_t)start,(sector_t)count);break;
	case 1:r=blk_release_range_checked(disk,fo,(sector_t)start,(sector_t)count);break;
	case 2:r=blk_convert_range(disk,fo,(sector_t)start,(sector_t)count,true);break;
	case 3:r=blk_convert_range(disk,fo,(sector_t)start,(sector_t)count,false);break;
	default:r=EINVAL;break;
	}
out:
	if(disk)blk_disk_put(disk);
	if(fo)file_unref(fo);
	return r;
}

static int block_object_claim_range(ipcbus_kcall*call,void*data){
	int r=block_range_request(call,data,true,0);
	return r?-r:0;
}

static int block_object_release_range(ipcbus_kcall*call,void*data){
	int r=block_range_request(call,data,false,1);
	return r?-r:0;
}

static int block_object_downgrade_range(ipcbus_kcall*call,void*data){
	int r=block_range_request(call,data,true,2);
	return r?-r:0;
}

static int block_object_upgrade_range(ipcbus_kcall*call,void*data){
	int r=block_range_request(call,data,true,3);
	return r?-r:0;
}

static int block_object_snapshot(ipcbus_kcall*call,void*data){
	block_object*object=data;
	ipcbus_type type=ipcbus_view_type(ipcbus_kcall_request(call));
	if(type!=IPCBUS_TYPE_INVALID&&type!=IPCBUS_TYPE_NULL)return -EINVAL;
	blk_disk_record record;
	int r=block_record(object,&record);
	if(r)return -r;
	ipcbus_writer w;
	const void*reply_data;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"info");block_write_info(&w,&record,&record,1);
	ipcbus_write_key(&w,"state");block_write_state(&w,&record);
	ipcbus_write_key(&w,"statistics");block_write_statistics(&w,&record);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&reply_data,&reply_len);
	if(!r)r=ipcbus_kcall_reply(call,reply_data,reply_len);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static const kobject_bus_property block_object_properties[]={
#define PROP(_name,_type,_id) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.get=block_object_read,.lazy=true}
	PROP("Name",STRING,BLK_PROP_NAME),PROP("Device",STRING,BLK_PROP_DEVICE),
	PROP("Instance",INTEGER,BLK_PROP_INSTANCE),PROP("Generation",INTEGER,BLK_PROP_GENERATION),
	PROP("Capabilities",MAP,BLK_PROP_CAPABILITIES),PROP("Info",MAP,BLK_PROP_INFO),
	PROP("Identity",MAP,BLK_PROP_IDENTITY),PROP("Media",MAP,BLK_PROP_MEDIA),
	PROP("State",MAP,BLK_PROP_STATE),PROP("Statistics",MAP,BLK_PROP_STATISTICS),
};
static const kobject_bus_method block_object_methods[]={
	{.name="Rescan",.call=block_object_rescan,.mode=0500,.group=0},
	{.name="Flush",.call=block_object_flush,.mode=0500,.group=0},
	{.name="SetReadOnly",.call=block_object_set_read_only,.mode=0500,.group=0},
	{.name="Snapshot",.call=block_object_snapshot,.mode=0555,.group=0},
	{.name="UfsBootLunRead",.call=block_object_ufs_boot_lun_read,.mode=0500,.group=0},
	{.name="UfsBootLunWrite",.call=block_object_ufs_boot_lun_write,.mode=0500,.group=0},
	{.name="ClaimRange",.call=block_object_claim_range,.mode=0700,.group=0},
	{.name="ReleaseRange",.call=block_object_release_range,.mode=0700,.group=0},
	{.name="DowngradeRange",.call=block_object_downgrade_range,.mode=0700,.group=0},
	{.name="UpgradeRange",.call=block_object_upgrade_range,.mode=0700,.group=0},
};
static const kobject_bus_desc block_object_desc={
	.properties=block_object_properties,.nproperties=ARRAY_SIZE(block_object_properties),
	.methods=block_object_methods,.nmethods=ARRAY_SIZE(block_object_methods),
};

static int block_objects_register(const blk_disk_record*record,uint64_t generation){
	block_object*object=malloc(sizeof(*object));
	if(!object)return ENOMEM;
	memzero(object,sizeof(*object));
	object->id=record->id;
	object->instance=record->id;
	object->generation=generation;
	strlcpy(object->name,record->name,sizeof(object->name));
	char path[IPCBUS_PATH_MAX];
	int r=!block_path(path,sizeof(path),object->name)?EINVAL:
		kobject_bus_register(path,&block_object_desc,object,&object->bus);
	if(r){free(object);return r;}
	object->next=block_objects;
	block_objects=object;
	for(unsigned int id=0;id<ARRAY_SIZE(block_object_properties);id++)
		(void)kobject_bus_update(object->bus,id);
	return 0;
}

static void block_objects_update(block_object*object,uint64_t generation){
	if(__atomic_load_n(&object->generation,__ATOMIC_ACQUIRE)!=generation){
		__atomic_store_n(&object->generation,generation,__ATOMIC_RELEASE);
		for(unsigned int id=0;id<ARRAY_SIZE(block_object_properties);id++)
			(void)kobject_bus_update(object->bus,id);
	}
	object->seen=true;
}

static void block_objects_remove(block_object**slot){
	block_object*object=*slot;
	char path[IPCBUS_PATH_MAX];
	*slot=object->next;
	if(block_path(path,sizeof(path),object->name))
		(void)kernel_uevent("remove",path,"block",object->name,"",object->instance,NULL,0);
	kobject_bus_unregister(object->bus);
	free(object);
}

static void block_objects_reconcile(void){
	blk_disk_record*records=NULL;
	size_t count=0,written=0,total=0;
	uint64_t generation=0;
	int snapshot_error=EAGAIN;
	for(unsigned attempt=0;attempt<4;attempt++){
		generation=blk_registry_generation();
		written=total=0;
		if(blk_registry_snapshot(NULL,0,&written,&total))return;
#ifdef CONFIG_FULL_SELFTEST
		void(*hook)(void)=__atomic_exchange_n(&block_objects_test_snapshot_hook_fn,NULL,__ATOMIC_ACQ_REL);
		if(hook)hook();
#endif
		if(total){
			if(!(records=malloc(total*sizeof(*records))))return;
			snapshot_error=blk_registry_snapshot(records,total,&written,&total);
		}else snapshot_error=0;
		if(!snapshot_error&&generation==blk_registry_generation()){
			count=written;
			break;
		}
		free(records),records=NULL;
		count=0;
	}
	if(snapshot_error||generation!=blk_registry_generation())return;
	mutex_lock_uninterruptible(&block_objects_lock);
	for(block_object*object=block_objects;object;object=object->next)object->seen=false;
	for(size_t i=0;i<count;i++){
		block_object*object=block_object_find(records[i].id);
		if(object)object->seen=true;
	}
	for(block_object**slot=&block_objects;*slot;){
		if((*slot)->seen)slot=&(*slot)->next;
		else block_objects_remove(slot);
	}
	for(size_t i=0;i<count;i++){
		block_object*object=block_object_find(records[i].id);
		bool added=false;
		if(!object){
			int r=block_objects_register(&records[i],generation);
			if(!r){object=block_object_find(records[i].id);added=true;}
			else log_error("block object %s: %s",records[i].name,strerror(r));
		}
		if(object){
			block_objects_update(object,generation);
			char path[IPCBUS_PATH_MAX];
			if(added&&block_path(path,sizeof(path),object->name))
				(void)kernel_uevent("add",path,"block",object->name,"",object->instance,NULL,0);
		}
	}
	mutex_unlock(&block_objects_lock);
	free(records);
	kernel_uevent_flush();
}

void block_objects_flush(void){
	queue_work(system_wq,&block_objects_work);
	flush_work(&block_objects_work);
}

void block_objects_schedule(void){
	queue_work(system_wq,&block_objects_work);
}

static void block_objects_workfn(work_struct*work){
	(void)work;
#ifdef CONFIG_FULL_SELFTEST
	if(__atomic_load_n(&block_objects_test_paused,__ATOMIC_ACQUIRE))return;
#endif
	if(__atomic_load_n(&block_objects_ready,__ATOMIC_ACQUIRE))block_objects_reconcile();
}

static void block_objects_changed(uint64_t generation,uint64_t id,blk_registry_event event){
	(void)generation;
	(void)id;
	(void)event;
	if(__atomic_load_n(&block_objects_ready,__ATOMIC_ACQUIRE))
		queue_work(system_wq,&block_objects_work);
}
REGISTER_BLOCK_OBSERVER(block_objects,block_objects_changed);

typedef struct block_cursor{
	uint64_t generation;
	char id[FILE_NAME_MAX];
	bool set;
	size_t limit;
}block_cursor;

static int block_page_request(ipcbus_kcall*call,block_cursor*cursor){
	ipcbus_view request=ipcbus_kcall_request(call);
	*cursor=(block_cursor){.limit=BLOCK_PAGE_MAX};
	if(ipcbus_view_type(request)==IPCBUS_TYPE_INVALID||ipcbus_view_type(request)==IPCBUS_TYPE_NULL)return 0;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"cursor")&&strcmp(key,"limit")))return -EINVAL;
	}
	ipcbus_view value=ipcbus_view_get(request,"limit");
	if(value.at&&!ipcbus_view_is_null(value)){
		int64_t limit;
		if(!ipcbus_view_int(value,&limit)||limit<1||limit>BLOCK_PAGE_MAX)return -EINVAL;
		cursor->limit=(size_t)limit;
	}
	value=ipcbus_view_get(request,"cursor");
	if(value.at&&!ipcbus_view_is_null(value)){
		int64_t generation;
		if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
		const char*id=ipcbus_view_string(ipcbus_view_get(value,"id"),NULL);
		if(!id||!*id||strlcpy(cursor->id,id,sizeof(cursor->id))>=sizeof(cursor->id)||
			!ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation)||generation<0)
			return -EINVAL;
		cursor->generation=(uint64_t)generation;
		cursor->set=true;
	}
	return 0;
}

static int block_path_order(const void*a,const void*b){
	const blk_disk_record*left=a,*right=b;
	char lpath[IPCBUS_PATH_MAX],rpath[IPCBUS_PATH_MAX];
	block_path(lpath,sizeof(lpath),left->name);
	block_path(rpath,sizeof(rpath),right->name);
	return strcmp(lpath,rpath);
}

static int block_snapshot(blk_disk_record**records,size_t*count,uint64_t*generation){
	for(unsigned int attempt=0;attempt<4;attempt++){
		size_t written=0,total=0;
		uint64_t before=blk_registry_generation();
		int r=blk_registry_snapshot(NULL,0,&written,&total);
		if(r)return r;
		blk_disk_record*items=total?malloc(total*sizeof(*items)):NULL;
		if(total&&!items)return ENOMEM;
		r=blk_registry_snapshot(items,total,&written,&total);
		if(!r&&before==blk_registry_generation()){
			*records=items;*count=written;*generation=before;
			return 0;
		}
		free(items);
		if(r)return r;
	}
	return EAGAIN;
}

static int block_list_page(ipcbus_kcall*call,void*data){
	(void)data;
	block_cursor cursor;
	int r=block_page_request(call,&cursor);
	if(r)return r;
	size_t count;
	uint64_t generation;
	blk_disk_record*records;
	if((r=block_snapshot(&records,&count,&generation)))return -r;
	if(cursor.set&&cursor.generation!=generation){free(records);return -EAGAIN;}
	for(size_t i=1;i<count;i++){
		blk_disk_record item=records[i];
		size_t j=i;
		while(j&&block_path_order(&records[j-1],&item)>0){
			records[j]=records[j-1];
			j--;
		}
		records[j]=item;
	}
	size_t start=0;
	if(cursor.set){
		for(;start<count;start++)if(!strcmp(records[start].name,cursor.id))break;
		if(start==count){free(records);return -EAGAIN;}
		start++;
	}
	ipcbus_writer*out=malloc(sizeof(*out));
	ipcbus_writer*row=malloc(sizeof(*row));
	if(!out||!row){free(row);free(out);free(records);return -ENOMEM;}
	ipcbus_writer_init(out,NULL,0);
	ipcbus_writer_init(row,NULL,0);
	ipcbus_write_map_begin(out);
	ipcbus_write_key(out,"entries");ipcbus_write_array_begin(out);
	size_t written=0;
	for(size_t i=start;i<count;i++){
		const void*value;
		size_t len;
		if(written==cursor.limit)break;
		ipcbus_writer_reset(row);
		block_write_info(row,&records[i],records,count);
		if(ipcbus_writer_finish(row,&value,&len))break;
		if(out->len+len>BLOCK_PAGE_BYTES)break;
		if(ipcbus_write_view(out,ipcbus_view_root(value,len,NULL)))break;
		written++;
	}
	ipcbus_write_array_end(out);
	ipcbus_write_key(out,"generation");ipcbus_write_int(out,generation);
	ipcbus_write_key(out,"next");
	if(start+written<count&&written){
		ipcbus_write_map_begin(out);
		ipcbus_write_key(out,"generation");ipcbus_write_int(out,generation);
		ipcbus_write_key(out,"id");ipcbus_write_string(out,records[start+written-1].name);
		ipcbus_write_map_end(out);
	}else ipcbus_write_null(out);
	ipcbus_write_map_end(out);
	const void*reply_data;
	size_t reply_len;
	r=ipcbus_writer_finish(out,&reply_data,&reply_len);
	if(!r)r=ipcbus_kcall_reply(call,reply_data,reply_len);
	ipcbus_writer_fini(row);
	ipcbus_writer_fini(out);
	free(row);
	free(out);
	free(records);
	return r?-r:(int)written;
}

static int block_root_generation(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;
	(void)priv;
	return ipcbus_write_int(w,blk_registry_generation());
}

static int block_partition_edit(ipcbus_kcall*call,void*data){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*action=ipcbus_view_string(ipcbus_view_get(request,"action"),NULL);
	ipcbus_view path_value=ipcbus_view_get(request,"path");
	const char*path=ipcbus_view_string(path_value,NULL);
	file*fo=ipcbus_kcall_file(call,ipcbus_view_get(request,"disk"));
	gendisk*disk=blk_file_disk(fo);
	char actual[IPCBUS_PATH_MAX];
	int r;
	(void)data;
	if(!disk||disk->parent||!action||(path_value.at&&!path))r=EINVAL;
	else if(path&&(!block_path(actual,sizeof(actual),disk->name)||strcmp(actual,path)))r=EXDEV;
	else if(!strcmp(action,"claim"))r=blk_partition_edit(fo,true);
	else if(!strcmp(action,"release"))r=blk_partition_edit(fo,false);
	else if(!strcmp(action,"rescan")){
		r=blk_rescan_partitions_owner(disk,fo);
		if(!r)block_objects_schedule();
	}else r=EINVAL;
	if(fo)file_unref(fo);
	return r?-r:0;
}

static int block_raw_write_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	bool allowed;
	(void)read;
	(void)priv;
	mutex_lock_uninterruptible(&block_raw_write_policy_lock);
	allowed=blk_raw_write_while_mounted_allowed();
	mutex_unlock(&block_raw_write_policy_lock);
	return ipcbus_write_bool(w,allowed);
}

static int block_raw_write_review(
	ipcbus_kproperty*prop,ipcbus_view value,const ipcbus_sender*sender,void*priv
){
	ipcbus_writer w;
	const void*data;
	size_t len;
	bool allowed;
	int r;
	(void)sender;
	(void)priv;
	if(!ipcbus_view_bool(value,&allowed))return -EINVAL;
	mutex_lock_uninterruptible(&block_raw_write_policy_lock);
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_bool(&w,allowed);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_set(prop,data,len);
	ipcbus_writer_fini(&w);
	if(r)goto out;
#ifdef CONFIG_FULL_SELFTEST
	if(block_raw_write_test_hook)block_raw_write_test_hook();
#endif
	blk_raw_write_set_while_mounted_allowed(allowed);
out:
	mutex_unlock(&block_raw_write_policy_lock);
	if(r)return -r;
	return 1;
}

static void block_objects_init(void){
	ipcbus_kproperty*generation=NULL;
	ipcbus_kproperty*raw_write=NULL;
	ipcbus_kmethod*list_page=NULL,*edit=NULL;
	int r=ipcbus_kproperty_create_lazy(BLOCK_PATH,"Generation",IPCBUS_PROP_READONLY,0444,
		NULL,block_root_generation,NULL,&generation);
	if(!r)r=ipcbus_kproperty_create_lazy(BLOCK_PATH,"AllowRawWriteWhileMounted",
		IPCBUS_PROP_REVIEW,0600,block_raw_write_review,block_raw_write_read,
		NULL,&raw_write);
	if(!r)r=ipcbus_kmethod_create_group(BLOCK_PATH,"BlockListPage",0,0,0555,block_list_page,NULL,&list_page);
	if(!r)r=ipcbus_kmethod_create_group(BLOCK_PATH,"PartitionEdit",0,0,0500,block_partition_edit,NULL,&edit);
	if(r){
		ipcbus_kmethod_destroy(list_page);
		ipcbus_kmethod_destroy(edit);
		ipcbus_kproperty_destroy(raw_write);
		ipcbus_kproperty_destroy(generation);
		log_error("block objects: %s",strerror(r));
		return;
	}
	mutex_init(&block_objects_lock,"block-objects");
	__atomic_store_n(&block_objects_ready,true,__ATOMIC_RELEASE);
	block_objects_schedule();
}
REGISTER_TASK_INIT(block_objects_init);
