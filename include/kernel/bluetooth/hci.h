/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_HCI_H
#define _KERNEL_BLUETOOTH_HCI_H
#include<stdint.h>

typedef struct bdaddr_t{uint8_t b[6];}bdaddr_t;

#define HCI_COMMAND_PKT 0x01
#define HCI_ACLDATA_PKT 0x02
#define HCI_EVENT_PKT 0x04
#define HCI_MAX_ACL_SIZE 4096U
#define HCI_INIT_TIMEOUT 2000U
#define HCI_MAX_NAME_LENGTH 248U

#define HCI_OP_INQUIRY 0x0401
#define HCI_OP_INQUIRY_CANCEL 0x0402
#define HCI_OP_DISCONNECT 0x0406
#define HCI_OP_SET_EVENT_MASK 0x0c01
#define HCI_OP_RESET 0x0c03
#define HCI_OP_WRITE_LOCAL_NAME 0x0c13
#define HCI_OP_WRITE_INQUIRY_MODE 0x0c45
#define HCI_OP_WRITE_LE_HOST_SUPPORTED 0x0c6d
#define HCI_OP_READ_LOCAL_VERSION 0x1001
#define HCI_OP_READ_LOCAL_FEATURES 0x1003
#define HCI_OP_READ_BUFFER_SIZE 0x1005
#define HCI_OP_READ_BD_ADDR 0x1009
#define HCI_OP_LE_SET_EVENT_MASK 0x2001
#define HCI_OP_LE_READ_BUFFER_SIZE 0x2002
#define HCI_OP_LE_READ_LOCAL_FEATURES 0x2003
#define HCI_OP_LE_SET_SCAN_PARAM 0x200b
#define HCI_OP_LE_SET_SCAN_ENABLE 0x200c

#define HCI_EV_INQUIRY_COMPLETE 0x01
#define HCI_EV_INQUIRY_RESULT 0x02
#define HCI_EV_CONN_COMPLETE 0x03
#define HCI_EV_DISCONN_COMPLETE 0x05
#define HCI_EV_CMD_COMPLETE 0x0e
#define HCI_EV_CMD_STATUS 0x0f
#define HCI_EV_INQUIRY_RESULT_WITH_RSSI 0x22
#define HCI_EV_EXTENDED_INQUIRY_RESULT 0x2f
#define HCI_EV_LE_META 0x3e
#define HCI_EV_VENDOR 0xff
#define HCI_EV_LE_CONN_COMPLETE 0x01
#define HCI_EV_LE_ADVERTISING_REPORT 0x02

static inline uint16_t bt_get_le16(const void*data){
	const uint8_t*p=data;
	return (uint16_t)p[0]|((uint16_t)p[1]<<8);
}
static inline uint32_t bt_get_le32(const void*data){
	const uint8_t*p=data;
	return (uint32_t)bt_get_le16(p)|((uint32_t)bt_get_le16(p+2)<<16);
}
static inline void bt_put_le16(void*data,uint16_t value){
	uint8_t*p=data;
	p[0]=value;p[1]=value>>8;
}
static inline void bt_put_le32(void*data,uint32_t value){
	uint8_t*p=data;
	bt_put_le16(p,value);bt_put_le16(p+2,value>>16);
}
static inline void bt_put_le64(void*data,uint64_t value){
	uint8_t*p=data;
	for(unsigned i=0;i<8;i++)p[i]=value>>(i*8);
}
#endif
