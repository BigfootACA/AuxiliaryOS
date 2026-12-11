/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_GUNYAH_RPC_H
#define KERNEL_VIRT_GUNYAH_RPC_H

#include<kernel/virt/gunyah-abi.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define GH_RM_PACKET_SIZE 240U
#define GH_RM_HEADER_SIZE 8U
#define GH_RM_FRAGMENT_SIZE (GH_RM_PACKET_SIZE-GH_RM_HEADER_SIZE)
#define GH_RM_MAX_CONTINUATIONS 62U
#define GH_RM_MAX_PAYLOAD (GH_RM_FRAGMENT_SIZE*(GH_RM_MAX_CONTINUATIONS+1U))

#define GH_RM_VM_ALLOC 0x56000001U
#define GH_RM_VM_DEALLOC 0x56000002U
#define GH_RM_VM_START 0x56000004U
#define GH_RM_VM_STOP 0x56000005U
#define GH_RM_VM_RESET 0x56000006U
#define GH_RM_VM_CONFIG 0x56000009U
#define GH_RM_VM_AUTH 0x5600000aU
#define GH_RM_VM_INIT 0x5600000bU
#define GH_RM_VM_RESOURCES 0x56000020U
#define GH_RM_GET_VMID 0x56000024U
#define GH_RM_VM_BOOT_CONTEXT 0x56000031U
#define GH_RM_MEM_ACCEPT 0x51000011U
#define GH_RM_MEM_SHARE 0x51000013U
#define GH_RM_MEM_LEND 0x51000012U
#define GH_RM_MEM_RECLAIM 0x51000015U
#define GH_RM_MEM_APPEND 0x51000018U
#define GH_RM_VM_FIRMWARE_MEM 0x56000032U
#define GH_RM_VM_DEMAND_PAGING 0x56000033U
#define GH_RM_VM_ADDRESS_LAYOUT 0x56000034U
#define GH_RM_GET_LOG 0x00000005U
#define GH_RM_MEM_SHARED 0x51100011U
#define GH_RM_MEM_RELEASED 0x51100012U
#define GH_RM_MEM_ACCEPTED 0x51100013U
#define GH_RM_VM_EXITED 0x56100001U
#define GH_RM_VM_STATUS 0x56100008U
#define GH_RM_INVALID_HANDLE UINT32_MAX

typedef enum gh_rm_outcome{
	GH_RM_NOT_SENT,
	GH_RM_REJECTED,
	GH_RM_ACKED,
	GH_RM_INDEFINITE,
}gh_rm_outcome;

typedef struct gh_rm_accept_wire{
	uint32_t id;
	uint8_t request_size,reply_size,flags;
}gh_rm_accept_wire;

/* Guest wire format only. The guest supplies its own endpoint and sequence. */
extern const gh_rm_accept_wire gh_rm_fixed_accept_v1;
extern int gh_rm_accept_request(const gh_rm_accept_wire*wire,uint16_t seq,uint32_t handle,uint64_t ipa,uint64_t bytes,void*packet,size_t capacity);
extern int gh_rm_accept_reply(const gh_rm_accept_wire*wire,uint16_t seq,const void*packet,size_t length,gh_rm_outcome*outcome);

typedef struct gh_rm_message{
	uint8_t*data;
	size_t capacity;
	size_t size;
	uint32_t id;
	uint32_t error;
	uint16_t sequence;
	unsigned type;
	unsigned continuations;
	unsigned received;
	bool active;
	bool complete;
}gh_rm_message;

extern uint16_t gh_get_le16(const void*data);
extern uint32_t gh_get_le32(const void*data);
extern uint64_t gh_get_le64(const void*data);
extern void gh_put_le16(void*data,uint16_t value);
extern void gh_put_le32(void*data,uint32_t value);
extern void gh_put_le64(void*data,uint64_t value);
extern int gh_rm_error(uint32_t error);
extern int gh_rm_encode(uint16_t sequence,uint32_t id,const void*data,size_t size,unsigned fragment,void*packet,size_t*length);
extern void gh_rm_message_init(gh_rm_message*message,void*data,size_t capacity);
/* A completed message must be consumed and reinitialized before another packet. */
extern int gh_rm_decode(gh_rm_message*message,const void*packet,size_t length);
extern int gh_rm_notification(const gh_rm_message*message,uint16_t*vmid,unsigned*status);

typedef struct gh_rm_memory_note{
	uint32_t id,handle,tag,label;
	uint16_t vmid;
}gh_rm_memory_note;

extern int gh_rm_memory_notification(const gh_rm_message*message,gh_rm_memory_note*note);

#endif
