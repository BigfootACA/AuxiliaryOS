/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH_HTC_H
#define ATH_HTC_H
#include<stddef.h>
#include<stdint.h>

#define ATH_HTC_ENDPOINTS 9U
#define ATH_HTC_HEADER_SIZE 8U

struct ath_htc_frame{
	const uint8_t*data;
	size_t size,consumed;
	uint8_t endpoint,flags;
	uint16_t credits[ATH_HTC_ENDPOINTS];
};

struct ath_htc_ready{
	uint16_t credits,credit_size;
	uint8_t endpoints,version,bundle;
};

struct ath_htc_service{
	uint16_t id,max_size;
	uint8_t endpoint,status;
};

extern int ath_htc_decode(const void*data,size_t size,struct ath_htc_frame*frame);
extern int ath_htc_ready_parse(const void*data,size_t size,struct ath_htc_ready*ready);
extern int ath_htc_service_parse(const void*data,size_t size,struct ath_htc_service*service);
extern int ath_htc_header(void*data,size_t size,unsigned endpoint,size_t payload,unsigned flags,unsigned sequence);
extern int ath_htc_connect(void*data,size_t size,unsigned service,unsigned flags);
#endif
