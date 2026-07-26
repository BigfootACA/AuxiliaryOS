/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Path process functions
 *
 */

#ifndef _PATH_H
#define _PATH_H
#ifdef __cplusplus
extern "C"{
#endif
#if defined(HAVE_size_t)
extern size_t path_resolve(char*buff,size_t size,char sep,const char*path);
extern size_t path_merge(char*buff,size_t size,char sep,const char*path1,const char*path2);
extern const char*path_basename(char*buff,size_t size,const char*path,size_t len);
extern const char*path_dirname(char*buff,size_t size,const char*path,size_t len);
#endif
#ifdef __cplusplus
}
#endif
#endif
