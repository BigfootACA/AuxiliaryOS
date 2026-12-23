/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Goodix Berlin-D register layout and framing on SPI, shared with its self test. */
#ifndef GOODIX_BERLIN_WIRE_H
#define GOODIX_BERLIN_WIRE_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

#define BRL_MAX_TOUCH             10U
#define BRL_SPI_WRITE_FLAG        0xf0U
#define BRL_SPI_READ_FLAG         0xf1U
#define BRL_SPI_WRITE_PREFIX      5U
/* Berlin-D: flag, 4 address bytes and 3 dummy bytes. */
#define BRL_SPI_READ_PREFIX       8U
#define BRL_FW_VERSION_ADDR       0x10014U
#define BRL_IC_INFO_ADDR          0x10070U
#define BRL_BOOTOPTION_ADDR       0x10000U
#define BRL_DEV_CONFIRM_VAL       0xaaU
#define BRL_IC_INFO_MAX_LEN       1024U
#define BRL_TOUCH_EVENT           BIT(7)
#define BRL_REQUEST_EVENT         BIT(6)
#define BRL_REQUEST_CODE_RESET    3U
#define BRL_POINT_TYPE_STYLUS_HOVER 1U
#define BRL_POINT_TYPE_STYLUS     3U
#define BRL_HEADER_SIZE           8U
#define BRL_TOUCH_SIZE            8U
#define BRL_CHECKSUM_SIZE         2U
#define BRL_EVENT_SIZE            (BRL_HEADER_SIZE+BRL_TOUCH_SIZE*BRL_MAX_TOUCH+BRL_CHECKSUM_SIZE)
/* Vendor commands: switch the raw-frame (host computing) stream and the coordinate report. */
#define BRL_CMD_LEN               16U
#define BRL_CMD_ACK_OK            0x80U
#define BRL_CMD_RAW_DATA          0x90U
#define BRL_CMD_COORD             0x91U

static inline uint16_t brl_le16(const uint8_t*p){
	return (uint16_t)(p[0]|((uint16_t)p[1]<<8));
}

static inline uint32_t brl_le32(const uint8_t*p){
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

/* A 16-bit byte sum over everything but the trailing little-endian checksum. */
static inline bool brl_checksum_valid(const uint8_t*data,size_t size){
	uint16_t sum=0;
	if(size<BRL_CHECKSUM_SIZE)return false;
	for(size_t i=0;i<size-BRL_CHECKSUM_SIZE;i++)sum=(uint16_t)(sum+data[i]);
	return sum==brl_le16(data+size-BRL_CHECKSUM_SIZE);
}

#endif
