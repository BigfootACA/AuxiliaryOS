/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH_FIRMWARE_H
#define ATH_FIRMWARE_H
#include<kernel/firmware/firmware.h>

struct ath_board_data{
	const firmware*fw;
	const uint8_t*data;
	size_t size;
};

extern int ath_board_parse(const void*data,size_t size,const char*magic,
	const char*name,unsigned type,const uint8_t**out,size_t*length);
extern int ath_board_fetch(struct ath_board_data*bd,device*dev,const char*directory,
	const char*magic,const char*name,const char*fallback,unsigned type);
extern void ath_board_release(struct ath_board_data*bd);
extern int ath_board_filename(uint32_t board,bool elf,char*name,size_t size);
#endif
