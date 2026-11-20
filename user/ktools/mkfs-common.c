/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mkfs.h"
#include"block-common.h"
int mkfs_run(int argc,char**argv,mkfs_operation op,bool blocks){
	mkfs_disk disk={0};
	struct stat st;
	uint64_t count=0;
	int r=0;
	for(int index=1;index<argc&&strcmp(argv[index],"--");index++){
		if(!strcmp(argv[index],"--help")){
			printf("Usage: %s DEVICE%s\n",ktool_name,blocks?" [4096-BYTE-BLOCKS]":"");
			return 0;
		}
	}
	if(argc<2||argc>(blocks?3:2)||argv[1][0]=='-'||
	   (argc==3&&(strspn(argv[2],"0123456789")!=strlen(argv[2])||
	              !ktool_parse_u64(argv[2],&count,10)||!count))){
		ktool_error("invalid arguments (see --help)");
		return 1;
	}
	if(geteuid()!=0){ktool_error("requires root");return 1;}
	disk.fd=open(argv[1],O_RDWR|O_EXCL|O_CLOEXEC);
	if(disk.fd<0){ktool_perror(argv[1]);return 1;}
	if(fstat(disk.fd,&st)<0)r=errno;
	else if(!S_ISBLK(st.st_mode))r=ENOTBLK;
	else if(ioctl(disk.fd,KTOOL_BLKSSZGET,&disk.sector)<0||
	        ioctl(disk.fd,KTOOL_BLKGETSIZE64,&disk.bytes)<0)r=errno;
	else if(disk.bytes>INT64_MAX||disk.sector<512||disk.sector>4096||
	        (disk.sector&(disk.sector-1))||disk.bytes%disk.sector)r=EINVAL;
	else if(count>disk.bytes/4096)r=ERANGE;
	else r=op(&disk,count);
	if(!r&&fsync(disk.fd)<0)r=errno;
	if(close(disk.fd)<0&&!r)r=errno;
	if(r)ktool_error("%s: %s",argv[1],strerror(r));
	return !!r;
}
