/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<writer.h>
#include<install/block-target.h>
#include<errno.h>
#include<stdio.h>
#include<fcntl.h>
#include<mbedtls/constant_time.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<unistd.h>

#define WRITER_CHUNK (1024U*1024U)
#define WRITER_TEMP "/tmp/install-writer.XXXXXX"

typedef struct writer_source{
	int fd;
	bool temporary;
	uint64_t length;
	install_stream_measurement measurement;
}writer_source;

static install_writer_status status_from_errno(int error){
	if(error==ENOMEM||error==ENOSPC)return INSTALL_WRITER_STORAGE;
	if(error==EINVAL||error==EOVERFLOW)return INSTALL_WRITER_INVALID;
	if(error==EROFS||error==EPERM||error==EACCES)return INSTALL_WRITER_POLICY;
	return INSTALL_WRITER_TARGET;
}

static int read_full_at(int fd,void*buffer,size_t length,uint64_t offset){
	uint8_t*at=buffer;
	size_t done=0;
	if(offset>(uint64_t)INT64_MAX||length>(uint64_t)INT64_MAX-offset){
		errno=EOVERFLOW;
		return -1;
	}
	while(done<length){
		ssize_t got=pread(fd,at+done,length-done,(off_t)(offset+done));
		if(got<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(!got){errno=EIO;return -1;}
		done+=(size_t)got;
	}
	return 0;
}

static int write_full_at(int fd,const void*buffer,size_t length,uint64_t offset){
	const uint8_t*at=buffer;
	size_t done=0;
	if(offset>(uint64_t)INT64_MAX||length>(uint64_t)INT64_MAX-offset){
		errno=EOVERFLOW;
		return -1;
	}
	while(done<length){
		ssize_t put=pwrite(fd,at+done,length-done,(off_t)(offset+done));
		if(put<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(!put){errno=EIO;return -1;}
		done+=(size_t)put;
	}
	return 0;
}


#ifdef INSTALL_WRITER_TEST_UNALLOCATED
#define GPT_HEADER_SIZE 92U
#define GPT_HEADER_MAX 4096U
#define GPT_ENTRY_MIN 128U
#define GPT_ENTRIES_MAX (1024U*1024U)

typedef struct gpt_view{
	uint8_t disk_guid[16];
	uint64_t current_lba;
	uint64_t backup_lba;
	uint64_t first_usable;
	uint64_t last_usable;
	uint64_t entries_lba;
	uint32_t num_entries;
	uint32_t entry_size;
	uint32_t entries_crc;
	uint8_t *entry_data;
	size_t entries_bytes;
}gpt_view;

static uint32_t gpt_le32(const uint8_t*p){
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

static uint64_t gpt_le64(const uint8_t*p){
	return (uint64_t)gpt_le32(p)|(uint64_t)gpt_le32(p+4)<<32;
}

static uint32_t gpt_crc32(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint32_t crc=0xffffffffU;
	for(size_t i=0;i<length;i++){
		crc^=bytes[i];
		for(unsigned bit=0;bit<8;bit++)
			crc=(crc>>1)^(0xedb88320U&(uint32_t)-(int32_t)(crc&1U));
	}
	return ~crc;
}

static int gpt_fail(char*message,size_t size,const char*why){
	if(message&&size)snprintf(message,size,"%s",why);
	return -EINVAL;
}

static void gpt_view_free(gpt_view*view){
	if(view){free(view->entry_data);view->entry_data=NULL;}
}

static int gpt_read_view(int fd,unsigned block,uint64_t lba,uint64_t total_sectors,gpt_view*view,
	char*message,size_t message_size
){
	uint8_t *head=NULL;
	size_t header_size;
	uint32_t stored_crc,crc;
	uint64_t entries_need;
	ssize_t got;
	int r=-EINVAL;
	memset(view,0,sizeof(*view));
	if(lba>(UINT64_MAX/block))return gpt_fail(message,message_size,"GPT LBA overflow");
	if(!(head=malloc(GPT_HEADER_MAX)))return gpt_fail(message,message_size,"out of memory");
	got=pread(fd,head,GPT_HEADER_SIZE,(off_t)(lba*block));
	if(got!=(ssize_t)GPT_HEADER_SIZE){r=gpt_fail(message,message_size,"cannot read GPT header");goto out;}
	if(memcmp(head,"EFI PART",8)){r=gpt_fail(message,message_size,"bad GPT signature");goto out;}
	if(gpt_le32(head+8)!=0x00010000U){r=gpt_fail(message,message_size,"bad GPT revision");goto out;}
	header_size=gpt_le32(head+12);
	if(header_size<GPT_HEADER_SIZE||header_size>GPT_HEADER_MAX||header_size>block){
		r=gpt_fail(message,message_size,"bad GPT header size");goto out;
	}
	got=pread(fd,head,(ssize_t)header_size,(off_t)(lba*block));
	if(got!=(ssize_t)header_size){r=gpt_fail(message,message_size,"cannot read GPT header body");goto out;}
	stored_crc=gpt_le32(head+16);
	memset(head+16,0,4);
	crc=gpt_crc32(head,header_size);
	memcpy(head+16,&stored_crc,4);
	if(crc!=stored_crc){r=gpt_fail(message,message_size,"bad GPT header CRC");goto out;}
	view->current_lba=gpt_le64(head+24);
	view->backup_lba=gpt_le64(head+32);
	view->first_usable=gpt_le64(head+40);
	view->last_usable=gpt_le64(head+48);
	memcpy(view->disk_guid,head+56,sizeof(view->disk_guid));
	view->entries_lba=gpt_le64(head+72);
	view->num_entries=gpt_le32(head+80);
	view->entry_size=gpt_le32(head+84);
	view->entries_crc=gpt_le32(head+88);
	if(!view->num_entries||view->num_entries>4096U||
		view->entry_size<GPT_ENTRY_MIN||view->entry_size%8U){
		r=gpt_fail(message,message_size,"bad GPT entry geometry");goto out;
	}
	entries_need=(uint64_t)view->num_entries*view->entry_size;
	if(entries_need>GPT_ENTRIES_MAX){
		r=gpt_fail(message,message_size,"GPT entries too large");goto out;
	}
	uint64_t table_blocks=(entries_need+block-1)/block;
	uint64_t lower=lba==1?2:view->last_usable+1;
	uint64_t limit=lba==1?view->first_usable:lba;
	if(view->first_usable>view->last_usable||view->last_usable>=total_sectors-1||
		view->entries_lba<lower||view->entries_lba>=limit||
		table_blocks>limit-view->entries_lba){
		r=gpt_fail(message,message_size,"invalid GPT entry array extent");goto out;
	}
	if(!(view->entry_data=malloc((size_t)entries_need))){
		r=gpt_fail(message,message_size,"out of memory for GPT entries");goto out;
	}
	got=pread(fd,view->entry_data,(size_t)entries_need,
		(off_t)(view->entries_lba*block));
	if(got!=(ssize_t)entries_need){r=gpt_fail(message,message_size,"cannot read GPT entries");goto out;}
	if(gpt_crc32(view->entry_data,(size_t)entries_need)!=view->entries_crc){
		r=gpt_fail(message,message_size,"bad GPT entries CRC");goto out;
	}
	view->entries_bytes=(size_t)entries_need;
	r=0;
out:
	free(head);
	if(r)gpt_view_free(view);
	return r;
}

int install_writer_test_validate_gpt(int fd,unsigned block,
	uint64_t byte_offset,uint64_t byte_length,
	char*message,size_t message_size
){
	gpt_view primary={0},backup={0};
	uint8_t mbr[512];
	uint64_t total_bytes,total_sectors,start_sector,end_sector;
	int r;
	if(message&&message_size)message[0]=0;
	if(fd<0||!block||block%512U||block>4096U)
		return gpt_fail(message,message_size,"bad block size");
	if(byte_offset%block||byte_length%block||!byte_length)
		return gpt_fail(message,message_size,"unaligned unallocated range");
	total_bytes=(uint64_t)lseek(fd,0,SEEK_END);
	if(!total_bytes||total_bytes%block)
		return gpt_fail(message,message_size,"cannot determine disk size");
	total_sectors=total_bytes/block;
	if(total_sectors<8)return gpt_fail(message,message_size,"disk too small for GPT");
	if(pread(fd,mbr,sizeof(mbr),0)!=(ssize_t)sizeof(mbr)||
		mbr[510]!=0x55||mbr[511]!=0xaa)
		return gpt_fail(message,message_size,"bad protective MBR");
	unsigned protective=0;
	for(unsigned index=0;index<4;index++){
		const uint8_t *entry=mbr+446+16*index;
		if(!entry[4])continue;
		uint64_t protective_end=total_sectors-1>UINT32_MAX?UINT32_MAX:total_sectors-1;
		uint32_t protective_size=gpt_le32(entry+12);
		if(entry[4]!=0xee||entry[0]||gpt_le32(entry+8)!=1||
			(protective_size!=UINT32_MAX&&protective_size!=protective_end))
			return gpt_fail(message,message_size,"invalid protective MBR extent");
		protective++;
	}
	if(protective!=1)return gpt_fail(message,message_size,"missing or ambiguous protective MBR");
	r=gpt_read_view(fd,block,1,total_sectors,&primary,message,message_size);
	if(!r)r=gpt_read_view(fd,block,total_sectors-1,total_sectors,&backup,message,message_size);
	if(r)goto out;
	if(primary.current_lba!=1||primary.backup_lba!=total_sectors-1||
		backup.current_lba!=total_sectors-1||backup.backup_lba!=1||
		primary.first_usable!=backup.first_usable||
		primary.last_usable!=backup.last_usable||
		primary.num_entries!=backup.num_entries||
		primary.entry_size!=backup.entry_size||
		memcmp(primary.disk_guid,backup.disk_guid,sizeof(primary.disk_guid))||
		install_protected_partition_guid_is_zero(primary.disk_guid)||
		primary.entries_crc!=backup.entries_crc||
		memcmp(primary.entry_data,backup.entry_data,primary.entries_bytes)){
		r=gpt_fail(message,message_size,"primary and backup GPT disagree");goto out;
	}
	start_sector=byte_offset/block;
	end_sector=start_sector+byte_length/block;
	if(end_sector<start_sector||start_sector<primary.first_usable||
		end_sector>primary.last_usable+1U){
		r=gpt_fail(message,message_size,"range outside GPT usable area");goto out;
	}
	for(uint32_t i=0;i<primary.num_entries;i++){
		const uint8_t*entry=primary.entry_data+(size_t)i*primary.entry_size;
		uint32_t type_nonzero=0,unique_nonzero=0;
		for(unsigned j=0;j<16;j++){
			type_nonzero|=entry[j];
			unique_nonzero|=entry[16U+j];
		}
		/* Type zero means unused; some tools leave stale fields there. */
		if(!type_nonzero)continue;
		if(!unique_nonzero){
			r=gpt_fail(message,message_size,"malformed GPT entry");goto out;
		}
		uint64_t first=gpt_le64(entry+32);
		uint64_t last=gpt_le64(entry+40);
		if(first>last||first<primary.first_usable||
			last>primary.last_usable){
			r=gpt_fail(message,message_size,"GPT entry outside usable area");goto out;
		}
		if(start_sector<=last&&end_sector>first){
			r=gpt_fail(message,message_size,"range overlaps a GPT partition");goto out;
		}
	}
	r=0;
out:
	gpt_view_free(&primary);
	gpt_view_free(&backup);
	return r;
}
#endif

static install_writer_status validate_target(
	const install_block_target_info*info,const install_writer_options*options
){
	install_partition_identity identity={0};
	install_partition_guid_set deny={0};
	if(info->version!=INSTALL_BLOCK_QUERY_VERSION||
		!(info->flags&INSTALL_BLOCK_TARGET_HAS_PARENT)||
		(info->flags&INSTALL_BLOCK_TARGET_READ_ONLY))return INSTALL_WRITER_POLICY;
	identity.label=info->label;
	identity.label_length=strnlen(info->label,sizeof(info->label));
	identity.has_parent=true;
	identity.type_guid=info->type_guid;
	identity.unique_guid=info->unique_guid;
	deny.guids=options->unique_guids;
	deny.count=options->unique_guid_count;
	if(install_partition_check_authorized(&identity,&deny,
		options->authorization)<0)return INSTALL_WRITER_POLICY;
	if(options->expected_label&&strcmp(info->label,options->expected_label))
		return INSTALL_WRITER_POLICY;
	if(options->expected_unique_guid&&memcmp(info->unique_guid,
		options->expected_unique_guid,16U))
		return INSTALL_WRITER_POLICY;
	return INSTALL_WRITER_OK;
}

static install_writer_status open_target(const install_writer_options*options,
	int*target,install_block_target_info*info,unsigned*block){
	struct stat first,second;
	int probe=-1,fd=-1,r;
	if(!options->target_path||!target||!info||!block)return INSTALL_WRITER_INVALID;
	if((probe=open(options->target_path,O_RDONLY|O_CLOEXEC))<0)return status_from_errno(errno);
	if(fstat(probe,&first)<0||
		ioctl(probe,INSTALL_BLOCK_QUERY,info)<0||
		info->version!=INSTALL_BLOCK_QUERY_VERSION){
		close(probe);
		return status_from_errno(errno);
	}
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	if(options->test_unallocated){
		/* Whole-disk test target: never a partition or alias. */
		if(!S_ISBLK(first.st_mode)||
			(info->flags&INSTALL_BLOCK_TARGET_HAS_PARENT)||
			(info->flags&INSTALL_BLOCK_TARGET_READ_ONLY)||
			strstr(options->target_path,"/dev/disk/by-")){
			close(probe);
			return INSTALL_WRITER_POLICY;
		}
	}else
#endif
	if((r=validate_target(info,options))!=INSTALL_WRITER_OK){
		close(probe);
		return r;
	}
	if((fd=open(options->target_path,O_RDWR|O_CLOEXEC))<0){
		close(probe);
		return status_from_errno(errno);
	}
	if(fstat(fd,&second)<0||first.st_rdev!=second.st_rdev||
		first.st_ino!=second.st_ino||first.st_dev!=second.st_dev||
		ioctl(fd,INSTALL_BLOCK_QUERY,info)<0){
		close(probe),close(fd);
		return status_from_errno(errno);
	}
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	if(options->test_unallocated){
		if((info->flags&INSTALL_BLOCK_TARGET_HAS_PARENT)||
			(info->flags&INSTALL_BLOCK_TARGET_READ_ONLY)){
			close(probe),close(fd);
			return INSTALL_WRITER_POLICY;
		}
	}else
#endif
	if((r=validate_target(info,options))!=INSTALL_WRITER_OK){
		close(probe),close(fd);
		return r;
	}
	close(probe);
	if(ioctl(fd,INSTALL_BLOCK_SSZGET,block)<0||!*block||*block%512U||
		*block>INSTALL_WRITER_BLOCK_MAX){
		close(fd);
		return INSTALL_WRITER_INVALID;
	}
	*target=fd;
	return INSTALL_WRITER_OK;
}

static install_writer_status prepare_source(const install_writer_options*options,
	uint64_t maximum,writer_source*source){
	struct stat st;
	install_stream_hasher*hasher=NULL;
	uint8_t*buffer=NULL;
	uint64_t done=0;
	char temporary[]=WRITER_TEMP;
	int fd=-1;
	install_writer_status status=INSTALL_WRITER_SOURCE;
	if(!source||options->source_fd<0)return INSTALL_WRITER_INVALID;
	memset(source,0,sizeof(*source));
	if(fstat(options->source_fd,&st)<0)return INSTALL_WRITER_SOURCE;
	if(S_ISREG(st.st_mode)&&
		!(options->have_source_sha256&&!options->verify_readback)){
		if(st.st_size<0)return INSTALL_WRITER_INVALID;
		source->length=(uint64_t)st.st_size;
		if(options->have_source_length&&options->source_length!=source->length)
			return INSTALL_WRITER_SOURCE;
		if(source->length>maximum)return INSTALL_WRITER_BOUNDS;
		source->fd=options->source_fd;
		source->temporary=false;
		if(install_stream_measure_fd(INSTALL_STREAM_ENCODED_SOURCE,
			source->fd,0,source->length,&source->measurement)<0)
			return INSTALL_WRITER_SOURCE;
	}else{
		if((fd=mkstemp(temporary))<0)return status_from_errno(errno);
		unlink(temporary);
		if(!(hasher=install_stream_hasher_begin(INSTALL_STREAM_ENCODED_SOURCE))||
			!(buffer=malloc(WRITER_CHUNK))){
			status=INSTALL_WRITER_STORAGE;
			goto out;
		}
		for(;;){
			ssize_t got=read(options->source_fd,buffer,WRITER_CHUNK);
			if(got<0){
				if(errno==EINTR)continue;
				status=INSTALL_WRITER_SOURCE;
				goto out;
			}
			if(!got)break;
			if((uint64_t)got>maximum-done){
				status=INSTALL_WRITER_BOUNDS;
				goto out;
			}
			if(write_full_at(fd,buffer,(size_t)got,done)<0||
				install_stream_hasher_update(hasher,buffer,(size_t)got)<0){
				status=INSTALL_WRITER_STORAGE;
				goto out;
			}
			done+=(uint64_t)got;
		}
		if(install_stream_hasher_finish(hasher,&source->measurement)<0){
			hasher=NULL;
			status=INSTALL_WRITER_SOURCE;
			goto out;
		}
		hasher=NULL;
		source->length=done;
		if(options->have_source_length&&options->source_length!=source->length){
			status=INSTALL_WRITER_SOURCE;
			goto out;
		}
		source->fd=fd;
		source->temporary=true;
		fd=-1;
		status=INSTALL_WRITER_OK;
	}
	if(options->have_source_sha256&&mbedtls_ct_memcmp(options->source_sha256,
		source->measurement.sha256,sizeof(source->measurement.sha256))){
		status=INSTALL_WRITER_SOURCE;
		goto out;
	}
	status=INSTALL_WRITER_OK;
out:
	if(hasher)install_stream_hasher_abort(hasher);
	if(fd>=0)close(fd);
	free(buffer);
	if(status!=INSTALL_WRITER_OK&&source->temporary){
		if(source->fd>=0)close(source->fd);
		source->fd=-1;
		source->temporary=false;
	}
	return status;
}

static install_writer_status backup_range(int target,uint64_t offset,
	uint64_t length,uint8_t digest[INSTALL_STREAM_SHA256_SIZE],
	int*backup_out){
	char temporary[]=WRITER_TEMP;
	install_stream_hasher*hasher=NULL;
	uint8_t*buffer=NULL;
	uint64_t done=0;
	int fd=-1,status=INSTALL_WRITER_STORAGE;
	size_t buffer_size=WRITER_CHUNK;
	if(!length||!backup_out)return INSTALL_WRITER_INVALID;
	if((fd=mkstemp(temporary))<0)return status_from_errno(errno);
	unlink(temporary);
	if(!(hasher=install_stream_hasher_begin(INSTALL_STREAM_TARGET_RANGE))||
		!(buffer=malloc(buffer_size))){
		status=INSTALL_WRITER_STORAGE;
		goto out;
	}
	while(done<length){
		size_t chunk=(size_t)((length-done)<buffer_size?
			(length-done):buffer_size);
		if(read_full_at(target,buffer,chunk,offset+done)<0||
			write_full_at(fd,buffer,chunk,done)<0||
			install_stream_hasher_update(hasher,buffer,chunk)<0)goto out;
		done+=chunk;
	}
	{
		install_stream_measurement measurement;
		if(install_stream_hasher_finish(hasher,&measurement)<0){
			hasher=NULL;
			goto out;
		}
		hasher=NULL;
		memcpy(digest,measurement.sha256,sizeof(measurement.sha256));
	}
	if(fsync(fd)<0)goto out;
	*backup_out=fd;
	return INSTALL_WRITER_OK;
out:
	if(hasher)install_stream_hasher_abort(hasher);
	if(fd>=0)close(fd);
	free(buffer);
	return status;
}

static install_writer_status write_range(int target,uint64_t target_offset,
	int source,uint64_t source_offset,uint64_t length,unsigned block,
	const install_writer_options*options,uint64_t total){
	install_writer_status status=INSTALL_WRITER_TARGET;
	uint8_t*buffer=NULL;
	size_t buffer_size=block>WRITER_CHUNK?block:WRITER_CHUNK;
	uint64_t done=0;
	if(!length)return INSTALL_WRITER_OK;
	if(!(buffer=malloc(buffer_size)))return INSTALL_WRITER_STORAGE;
	while(done<length){
		uint64_t at=target_offset+done;
		size_t off=(size_t)(at%block);
		size_t chunk;
		if(off||length-done<block){
			uint64_t base=at-off;
			chunk=(size_t)((length-done)<(block-off)?
				(length-done):(block-off));
			if(read_full_at(target,buffer,block,base)<0||
				read_full_at(source,buffer+off,chunk,source_offset+done)<0||
				write_full_at(target,buffer,block,base)<0)goto out;
		}else{
			chunk=(size_t)((length-done)<buffer_size?
				(length-done):buffer_size);
			chunk-=chunk%block;
			if(read_full_at(source,buffer,chunk,source_offset+done)<0||
				write_full_at(target,buffer,chunk,at)<0)goto out;
		}
		done+=chunk;
		if(options->progress)options->progress(options->progress_opaque,
			done,total);
	}
	status=INSTALL_WRITER_OK;
out:
	free(buffer);
	return status;
}

static install_writer_status rollback_range(int target,uint64_t offset,
	uint64_t length,unsigned block,int backup,
	const uint8_t expected[INSTALL_STREAM_SHA256_SIZE],
	const install_writer_options*options){
	install_stream_measurement measured;
	if(write_range(target,offset,backup,0,length,block,options,length)!=0||
		fsync(target)<0||
		install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,target,
			offset,length,&measured)<0||
		mbedtls_ct_memcmp(measured.sha256,expected,sizeof(measured.sha256)))
		return INSTALL_WRITER_ROLLBACK_FAILED;
	return INSTALL_WRITER_OK;
}

static install_writer_status process(const install_writer_options*options,
	install_writer_result*result){
	install_block_target_info info;
	writer_source source={.fd=-1};
	install_stream_measurement target_measurement;
	uint8_t backup_digest[INSTALL_STREAM_SHA256_SIZE];
	uint64_t maximum,target_offset,envelope_start,envelope_length,envelope_end;
	unsigned block=0;
	int target=-1,backup=-1;
	bool touched=false;
	install_writer_status status;
	int backup_status;
	bool transaction=false;
	if(!options||!result||!options->target_path)return INSTALL_WRITER_INVALID;
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	bool test=options->test_unallocated;
	uint64_t range_bytes=0;
	if(options->source_fd<0&&!options->dry_run&&!options->hash_only)return INSTALL_WRITER_INVALID;
#else
	if(options->source_fd<0)return INSTALL_WRITER_INVALID;
#endif
	memset(result,0,sizeof(*result));
	if((status=open_target(options,&target,&info,&block))!=INSTALL_WRITER_OK){
		result->status=status;
		return status;
	}
	target_offset=options->offset;
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	if(test){
		if(!options->test_unallocated_sector_count||
			options->test_unallocated_start_sector>(UINT64_MAX/block)||
			options->test_unallocated_sector_count>(UINT64_MAX/block)||
			options->offset>=options->test_unallocated_sector_count*block){
			status=INSTALL_WRITER_BOUNDS;
			goto out;
		}
		range_bytes=options->test_unallocated_sector_count*block;
		target_offset=options->test_unallocated_start_sector*block+options->offset;
		if(target_offset<options->test_unallocated_start_sector*block){
			status=INSTALL_WRITER_BOUNDS;
			goto out;
		}
		if(install_writer_test_validate_gpt(target,block,
			options->test_unallocated_start_sector*block,range_bytes,
			result->detail,sizeof(result->detail))<0){
			status=INSTALL_WRITER_POLICY;
			goto out;
		}
		if(options->dry_run){
			status=INSTALL_WRITER_OK;
			result->status=INSTALL_WRITER_OK;
			result->source_length=range_bytes-options->offset;
			goto out;
		}
		if(options->hash_only){
			if(install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,
				target,target_offset,range_bytes-options->offset,
				&target_measurement)<0){
				status=INSTALL_WRITER_TARGET;
				goto out;
			}
			memcpy(result->target_sha256,target_measurement.sha256,
				sizeof(result->target_sha256));
			result->source_length=range_bytes-options->offset;
			result->status=INSTALL_WRITER_OK;
			status=INSTALL_WRITER_OK;
			goto out;
		}
		maximum=range_bytes-options->offset;
	}else
#endif
	{
		uint64_t end=info.capacity_bytes;
		if(end>(uint64_t)INT64_MAX)end=INT64_MAX;
		end-=end%block;
		if(options->offset>=end){
			status=INSTALL_WRITER_BOUNDS;
			goto out;
		}
		maximum=end-options->offset;
	}
	if((status=prepare_source(options,maximum,&source))!=INSTALL_WRITER_OK)goto out;
	if(source.length>maximum){
		status=INSTALL_WRITER_BOUNDS;
		goto out;
	}
	envelope_start=options->offset-(options->offset%block);
	if(source.length>UINT64_MAX-options->offset){
		status=INSTALL_WRITER_BOUNDS;
		goto out;
	}
	envelope_end=options->offset+source.length;
	if(envelope_end>UINT64_MAX-(block-1U)){
		status=INSTALL_WRITER_BOUNDS;
		goto out;
	}
	envelope_end=(envelope_end+block-1U)/block*block;
	envelope_length=envelope_end-envelope_start;
	{
		install_block_transaction transaction_request={
			.version=INSTALL_BLOCK_QUERY_VERSION,
			.start_bytes=envelope_start,
			.length_bytes=envelope_length,
		};
		if(ioctl(target,INSTALL_BLOCK_TXN_BEGIN,&transaction_request)<0){
			if(errno!=ENOTTY){
				status=status_from_errno(errno);
				goto out;
			}
		}else transaction=true;
	}
	if(ioctl(target,INSTALL_BLOCK_QUERY,&info)<0||
		validate_target(&info,options)!=INSTALL_WRITER_OK){
		status=INSTALL_WRITER_POLICY;
		goto out;
	}
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	if(test&&source.length!=maximum){
		status=INSTALL_WRITER_BOUNDS;
		goto out;
	}
	if(test&&install_writer_test_validate_gpt(target,block,
		options->test_unallocated_start_sector*block,range_bytes,
		result->detail,sizeof(result->detail))<0){
		status=INSTALL_WRITER_POLICY;
		goto out;
	}
#endif
	if((status=backup_range(target,envelope_start,envelope_length,
		backup_digest,&backup))!=INSTALL_WRITER_OK)goto out;
	touched=true;
	status=write_range(target,target_offset,source.fd,0,source.length,
		block,options,source.length);
	if(status==INSTALL_WRITER_OK&&fsync(target)<0)status=INSTALL_WRITER_TARGET;
	if(status==INSTALL_WRITER_OK&&options->verify_readback){
		if(install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,target,
			target_offset,source.length,&target_measurement)<0||
			mbedtls_ct_memcmp(target_measurement.sha256,source.measurement.sha256,
			sizeof(target_measurement.sha256)))status=INSTALL_WRITER_VERIFY;
		else memcpy(result->target_sha256,target_measurement.sha256,
			sizeof(result->target_sha256));
	}
	if(status==INSTALL_WRITER_OK){
		result->status=INSTALL_WRITER_OK;
		result->source_length=source.length;
		memcpy(result->source_sha256,source.measurement.sha256,
			sizeof(result->source_sha256));
		goto out;
	}
	if(touched){
		backup_status=rollback_range(target,envelope_start,envelope_length,
			block,backup,backup_digest,options);
		result->rollback_status=(install_writer_status)backup_status;
		if(backup_status==INSTALL_WRITER_OK)result->rolled_back=true;
		else status=INSTALL_WRITER_ROLLBACK_FAILED;
	}
out:
	if(transaction)ioctl(target,INSTALL_BLOCK_TXN_END,NULL);
	if(backup>=0)close(backup);
	if(source.temporary&&source.fd>=0)close(source.fd);
	if(target>=0)close(target);
	result->status=status;
	return status;
}

install_writer_status install_writer_run(const install_writer_options*options,
	install_writer_result*result
){
	return process(options,result);
}

const char *install_writer_status_name(install_writer_status status){
	switch(status){
		case INSTALL_WRITER_OK:return "ok";
		case INSTALL_WRITER_INVALID:return "invalid";
		case INSTALL_WRITER_POLICY:return "policy";
		case INSTALL_WRITER_BOUNDS:return "bounds";
		case INSTALL_WRITER_SOURCE:return "source";
		case INSTALL_WRITER_TARGET:return "target";
		case INSTALL_WRITER_VERIFY:return "verify";
		case INSTALL_WRITER_STORAGE:return "storage";
		case INSTALL_WRITER_ROLLBACK_FAILED:return "rollback-failed";
		default:return "unknown";
	}
}
