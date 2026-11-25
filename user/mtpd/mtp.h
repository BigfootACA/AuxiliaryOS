/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef MTPD_MTP_H
#define MTPD_MTP_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define MTP_MAX_OBJECTS 128
#define MTP_HEADER 12U
#define MTP_STORAGE_ID 0x00010001U

enum{
	PTP_UNDEFINED=0x3000,PTP_JPEG=0x3801,PTP_PNG=0x380b,
};

typedef struct mtp_object{
	int fd;
	uint16_t format;
	uint32_t size;
	uint64_t device,inode;
	char name[255];
}mtp_object;

typedef struct mtp_session{
	const char*directory;
	bool mtp,storage;
	uint32_t session,transaction,count;
	uint64_t capacity;
	uint8_t dataset[1024];
	mtp_object objects[MTP_MAX_OBJECTS];
}mtp_session;

typedef int(*mtp_send)(void*ctx,const void*data,size_t size,bool last);

void mtp_close(mtp_session*s);
int mtp_open(mtp_session*s);
int mtp_command(mtp_session*s,const void*data,size_t size,mtp_send send,void*ctx);

#endif
