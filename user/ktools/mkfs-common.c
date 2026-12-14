/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mkfs.h"
#include"block-common.h"

int mkfs_parse_range(const char*text,uint64_t*start,uint64_t*size){
	char copy[64],*separator;
	size_t length;
	if(!text||!start||!size)return EINVAL;
	length=strlen(text);
	if(!length||length>=sizeof(copy))return EINVAL;
	memcpy(copy,text,length+1);
	if(!(separator=strchr(copy,':')))return EINVAL;
	*separator=0;
	if(!*copy||!separator[1]||!ktool_parse_u64(copy,start,10)||
	   !ktool_parse_u64(separator+1,size,10)||!*size)return EINVAL;
	return 0;
}

int mkfs_run(int argc,char**argv,mkfs_operation op,bool blocks){
	mkfs_disk disk={0};
	struct stat st;
	uint64_t count=0,start=0,size=0;
	const char*device=NULL;
	char error[160]={0};
	int operands=0;
	int r=0;
	for(int index=1;index<argc&&strcmp(argv[index],"--");index++){
		if(!strcmp(argv[index],"--help")){
			printf("Usage: %s --range START_BYTES:SIZE_BYTES DEVICE%s\n",
				ktool_name,blocks?" [4096-BYTE-BLOCKS]":"");
			return 0;
		}
	}
	for(int index=1;index<argc;index++){
		if(!strcmp(argv[index],"--"))break;
		if(!strcmp(argv[index],"--range")){
			if(index+1>=argc||mkfs_parse_range(argv[++index],&start,&size)){
				ktool_error("invalid --range (see --help)");return 1;
			}
			continue;
		}
		if(argv[index][0]=='-'||operands>=2){ktool_error("invalid arguments (see --help)");return 1;}
		if(!operands)device=argv[index];
		else if(strspn(argv[index],"0123456789")!=strlen(argv[index])||
		        !ktool_parse_u64(argv[index],&count,10)||!count){
			ktool_error("invalid arguments (see --help)");return 1;
		}
		operands++;
	}
	if(operands<1||operands>(blocks?2:1)||!device||!size){
		ktool_error("invalid arguments (see --help)");
		return 1;
	}
	if(geteuid()!=0){ktool_error("requires root");return 1;}
	disk.fd=open(device,O_RDWR|O_EXCL|O_CLOEXEC);
	if(disk.fd<0){ktool_perror(device);return 1;}
	if(fstat(disk.fd,&st)<0)r=errno;
	else if(!S_ISBLK(st.st_mode))r=ENOTBLK;
	else if(ioctl(disk.fd,KTOOL_BLKSSZGET,&disk.sector)<0||
	        ioctl(disk.fd,KTOOL_BLKGETSIZE64,&disk.bytes)<0)r=errno;
	else if(disk.bytes>INT64_MAX||disk.sector<512||disk.sector>4096||
	        (disk.sector&(disk.sector-1))||disk.bytes%disk.sector)r=EINVAL;
	else if(count>disk.bytes/4096)r=ERANGE;
	else r=op(&disk,count,start,size,error,sizeof(error));
	if(!r&&fsync(disk.fd)<0)r=errno;
	if(close(disk.fd)<0&&!r)r=errno;
	if(r)ktool_error("%s: %s",device,error[0]?error:strerror(r));
	return !!r;
}
