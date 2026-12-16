/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device mapper targets: linear (a run of another block device), zero
 * (reads zeroes, discards writes), and default-key metadata encryption.
 */

#include<errno.h>
#include<limits.h>
#include<kernel/fs/filesystem.h>
#include<defines.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/board-serial.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/block.h>
#include<kernel/storage/device-mapper.h>
#include<stdio.h>
#include<kernel/crypt/crypto.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>
#include"dm-internal.h"

typedef struct dm_linear_private{
	char device[FILE_NAME_MAX];
}dm_linear_private;

static void dm_target_error(char*error,size_t error_size,const char*message){
	if(error&&error_size)snprintf(error,error_size,"%s",message?message:"");
}

static int dm_target_format(char*out,size_t size,int length){
	if(!out||!size)return EINVAL;
	if(length<0)return EIO;
	if((size_t)length>=size)return ENOSPC;
	return 0;
}

static int dm_parse_u64(const char*text,uint64_t*out){
	char*end=NULL;
	unsigned long long value;
	if(!text||!text[0]||text[0]=='-'||text[0]=='+')return EINVAL;
	errno=0;
	value=strtoull(text,&end,10);
	if(errno==ERANGE)return EOVERFLOW;
	if(end==text||*end||value>UINT64_MAX)return EINVAL;
	*out=(uint64_t)value;
	return 0;
}

static int dm_hex_digit(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static int dm_parse_partuuid(const char*text,uint8_t output[16]){
	uint8_t standard[16];
	unsigned at=0,index=0;
	if(!text||strlen(text)!=36U)return EINVAL;
	for(;at<36U;at++){
		if(at==8U||at==13U||at==18U||at==23U){
			if(text[at]!='-')return EINVAL;
			continue;
		}
		if(index>=sizeof(standard)*2U||dm_hex_digit(text[at])<0)return EINVAL;
		if(!(index&1U))standard[index/2U]=(uint8_t)dm_hex_digit(text[at])<<4;
		else standard[index/2U]|=(uint8_t)dm_hex_digit(text[at]);
		index++;
	}
	if(index!=sizeof(standard)*2U)return EINVAL;
	output[0]=standard[3],output[1]=standard[2],output[2]=standard[1],output[3]=standard[0];
	output[4]=standard[5],output[5]=standard[4];
	output[6]=standard[7],output[7]=standard[6];
	memcpy(output+8U,standard+8U,8U);
	return 0;
}

static int dm_lookup_partuuid(const char*text,gendisk**out){
	blk_disk_record*records=NULL;
	uint8_t uuid[16];
	size_t written=0,total=0;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if((r=dm_parse_partuuid(text,uuid))!=0)return r;
	if((r=blk_registry_snapshot(NULL,0,&written,&total))!=0)return r;
	if(total>SIZE_MAX/sizeof(*records))return EOVERFLOW;
	if(total&&!(records=malloc(total*sizeof(*records))))return ENOMEM;
	if((r=blk_registry_snapshot(records,total,&written,&total))!=0){
		free(records);
		return r;
	}
	for(size_t index=0;index<written;index++){
		blk_disk_record*record=&records[index];
		if(record->partition.scheme!=BLK_PARTITION_GPT||
			memcmp(record->partition.unique_guid,uuid,sizeof(uuid)))continue;
		*out=blk_disk_get_by_id(record->id);
		if(*out){
			free(records);
			return 0;
		}
	}
	free(records);
	return ENXIO;
}

static int dm_lookup_device(const char*text,gendisk**out){
	const char*separator;
	uint64_t major_no,minor_no;
	char major_text[32];
	char name[FILE_NAME_MAX];
	size_t major_length;
	int r;
	if(!text||!text[0]||!out)return EINVAL;
	*out=NULL;
	if(!strncmp(text,"PARTLABEL=",10U)){
		char active[FILE_NAME_MAX],alternate[FILE_NAME_MAX];
		if(!text[10])return EINVAL;
		*out=blk_disk_get_by_partlabel(text+10U);
		if(*out)return 0;
		if((r=blk_partlabel_slot_candidates(
			text+10U,active,sizeof(active),alternate,sizeof(alternate)))!=0)return r;
		*out=blk_disk_get_by_partlabel(active);
		if(*out)return 0;
		*out=blk_disk_get_by_partlabel(alternate);
		return *out?0:ENXIO;
	}
	if(!strncmp(text,"PARTUUID=",9U))return dm_lookup_partuuid(text+9U,out);
	if(!strncmp(text,"/dev/",5U)){
		if(!text[5]||strchr(text+5,'/'))return EINVAL;
		if(strlen(text+5U)>=sizeof(name))return ENAMETOOLONG;
		strlcpy(name,text+5U,sizeof(name));
		*out=blk_disk_get_by_name(name);
		return *out?0:ENXIO;
	}
	separator=strchr(text,':');
	if(separator){
		if(separator==text||!separator[1]||strchr(separator+1,':'))return EINVAL;
		major_length=(size_t)(separator-text);
		if(major_length>=sizeof(major_text))return ERANGE;
		memcpy(major_text,text,major_length);
		major_text[major_length]=0;
		if((r=dm_parse_u64(major_text,&major_no))!=0)return r;
		if((r=dm_parse_u64(separator+1U,&minor_no))!=0)return r;
		if(major_no>UINT_MAX||minor_no>UINT_MAX)return ERANGE;
		*out=blk_disk_get_by_dev(makedev((unsigned)major_no,(unsigned)minor_no));
		return *out?0:ENXIO;
	}
	return EINVAL;
}

static int linear_ctr(dm_target*target,unsigned argc,char**argv,char*error,size_t error_size){
	dm_linear_private*private;
	gendisk*device=NULL;
	uint64_t offset;
	int r;
	if(argc!=2U){
		dm_target_error(error,error_size,"linear target needs a device and offset");
		return EINVAL;
	}
	if((r=dm_parse_u64(argv[1],&offset))!=0){
		dm_target_error(error,error_size,"invalid linear offset");
		return r;
	}
	if((r=dm_lookup_device(argv[0],&device))!=0){
		dm_target_error(error,error_size,"linear device is unavailable");
		return r;
	}
	if(offset>device->capacity||target->length>device->capacity-offset){
		blk_disk_put(device);
		dm_target_error(error,error_size,"linear range exceeds device");
		return ERANGE;
	}
	if(strlen(argv[0])>=FILE_NAME_MAX){
		blk_disk_put(device);
		dm_target_error(error,error_size,"linear device name is too long");
		return ENAMETOOLONG;
	}
	if(!(private=zalloc(sizeof(*private)))){
		blk_disk_put(device);
		return ENOMEM;
	}
	strlcpy(private->device,argv[0],sizeof(private->device));
	target->device=device;
	target->offset=(sector_t)offset;
	target->private=private;
	return 0;
}

static int linear_status(dm_target*target,char*out,size_t size){
	int length;
	if(!target||!out||!size)return EINVAL;
	length=snprintf(out,size,"0 %"FMT_U64,target->length);
	return dm_target_format(out,size,length);
}

static int linear_table(dm_target*target,char*out,size_t size){
	const dm_linear_private*private;
	const char*device;
	int length;
	if(!target||!out||!size||!target->device)return EINVAL;
	private=target->private;
	device=private&&private->device[0]?private->device:target->device->name;
	length=snprintf(out,size,"%"FMT_U64" %"FMT_U64" linear %s %"FMT_U64,
		target->start,target->length,device,target->offset);
	return dm_target_format(out,size,length);
}

#ifdef CONFIG_FULL_SELFTEST
static unsigned dm_test_keys_created,dm_test_keys_freed,dm_test_keys_zeroed;

void dm_default_key_test_key_created(void){
	dm_test_keys_created++;
}

void dm_default_key_test_key_stats(unsigned*created,unsigned*freed,unsigned*zeroed){
	if(created)*created=dm_test_keys_created;
	if(freed)*freed=dm_test_keys_freed;
	if(zeroed)*zeroed=dm_test_keys_zeroed;
}

void dm_default_key_test_key_stats_reset(void){
	dm_test_keys_created=dm_test_keys_freed=dm_test_keys_zeroed=0;
}
#endif

void dm_default_key_key_free(blk_crypto_key**key){
	if(!key||!*key)return;
	crypto_memzero(*key,sizeof(**key));
	free(*key);
	*key=NULL;
#ifdef CONFIG_FULL_SELFTEST
	dm_test_keys_freed++;
	dm_test_keys_zeroed++;
#endif
}

static int dm_skip_software_io(dm_target*target,bio*parent,sector_t sector,
	void*data,size_t bytes,size_t bio_offset,uint32_t flags,void*owner);
static int dm_submit_child(
	dm_target*target,bio*parent,bio_op op,sector_t sector,void*data,size_t bytes,
	const bio_crypt_ctx*source,size_t advance,uint32_t crypt_flags,void*owner
);
static int dm_default_key_dun(const dm_target*target,sector_t sector,uint64_t*dun);

static int dm_default_key_hardware_io(
	dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes
){
	bio_crypt_ctx context={.bc_key=target->crypto_key};
	int r;
	if(unlikely(!target->crypto_profile||!target->crypto_key))return ENODEV;
	if(!target->default_key.wrapped_key&&
		unlikely(!blk_crypto_keyslot_matches(target->crypto_keyslot,target->crypto_profile,
			target->crypto_key)))return ENODEV;
	if((r=dm_default_key_dun(target,sector,&context.bc_dun[0]))!=0)return r;
	return dm_submit_child(target,parent,parent->op,sector,data,bytes,&context,0,0,NULL);
}

static int dm_submit_child(
	dm_target*target,bio*parent,bio_op op,sector_t sector,void*data,size_t bytes,
	const bio_crypt_ctx*source,size_t advance,uint32_t crypt_flags,void*owner
){
	bio_vec vec={.data=data,.len=bytes};
	bio_crypt_ctx context;
	bio child={
		.disk=target?target->device:NULL,
		.sector=0,
		.op=op,
		.vecs=&vec,
		.vec_count=1,
		.bytes=bytes,
		.crypt_flags=crypt_flags,
		.holder=parent?parent->holder:NULL,
		.raw_write_unprotected=parent&&parent->raw_write_unprotected,
		.crypt_default_key_owner=owner,
	};
	sector_t physical;
	int r;
	if(unlikely(!target||!parent||!target->device||!data||!bytes))RET(EINVAL);
	if(unlikely(target->offset>UINT64_MAX-sector))return EOVERFLOW;
	physical=target->offset+sector;
	if(source){
		context=*source;
		if(unlikely((r=bio_crypt_ctx_advance(&context,advance))!=0))return r;
		child.crypt_ctx=&context;
	}
	child.sector=physical;
	return submit_bio_wait(&child);
}

static int linear_io(dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset){
	if(unlikely(!parent||(parent->op!=BIO_READ&&parent->op!=BIO_WRITE)))return EINVAL;
	if(parent->crypt_ctx&&(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)&&
		!target->device->queue->crypto_passthrough&&!target->device->queue->crypto_profile)
		return dm_skip_software_io(target,parent,sector,data,bytes,bio_offset,
			parent->crypt_flags,parent->crypt_default_key_owner);
	return dm_submit_child(target,parent,parent->op,sector,data,bytes,parent->crypt_ctx,
		bio_offset,parent->crypt_flags,parent->crypt_default_key_owner);
}

static int linear_flush(dm_target*target){
	return blk_flush(target->device);
}

static bool linear_flush_supported(dm_target*target){
	return target->device&&blk_flush_supported(target->device);
}

static int linear_release(dm_target*target){
	free(target->private);
	target->private=NULL;
	if(target->device)blk_disk_put(target->device);
	target->device=NULL;
	/* Last: the file may be all that keeps the mount, and with it the disk, alive. */
	file_read_guard_release(target->pinned_guard);
	target->pinned_guard=NULL;
	return 0;
}

const dm_target_type dm_linear_target={
	.name="linear",
	.ctr=linear_ctr,
	.status=linear_status,
	.table=linear_table,
	.io=linear_io,
	.flush=linear_flush,
	.flush_supported=linear_flush_supported,
	.release=linear_release,
};

static int zero_io(dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset){
	(void)target,(void)sector,(void)bio_offset;
	if(parent&&(parent->crypt_ctx||parent->crypt_flags))return ENOTSUP;
	if(unlikely(!parent))return EINVAL;
	if(parent->op==BIO_READ)memset(data,0,bytes);
	return parent->op==BIO_READ||parent->op==BIO_WRITE?0:EINVAL;
}

static int zero_ctr(dm_target*target,unsigned argc,char**argv,char*error,size_t error_size){
	(void)target,(void)argv;
	if(argc){
		dm_target_error(error,error_size,"zero target takes no arguments");
		return EINVAL;
	}
	return 0;
}

static int zero_status(dm_target*target,char*out,size_t size){
	int length;
	if(!target||!out||!size)return EINVAL;
	length=snprintf(out,size,"0 %"FMT_U64,target->length);
	return dm_target_format(out,size,length);
}

static int zero_table(dm_target*target,char*out,size_t size){
	int length;
	if(!target||!out||!size)return EINVAL;
	length=snprintf(out,size,"%"FMT_U64" %"FMT_U64" zero",target->start,target->length);
	return dm_target_format(out,size,length);
}

static bool zero_flush_supported(dm_target*target){
	(void)target;
	return true;
}

const dm_target_type dm_zero_target={
	.name="zero",
	.ctr=zero_ctr,
	.status=zero_status,
	.table=zero_table,
	.io=zero_io,
	.flush_supported=zero_flush_supported,
};

REGISTER_DM_TARGET(linear,dm_linear_target);
REGISTER_DM_TARGET(zero,dm_zero_target);

const dm_target_type*dm_target_type_lookup(const char*name){
	if(!name||!name[0])return NULL;
	FOREACH_INITDATA(INITDATA_DM_TARGET,item){
		const dm_target_type*type=item.data?item.data->value:NULL;
		if(type&&type->name&&!strcmp(type->name,name))return type;
	}
	return NULL;
}

static bool dm_target_space(char value){
	return value==' '||value=='\t'||value=='\n'||value=='\r'||value=='\f'||value=='\v';
}

int dm_target_from_string(
	sector_t start,sector_t length,const char*type,const char*args,dm_target*out
){
	const dm_target_type*target_type;
	char*buffer,*argv[DM_TARGET_MAX_ARGS];
	char*cursor;
	unsigned argc=0;
	int r;
	if(!out)return EINVAL;
	memzero(out,sizeof(*out));
	if(!type||!type[0]||!length)return EINVAL;
	if(start>UINT64_MAX-length)return EOVERFLOW;
	if(!args)args="";
	if(strnlen(args,DM_MAX_STR_SIZE)>=DM_MAX_STR_SIZE)return E2BIG;
	target_type=dm_target_type_lookup(type);
	if(!target_type||!target_type->io)return EINVAL;
	if(!(buffer=malloc(DM_MAX_STR_SIZE)))return ENOMEM;
	memcpy(buffer,args,strlen(args)+1U);
	cursor=buffer;
	while(*cursor){
		while(*cursor&&dm_target_space(*cursor))cursor++;
		if(!*cursor)break;
		if(argc==ARRAY_SIZE(argv)){
			free(buffer);
			return E2BIG;
		}
		argv[argc++]=cursor;
		while(*cursor&&!dm_target_space(*cursor))cursor++;
		if(*cursor)*cursor++=0;
	}
	out->start=start,out->length=length,out->type=target_type;
	r=target_type->ctr?target_type->ctr(out,argc,argv,NULL,0):argc?EINVAL:0;
	free(buffer);
	if(r){
		if(target_type->release)target_type->release(out);
		memzero(out,sizeof(*out));
	}
	return r;
}

static bool dm_power_of_two(unsigned value){
	return value&&!(value&(value-1U));
}

static bool dm_default_key_sector_size(unsigned value){
	return value==512U||value==1024U||value==2048U||value==4096U;
}

static bool dm_default_key_type_valid(const dm_default_key_params*params,const blk_crypto_key*key){
	const blk_crypto_config*config;
	if(!params||!key)return false;
	if(!dm_default_key_sector_size(params->sector_size))return false;
	config=&key->crypto_cfg;
	if(config->crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||
		config->data_unit_size!=params->sector_size||!config->dun_bytes||config->dun_bytes>16||
		!dm_power_of_two(config->data_unit_size))return false;
	if(params->wrapped_key){
		return config->key_type==BLK_CRYPTO_KEY_TYPE_HW_WRAPPED&&
			key->size>=32&&key->size<=BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE;
	}
	return config->key_type==BLK_CRYPTO_KEY_TYPE_RAW&&key->size==BLK_CRYPTO_MAX_RAW_KEY_SIZE;
}

static int dm_default_key_dun(const dm_target*target,sector_t sector,uint64_t*dun){
	const dm_default_key_params*params;
	uint64_t sectors,unit;
	if(unlikely(!target||!dun))RET(EINVAL);
	params=&target->default_key;
	if(unlikely(!params->sector_size||params->sector_size%BLOCK_SECTOR_SIZE))return EINVAL;
	if(unlikely(sector>UINT64_MAX-params->iv_offset))return ERANGE;
	sectors=params->iv_offset+sector;
	unit=params->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(sectors%unit))return EINVAL;
	sectors/=unit;
	if(unlikely(params->dun_start>UINT64_MAX-sectors))return ERANGE;
	*dun=params->dun_start+sectors;
	if(target->crypto_key->crypto_cfg.dun_bytes<sizeof(uint64_t)&&
		(*dun>>(target->crypto_key->crypto_cfg.dun_bytes*8U)))return ERANGE;
	return 0;
}

static void dm_default_key_iv(uint8_t iv[BLK_CRYPTO_MAX_IV_SIZE],uint64_t dun){
	memzero(iv,BLK_CRYPTO_MAX_IV_SIZE);
	for(unsigned index=0;index<sizeof(dun);index++)iv[index]=(uint8_t)(dun>>(index*8U));
}

static int dm_default_key_software_crypt(
	const dm_target*target,void*data,size_t bytes,sector_t sector,bool encrypt
){
	const blk_crypto_key*key=target->crypto_key;
	unsigned unit=target->default_key.sector_size;
	uint64_t dun;
	int r;
	if(unlikely((r=dm_default_key_dun(target,sector,&dun))!=0))return r;
	for(size_t offset=0;offset<bytes;offset+=unit){
		uint8_t iv[BLK_CRYPTO_MAX_IV_SIZE];
		crypto_request request={
			.algorithm=CRYPTO_ALGORITHM_AES_XTS,
			.encrypt=encrypt,
			.key=key->bytes,
			.key_length=key->size,
			.iv=iv,
			.iv_length=CRYPTO_AES_BLOCK_SIZE,
			.src=(uint8_t*)data+offset,
			.dst=(uint8_t*)data+offset,
			.length=unit,
		};
		if(unlikely(offset/unit>UINT64_MAX-dun))return ERANGE;
		dm_default_key_iv(iv,dun+offset/unit);
		r=crypto_submit_provider("software-aes",&request);
		crypto_memzero(iv,sizeof(iv));
		if(r)return r;
	}
	return 0;
}

static int dm_default_key_software_io(
	dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes
){
	uint8_t*buffer;
	int r;
	if(unlikely(!parent||!data||!bytes))RET(EINVAL);
	if(unlikely(sector%(target->default_key.sector_size/BLOCK_SECTOR_SIZE)||
		bytes%target->default_key.sector_size))return EINVAL;
	if(unlikely(sector>target->length||bytes/BLOCK_SECTOR_SIZE>target->length-sector))return EIO;
	if(unlikely(target->offset>UINT64_MAX-sector))return EOVERFLOW;
	if(unlikely(!(buffer=malloc(bytes))))return ENOMEM;
	if(parent->op==BIO_WRITE)memcpy(buffer,data,bytes),r=0;
	else if(parent->op==BIO_READ)r=dm_submit_child(target,parent,BIO_READ,sector,buffer,bytes,NULL,0,
		BIO_CRYPT_DEFAULT_KEY_CONSUMED,target);
	else r=EINVAL;
	if(!r)r=dm_default_key_software_crypt(target,buffer,bytes,sector,parent->op==BIO_WRITE);
	if(!r&&parent->op==BIO_READ)memcpy(data,buffer,bytes);
	else if(!r&&parent->op==BIO_WRITE)r=dm_submit_child(target,parent,BIO_WRITE,sector,buffer,bytes,NULL,0,
		BIO_CRYPT_DEFAULT_KEY_CONSUMED,target);
	crypto_memzero(buffer,bytes);
	free(buffer);
	return r;
}

static int dm_skip_software_io(dm_target*target,bio*parent,sector_t sector,
	void*data,size_t bytes,size_t bio_offset,uint32_t flags,void*owner){
	bio_crypt_ctx context=*parent->crypt_ctx;
	const blk_crypto_key*key=context.bc_key;
	unsigned unit=key->crypto_cfg.data_unit_size;
	uint8_t*buffer;
	int r;
	if(key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_RAW||key->size!=BLK_CRYPTO_MAX_RAW_KEY_SIZE||
		key->crypto_cfg.crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||!unit||bytes%unit)return ENOTSUP;
	if((r=bio_crypt_ctx_advance(&context,bio_offset))!=0)return r;
	if(!(buffer=malloc(bytes)))return ENOMEM;
	if(parent->op==BIO_WRITE)memcpy(buffer,data,bytes),r=0;
	else r=dm_submit_child(target,parent,BIO_READ,sector,buffer,bytes,NULL,0,flags,owner);
	for(size_t offset=0;!r&&offset<bytes;offset+=unit){
		uint8_t iv[CRYPTO_AES_BLOCK_SIZE];
		crypto_request request={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=parent->op==BIO_WRITE,
			.key=key->bytes,.key_length=key->size,.iv=iv,.iv_length=sizeof(iv),
			.src=buffer+offset,.dst=buffer+offset,.length=unit};
		for(unsigned index=0;index<sizeof(iv);index++)
			iv[index]=(uint8_t)(context.bc_dun[index/8]>>((index%8)*8));
		r=crypto_submit_provider("software-aes",&request);
		crypto_memzero(iv,sizeof(iv));
		if(!r&&offset+unit<bytes)r=bio_crypt_ctx_advance(&context,unit);
	}
	if(!r&&parent->op==BIO_READ)memcpy(data,buffer,bytes);
	else if(!r)r=dm_submit_child(target,parent,BIO_WRITE,sector,buffer,bytes,NULL,0,flags,owner);
	crypto_memzero(buffer,bytes);
	free(buffer);
	return r;
}

int dm_default_key_check_length(const dm_target*target,sector_t length){
	uint64_t dun,ratio;
	if(!target||!target->device||!target->crypto_key||!length)return EINVAL;
	ratio=target->default_key.sector_size/BLOCK_SECTOR_SIZE;
	if(!ratio||length%ratio)return EINVAL;
	if(target->offset>target->device->capacity||length>target->device->capacity-target->offset)return ERANGE;
	return dm_default_key_dun(target,length-ratio,&dun);
}

static int dm_default_key_skip_io(
	dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset
){
	bio_crypt_ctx context;
	uint32_t flags;
	int r;
	if(unlikely(!target->default_key.skip))return EEXIST;
	if(unlikely(!parent->crypt_ctx))return EINVAL;
	if(unlikely(!bio_crypt_fscrypt_inode(parent)))return EINVAL;
	if(unlikely(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED&&
		parent->crypt_default_key_owner!=target))return EEXIST;
	if(unlikely(!(parent->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY)&&
		!(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)))return EEXIST;
	if(unlikely(bio_crypt_ctx_advance(parent->crypt_ctx,0)!=0))return EINVAL;
	if(!target->device->queue->crypto_passthrough&&!target->device->queue->crypto_profile)
		r=dm_skip_software_io(target,parent,sector,data,bytes,bio_offset,
			BIO_CRYPT_DEFAULT_KEY_CONSUMED,target);
	else{
		context=*parent->crypt_ctx;
		flags=(parent->crypt_flags|BIO_CRYPT_DEFAULT_KEY_CONSUMED)&~BIO_CRYPT_SKIP_DEFAULT_KEY;
		r=dm_submit_child(target,parent,parent->op,sector,data,bytes,&context,bio_offset,flags,target);
	}
	if(!r){
		parent->crypt_flags=(parent->crypt_flags|BIO_CRYPT_DEFAULT_KEY_CONSUMED)&
			~BIO_CRYPT_SKIP_DEFAULT_KEY;
		parent->crypt_default_key_owner=target;
	}
	return r;
}

static int default_key_io(dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset){
	if(unlikely(!target||!parent||!data||!bytes))return EINVAL;
	if(unlikely(parent->op!=BIO_READ&&parent->op!=BIO_WRITE))return EINVAL;
	if(unlikely(sector%(target->block_size/BLOCK_SECTOR_SIZE)||bytes%target->block_size))return EINVAL;
	if(unlikely(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED&&
		parent->crypt_default_key_owner!=target))return EEXIST;
	if(parent->crypt_ctx){
		if(!(parent->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY)&&
			(!(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)||
				parent->crypt_default_key_owner!=target))return EEXIST;
		return dm_default_key_skip_io(target,parent,sector,data,bytes,bio_offset);
	}
	if(unlikely(parent->crypt_flags&BIO_CRYPT_RAW_VIEW))
		return dm_submit_child(target,parent,parent->op,sector,data,bytes,NULL,0,
			BIO_CRYPT_RAW_VIEW,NULL);
	if(unlikely(parent->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY))return EINVAL;
	if(target->crypto_profile)return dm_default_key_hardware_io(target,parent,sector,data,bytes);
	return dm_default_key_software_io(target,parent,sector,data,bytes);
}

static int default_key_flush(dm_target*target){
	return blk_flush(target->device);
}

static bool default_key_flush_supported(dm_target*target){
	return target->device&&blk_flush_supported(target->device);
}

static int default_key_evict(dm_target*target){
	if(!target->crypto_profile||!target->crypto_key||!target->default_key.wrapped_key)return 0;
	return blk_crypto_evict_key_sync(target->crypto_profile,target->crypto_key);
}

static int default_key_prepare_release(dm_target*target){
	return default_key_evict(target);
}

static int default_key_release(dm_target*target){
	blk_crypto_keyslot*slot=target->crypto_keyslot;
	if(slot){
		blk_crypto_put_keyslot(slot);
		if(blk_crypto_evict_key(target->crypto_profile,target->crypto_key)&&
			target->owned_crypto_key&&
			!blk_crypto_keyslot_take_ownership(slot,target->owned_crypto_key))
			target->owned_crypto_key=NULL;
	}
	target->crypto_keyslot=NULL;
	if(target->device)blk_disk_put(target->device);
	target->device=NULL;
#ifdef CONFIG_FULL_SELFTEST
	if(target->owned_crypto_key&&!target->default_key.wrapped_key)
		blk_crypto_test_note_zeroized();
#endif
	dm_default_key_key_free(&target->owned_crypto_key);
	target->crypto_key=NULL;
	target->crypto_profile=NULL;
	return 0;
}

int dm_target_default_key_transfer(dm_target*target,dm_default_key_binding*binding){
	if(!target||!binding)return EINVAL;
	binding->key=target->crypto_key;
	binding->owned_key=target->owned_crypto_key;
	target->owned_crypto_key=NULL;
	target->crypto_key=NULL;
	target->crypto_profile=NULL;
	if(target->device)blk_disk_put(target->device);
	target->device=NULL;
	return 0;
}

const dm_target_type dm_default_key_target={
	.name="default-key",
	.io=default_key_io,
	.flush=default_key_flush,
	.flush_supported=default_key_flush_supported,
	.prepare_release=default_key_prepare_release,
	.release=default_key_release,
};

int dm_target_linear(dm_target*target,sector_t start,sector_t length,gendisk*device,sector_t offset){
	dm_linear_private*private;
	if(!target||!device||!length)return EINVAL;
	if(offset>device->capacity||length>device->capacity-offset)return ERANGE;
	if(!(private=zalloc(sizeof(*private))))return ENOMEM;
	strlcpy(private->device,device->name,sizeof(private->device));
	*target=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_linear_target,
		.device=device,
		.offset=offset,
		.private=private,
	};
	return 0;
}

void dm_target_zero(dm_target*target,sector_t start,sector_t length){
	if(!target)return;
	*target=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_zero_target,
	};
}

int dm_target_default_key(dm_target*target,sector_t start,sector_t length,
	gendisk*device,sector_t offset,const dm_default_key_params*params,
	const blk_crypto_key*key){
	uint64_t ratio;
	dm_target candidate;
	bio_crypt_ctx context={.bc_key=key};
	int r;
	if(unlikely(!target||!device||!device->queue||!params||!key||!length))return EINVAL;
	if(unlikely(offset>device->capacity||length>device->capacity-offset))return ERANGE;
	if(unlikely(!dm_default_key_type_valid(params,key)))return EINVAL;
	if(unlikely(device->logical_block_size&&
		params->sector_size%device->logical_block_size))return ENOTSUP;
	if(unlikely(bio_crypt_ctx_advance(&context,0)!=0))return EINVAL;
	ratio=params->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(!ratio||params->iv_offset%ratio||start%ratio||length%ratio||offset%ratio))return EINVAL;
	candidate=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_default_key_target,
		.device=device,
		.offset=offset,
		.block_size=params->sector_size,
		.crypto_key=key,
		.default_key=*params,
	};
	if((r=dm_default_key_check_length(&candidate,length))!=0)return r;
	if(params->wrapped_key){
		blk_crypto_key*owned;
		if(dm_disk_is_default_key(device))return EEXIST;
		if(unlikely(!device->queue->crypto_profile))return ENOTSUP;
		if(!blk_crypto_config_supported(device->queue->crypto_profile,&key->crypto_cfg))return ENOTSUP;
		if(unlikely(!(owned=malloc(sizeof(*owned)))))return ENOMEM;
		*owned=*key;
		dm_default_key_test_key_created();
		candidate.crypto_key=owned;
		candidate.owned_crypto_key=owned;
		candidate.crypto_profile=device->queue->crypto_profile;
	}else if(device->queue->crypto_profile){
		candidate.crypto_profile=device->queue->crypto_profile;
		r=blk_crypto_get_keyslot(candidate.crypto_profile,key,&candidate.crypto_keyslot);
		if(r)return r;
		if(!candidate.crypto_keyslot)return ENOTSUP;
	}
	*target=candidate;
	return 0;
}
