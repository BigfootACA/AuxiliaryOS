/* SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-or-later */
/* Mbed TLS platform hooks. Cryptography remains entirely upstream. */

#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<time.h>
#include<sys/random.h>
#include<mbedtls/build_info.h>
#include<mbedtls/entropy.h>
#include<mbedtls/platform.h>
#include<mbedtls/platform_util.h>

int mbedtls_hardware_poll(
	void*data,unsigned char*output,size_t length,size_t*actual
){
	size_t done=0;
	ssize_t got;
	(void)data;
	if(!actual||(!output&&length))return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
	*actual=0;
	while(done<length){
		got=getrandom(output+done,length-done,0);
		if(got<0){
			if(errno==EINTR)continue;
			return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
		}
		if(got==0)return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
		done+=(size_t)got;
	}
	*actual=done;
	return 0;
}

struct tm*mbedtls_platform_gmtime_r(const mbedtls_time_t*time,struct tm*out){
	return gmtime_r(time,out);
}

mbedtls_ms_time_t mbedtls_ms_time(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (mbedtls_ms_time_t)now.tv_sec*1000+
		(mbedtls_ms_time_t)(now.tv_nsec/1000000);
}
