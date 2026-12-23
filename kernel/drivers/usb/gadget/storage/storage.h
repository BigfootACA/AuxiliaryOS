/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USB_STORAGE_PRIVATE_H
#define USB_STORAGE_PRIVATE_H

#include<kernel/usb/usb-composite.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/workqueue.h>
#include<kernel/ipc/ipcbus.h>

#define STORAGE_LUNS 16U
#define STORAGE_BUFFER (1U<<20)
/* The smallest transfer buffer; also bounds the block size of a medium. */
#define STORAGE_BUFFER_MIN (64U<<10)
#define STORAGE_UAS_READ_BUFFER (2U*STORAGE_BUFFER)
#define STORAGE_STREAM_EXP 3U
#define STORAGE_TAGS (1U<<STORAGE_STREAM_EXP)
#define STORAGE_BUS_PATH "/kernel/usb/storage"

typedef struct storage_lun{
	file*backing;
	gendisk*disk;
	file*pending;
	char path[FILE_PATH_MAX];
	uint64_t bytes;
	unsigned block_size,users;
	uint32_t sense;
	bool used,loading,removing,read_only,removable,ejected,prevent,attention;
	bool fd_backing;
	bool range_claim;
}storage_lun;

typedef enum storage_direction{
	STORAGE_NONE,STORAGE_IN,STORAGE_OUT,
}storage_direction;

typedef struct storage_command{
	storage_lun*lun;
	storage_direction direction;
	uint64_t length,done,offset;
	uint8_t data[256],sense[18];
	uint8_t status;
	bool io,fua;
}storage_command;

typedef struct storage_bot{
	uint32_t tag,residue;
	uint64_t transfer;
	storage_direction direction;
	uint8_t status;
	bool recovery,drain;
}storage_bot;

typedef enum storage_phase{
	STORAGE_CBW,STORAGE_DATA_IN,STORAGE_DATA_OUT,STORAGE_CSW,
}storage_phase;

typedef struct storage_port{
	usb_function*function;
	usb_request*requests[2];
	usb_endpoint_descriptor descriptors[2];
	usb_ss_endpoint_comp_descriptor companions[2];
	uint8_t*buffers[2];
	size_t buffer_size;
	workqueue*wq;
	workqueue*uas_read_wq;
	work_struct work;
	storage_command command;
	storage_bot bot;
	storage_phase phase;
	uint32_t remaining;
	unsigned events;
	unsigned reset_pending;
	bool configured,uas_active;
	uint8_t max_lun;
	struct storage_uas*uas;
	/* The binding and each queued request hold one. */
	unsigned refs;
}storage_port;

extern mutex storage_lock;
extern storage_lun storage_luns[STORAGE_LUNS];
#ifdef CONFIG_SELFTEST
/* Transport tests also exercise synthetic block devices. */
extern int storage_lun_add(unsigned id,const char*path,bool read_only,bool removable);
#endif
/* Takes the caller's file reference, including when validation fails. */
extern int storage_lun_add_image(unsigned id,file*backing,bool read_only,
	bool removable);
extern int storage_lun_remove(unsigned id);
extern int storage_lun_eject(storage_lun*lun,unsigned pins);
extern int storage_lun_load(storage_lun*lun);
extern int storage_lun_sync(storage_lun*lun);
extern unsigned storage_max_lun(void);
extern void storage_scsi_begin(storage_command*cmd,unsigned lun,const uint8_t*cdb,size_t length);
extern void storage_scsi_begin_reserved(storage_command*cmd,unsigned lun,const uint8_t*cdb,size_t length,storage_lun**reservation);
extern int storage_scsi_read(storage_command*cmd,void*buffer,size_t length);
extern int storage_scsi_write(storage_command*cmd,const void*buffer,size_t length);
extern void storage_scsi_error(storage_command*cmd,uint32_t sense);
extern void storage_scsi_end(storage_command*cmd);
extern int storage_bot_begin(storage_bot*bot,storage_command*cmd,const void*cbw,size_t length);
extern void storage_bot_status(const storage_bot*bot,void*csw);
extern int storage_uas_decode(const void*iu,size_t length,unsigned streams,
	unsigned*lun,unsigned*tag,const uint8_t**cdb);
extern size_t storage_uas_status(const storage_command*cmd,unsigned tag,void*buffer);
extern bool storage_uas_supported(storage_port*port,usb_speed speed);
extern unsigned storage_uas_streams(usb_function*function);
extern int storage_uas_bind(storage_port*port);
extern void storage_uas_free(storage_port*port);
extern int storage_uas_configure(storage_port*port);
extern int storage_uas_stop(storage_port*port);
extern void storage_port_put(storage_port*port);
extern void storage_control_init(void);
extern void storage_control_update(void);

static inline uint64_t storage_be(const void*data,unsigned bytes){
	const uint8_t*p=data;
	uint64_t value=0;
	while(bytes--)value=(value<<8)|*p++;
	return value;
}

static inline void storage_put_be(void*data,uint64_t value,unsigned bytes){
	uint8_t*p=data;
	while(bytes){p[--bytes]=(uint8_t)value;value>>=8;}
}

static inline void storage_put_le32(void*data,uint32_t value){
	uint8_t*p=data;
	for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(value>>(8*i));
}

#endif
