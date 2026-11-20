/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<writer.h>
#include<install/block-target.h>
#include<errno.h>
#include<fcntl.h>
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
	if((r=validate_target(info,options))!=INSTALL_WRITER_OK){
		close(probe);
		return r;
	}
	if((fd=open(options->target_path,O_RDWR|O_CLOEXEC))<0){
		close(probe);
		return status_from_errno(errno);
	}
	if(fstat(fd,&second)<0||first.st_rdev!=second.st_rdev||
		ioctl(fd,INSTALL_BLOCK_QUERY,info)<0||
		(r=validate_target(info,options))!=INSTALL_WRITER_OK){
		close(probe),close(fd);
		return r==INSTALL_WRITER_OK?status_from_errno(errno):r;
	}
	close(probe);
	if(ioctl(fd,INSTALL_BLOCK_SSZGET,block)<0||!*block||*block%512U){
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
	if(S_ISREG(st.st_mode)){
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
			if(done+(uint64_t)got>maximum){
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
	if(options->have_source_sha256&&memcmp(options->source_sha256,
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
		memcmp(measured.sha256,expected,sizeof(measured.sha256)))
		return INSTALL_WRITER_ROLLBACK_FAILED;
	return INSTALL_WRITER_OK;
}

static install_writer_status process(const install_writer_options*options,
	install_writer_result*result){
	install_block_target_info info;
	writer_source source={.fd=-1};
	install_stream_measurement target_measurement;
	uint8_t backup_digest[INSTALL_STREAM_SHA256_SIZE];
	uint64_t maximum;
	unsigned block=0;
	int target=-1,backup=-1;
	bool touched=false;
	install_writer_status status;
	int backup_status;
	if(!options||!result||options->source_fd<0||!options->target_path)
		return INSTALL_WRITER_INVALID;
	memset(result,0,sizeof(*result));
	if((status=open_target(options,&target,&info,&block))!=INSTALL_WRITER_OK)return status;
	if(info.capacity_bytes<options->offset){
		status=INSTALL_WRITER_BOUNDS;
		goto out;
	}
	maximum=info.capacity_bytes-options->offset;
	if((status=prepare_source(options,maximum,&source))!=INSTALL_WRITER_OK)goto out;
	if(source.length>maximum){
		status=INSTALL_WRITER_BOUNDS;
		goto out;
	}
	if((status=backup_range(target,options->offset,source.length,
		backup_digest,&backup))!=INSTALL_WRITER_OK)goto out;
	touched=true;
	status=write_range(target,options->offset,source.fd,0,source.length,
		block,options,source.length);
	if(status==INSTALL_WRITER_OK&&fsync(target)<0)status=INSTALL_WRITER_TARGET;
	if(status==INSTALL_WRITER_OK&&options->verify_readback){
		if(install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,target,
			options->offset,source.length,&target_measurement)<0||
			memcmp(target_measurement.sha256,source.measurement.sha256,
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
		backup_status=rollback_range(target,options->offset,source.length,
			block,backup,backup_digest,options);
		result->rollback_status=(install_writer_status)backup_status;
		if(backup_status==INSTALL_WRITER_OK)result->rolled_back=true;
		else status=INSTALL_WRITER_ROLLBACK_FAILED;
	}
out:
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
