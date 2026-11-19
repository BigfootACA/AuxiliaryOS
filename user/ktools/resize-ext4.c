/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mkfs.h"
static int resize(mkfs_disk*d,uint64_t ignored){
	uint8_t s[1024];
	(void)ignored;
	if(mkfs_read(d,1024,s,sizeof(s)))return EIO;
	if(get16(s+56)!=0xef53||get32(s+24)!=2)return EINVAL;
	uint64_t blocks=d->bytes/4096;
	if(blocks>UINT32_MAX)return EFBIG;
	uint64_t used=blocks-get32(s+12);
	put32(s+4,(uint32_t)blocks);
	put32(s+12,(uint32_t)(blocks-used));
	return mkfs_write(d,1024,s,sizeof(s));
}
int resize_ext4_main(int argc,char**argv){return mkfs_run(argc,argv,resize,false);}
