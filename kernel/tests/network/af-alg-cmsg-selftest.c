/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "af-alg-cmsg-test"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<sys/socket.h>
#include<linux/if_alg.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/net/socket.h>
#include<kernel/tests/selftest.h>

typedef struct alg_control{
	struct cmsghdr first;
	uint8_t first_data[224];
	struct cmsghdr second;
}alg_control;

_Static_assert(sizeof(alg_control)==256,"AF_ALG control fixture layout");

static unsigned checks,failures;

static void check(bool ok,const char*message){
	checks++;
	if(ok)return;
	failures++;
	log_error("failed: %s",message);
}

static int alg_hash_socket(file**out,const char*name){
	struct sockaddr_alg address={
		.salg_family=AF_ALG,
	};
	socket_address socket_address={.length=sizeof(address)};
	file*fo=NULL;
	int ret;
	memcpy(address.salg_type,"hash",sizeof("hash"));
	memcpy(address.salg_name,name,MIN(strlen(name),sizeof(address.salg_name)-1));
	memcpy(socket_address.data,&address,sizeof(address));
	if((ret=socket_create_file(AF_ALG,SOCK_SEQPACKET,0,&fo)))return ret;
	if((ret=socket_bind(socket_from_file(fo),&socket_address))){
		file_unref(fo);
		return ret;
	}
	*out=fo;
	return 0;
}

static int alg_cmsg_selftest(void){
	alg_control control;
	file*fo=NULL;
	socket_message message={
		.control={
			.address=(uintn_t)&control,
			.length=sizeof(control),
		},
		.control_length=sizeof(control),
	};
	size_t sent=0;
	int ret;
	memset(&control,0,sizeof(control));
	control.first.cmsg_len=sizeof(control.first)+sizeof(control.first_data);
	control.first.cmsg_level=SOL_ALG;
	control.first.cmsg_type=ALG_SET_IV;
	control.second.cmsg_len=SIZE_MAX;
	control.second.cmsg_level=SOL_ALG;
	control.second.cmsg_type=ALG_SET_OP;
	if((ret=alg_hash_socket(&fo,"sha256")))return ret;
	log_info("rejecting oversized ancillary length");
	ret=socket_sendmsg(socket_from_file(fo),&message,&sent);
	check(ret==EINVAL,"reject an ancillary length beyond the control buffer");
	file_unref(fo);
	log_info("af-alg cmsg self test done: %u passed, %u failed",checks,failures);
	return failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(af_alg_cmsg,"af-alg-cmsg",
	"AF_ALG ancillary length bounds",alg_cmsg_selftest,
	SELFTEST_ALLOW_ENOTSUP);
