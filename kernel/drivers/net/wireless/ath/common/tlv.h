/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH_TLV_H
#define ATH_TLV_H
#include<stddef.h>
#include<stdint.h>

struct ath_tlv{unsigned tag;const uint8_t*data;size_t size;};
struct ath_tlv_iter{const uint8_t*data;size_t size;};
extern int ath_tlv_next(struct ath_tlv_iter*iter,struct ath_tlv*tlv);
extern int ath_tlv_put(void*data,size_t capacity,size_t*used,unsigned tag,const void*value,size_t size);
#endif
