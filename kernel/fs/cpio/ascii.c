/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The ASCII header layout shared by the newc family.
 *
 * Every field is 8 uppercase or lowercase hex digits, the header is 110 bytes
 * and the archive ends with an entry named TRAILER!!!. Only the magic and the
 * meaning of the check field differ between newc and crc, so both register
 * this layout with their own variant file.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include"cpio-private.h"

#define CPIO_ASCII_ALIGN   4U
#define CPIO_ASCII_TRAILER "TRAILER!!!"

typedef struct cpio_ascii_header{
	char magic[6];
	char ino[8];
	char mode[8];
	char uid[8];
	char gid[8];
	char nlink[8];
	char mtime[8];
	char filesize[8];
	char devmajor[8];
	char devminor[8];
	char rdevmajor[8];
	char rdevminor[8];
	char namesize[8];
	char check[8];
}cdecl_attr_packed cpio_ascii_header;

static_assert(sizeof(cpio_ascii_header)<=CPIO_HEADER_MAX,
	"cpio ascii header exceeds CPIO_HEADER_MAX");

static bool parse_hex8(const char*p,uint32_t*out){
	uint32_t v=0;
	for(int i=0;i<8;i++){
		char c=p[i];
		v<<=4;
		if(c>='0'&&c<='9')v|=(uint32_t)(c-'0');
		else if(c>='a'&&c<='f')v|=(uint32_t)(c-'a'+10);
		else if(c>='A'&&c<='F')v|=(uint32_t)(c-'A'+10);
		else return false;
	}
	*out=v;
	return true;
}

static bool ascii_decode(const void*raw,cpio_header*out){
	const cpio_ascii_header*header=raw;
	return parse_hex8(header->mode,&out->mode)&&
		parse_hex8(header->uid,&out->uid)&&
		parse_hex8(header->gid,&out->gid)&&
		parse_hex8(header->filesize,&out->filesize)&&
		parse_hex8(header->devmajor,&out->devmajor)&&
		parse_hex8(header->devminor,&out->devminor)&&
		parse_hex8(header->rdevmajor,&out->rdevmajor)&&
		parse_hex8(header->rdevminor,&out->rdevminor)&&
		parse_hex8(header->namesize,&out->namesize)&&
		parse_hex8(header->check,&out->check);
}

static bool ascii_trailer(const char*name){
	return !strcmp(name,CPIO_ASCII_TRAILER);
}

const cpio_format cpio_ascii_format={
	.header_size=sizeof(cpio_ascii_header),
	.align=CPIO_ASCII_ALIGN,
	.decode=ascii_decode,
	.trailer=ascii_trailer,
};
