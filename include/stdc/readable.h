/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Size readable string generate
 *
 */

#ifndef _READABLE_H
#define _READABLE_H
#ifdef __cplusplus
extern "C"{
#endif
extern const char*size_units_b[];
extern const char*size_units_ib[];
extern const char*size_units_ibs[];
extern const char*size_units_hz[];
#if defined(HAVE_size_t)
extern const char*readable_int_units(char*buf,size_t len,uint64_t val,const char**units,size_t blk);
extern const char*readable_float_units(char*buf,size_t len,uint64_t val,const char**units,size_t blk);
#define readable_int(buf,val) readable_int_units(buf,sizeof(buff),val,size_units_ib,1024)
#define readable_int_hz(buf,val) readable_int_units(buf,sizeof(buff),val,size_units_hz,1000)
#define readable_float(buf,val) readable_float_units(buf,sizeof(buff),val,size_units_ib,1024)
#define readable_float_hz(buf,val) readable_float_units(buf,sizeof(buff),val,size_units_hz,1000)
#endif
#ifdef __cplusplus
}
#endif
#endif
