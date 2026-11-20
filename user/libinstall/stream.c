/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<install-stream.h>
#include<errno.h>
#include<mbedtls/constant_time.h>
#include<mbedtls/sha256.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define STREAM_BOUNCE (64U*1024U)

struct install_stream_hasher{
	mbedtls_sha256_context sha256;
	install_stream_kind kind;
	uint64_t length;
};

static bool kind_valid(install_stream_kind kind){
	return kind>=INSTALL_STREAM_ENCODED_SOURCE&&kind<INSTALL_STREAM_KIND_COUNT;
}

static int stream_error(int error){
	errno=error;
	return -error;
}

const char *install_stream_kind_name(install_stream_kind kind){
	switch(kind){
		case INSTALL_STREAM_ENCODED_SOURCE:return "encoded-source";
		case INSTALL_STREAM_DECODED_OUTPUT:return "decoded-output";
		case INSTALL_STREAM_TARGET_RANGE:return "target-range";
		default:return "unknown";
	}
}

install_stream_hasher *install_stream_hasher_begin(install_stream_kind kind){
	install_stream_hasher*hasher;
	if(!kind_valid(kind)){
		errno=EINVAL;
		return NULL;
	}
	if(!(hasher=calloc(1,sizeof(*hasher)))){
		errno=ENOMEM;
		return NULL;
	}
	hasher->kind=kind;
	mbedtls_sha256_init(&hasher->sha256);
	if(mbedtls_sha256_starts(&hasher->sha256,0)!=0){
		mbedtls_sha256_free(&hasher->sha256);
		free(hasher);
		errno=EIO;
		return NULL;
	}
	return hasher;
}

int install_stream_hasher_update(install_stream_hasher*hasher,
	const void*data,size_t length
){
	if(!hasher||(length&&!data))return stream_error(EINVAL);
	if(length>UINT64_MAX-hasher->length)return stream_error(EOVERFLOW);
	if(length&&mbedtls_sha256_update(&hasher->sha256,data,length)!=0)
		return stream_error(EIO);
	hasher->length+=length;
	return 0;
}

int install_stream_hasher_finish(install_stream_hasher*hasher,
	install_stream_measurement*measurement
){
	int result=0;
	if(!hasher||!measurement){
		install_stream_hasher_abort(hasher);
		return stream_error(EINVAL);
	}
	memset(measurement,0,sizeof(*measurement));
	measurement->kind=hasher->kind;
	measurement->length=hasher->length;
	if(mbedtls_sha256_finish(&hasher->sha256,measurement->sha256)!=0){
		memset(measurement,0,sizeof(*measurement));
		result=stream_error(EIO);
	}
	install_stream_hasher_abort(hasher);
	return result;
}

void install_stream_hasher_abort(install_stream_hasher*hasher){
	if(!hasher)return;
	mbedtls_sha256_free(&hasher->sha256);
	free(hasher);
}

int install_stream_measure_fd(install_stream_kind kind,int fd,
	uint64_t offset,uint64_t length,install_stream_measurement*measurement
){
	install_stream_hasher*hasher;
	uint8_t*buffer=NULL;
	uint64_t done=0;
	int result=0;
	if(fd<0||!measurement||!kind_valid(kind))return stream_error(EINVAL);
	if(offset>UINT64_MAX-length)return stream_error(EOVERFLOW);
	if(offset>(uint64_t)INT64_MAX||length>(uint64_t)INT64_MAX-offset)
		return stream_error(EOVERFLOW);
	if(!(hasher=install_stream_hasher_begin(kind)))return -errno;
	if(length&&!(buffer=malloc(STREAM_BOUNCE))){
		result=stream_error(ENOMEM);
		goto out;
	}
	while(done<length){
		size_t chunk=(size_t)((length-done)<STREAM_BOUNCE?
			(length-done):STREAM_BOUNCE);
		ssize_t got=pread(fd,buffer,chunk,(off_t)(offset+done));
		if(got<0){
			if(errno==EINTR)continue;
			result=-errno;
			break;
		}
		if(!got){
			result=stream_error(EIO);
			break;
		}
		if((result=install_stream_hasher_update(hasher,buffer,(size_t)got))!=0)
			break;
		done+=(uint64_t)got;
	}
out:
	free(buffer);
	if(result)install_stream_hasher_abort(hasher);
	else result=install_stream_hasher_finish(hasher,measurement);
	return result;
}

int install_stream_verify(install_stream_kind kind,
	const install_stream_measurement*actual,
	const install_stream_expectation*expected
){
	if(!actual||!expected||!kind_valid(kind)||actual->kind!=kind||
		(!expected->have_length&&!expected->have_sha256))
		return stream_error(EINVAL);
	if(expected->have_length&&actual->length!=expected->length)
		return stream_error(EIO);
	if(expected->have_sha256&&mbedtls_ct_memcmp(actual->sha256,expected->sha256,
		sizeof(actual->sha256)))return stream_error(EIO);
	return 0;
}
