/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _REGEX_H
#define _REGEX_H

#ifdef __cplusplus
extern "C"{
#endif

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>

typedef intptr_t regoff_t;

typedef struct re_pattern_buffer{
	size_t re_nsub;
	void*__opaque;
	void*__padding[4];
	size_t __nsub2;
	char __padding2;
}regex_t;

typedef struct regmatch{
	regoff_t rm_so;
	regoff_t rm_eo;
}regmatch_t;

#define REG_EXTENDED 1
#define REG_ICASE    2
#define REG_NEWLINE  4
#define REG_NOSUB    8

#define REG_NOTBOL   1
#define REG_NOTEOL   2

#define REG_OK       0
#define REG_NOMATCH  1
#define REG_BADPAT   2
#define REG_ECOLLATE 3
#define REG_ECTYPE   4
#define REG_EESCAPE  5
#define REG_ESUBREG  6
#define REG_EBRACK   7
#define REG_EPAREN   8
#define REG_EBRACE   9
#define REG_BADBR    10
#define REG_ERANGE   11
#define REG_ESPACE   12
#define REG_BADRPT   13

#ifdef __cplusplus
#define REGEX_RESTRICT
#else
#define REGEX_RESTRICT restrict
#endif

extern int regcomp(regex_t*REGEX_RESTRICT,const char*REGEX_RESTRICT,int);
extern int regexec(
	const regex_t*REGEX_RESTRICT,const char*REGEX_RESTRICT,size_t,
	regmatch_t*REGEX_RESTRICT,int
);
extern void regfree(regex_t*);
extern size_t regerror(
	int,const regex_t*REGEX_RESTRICT,char*REGEX_RESTRICT,size_t
);

#undef REGEX_RESTRICT

#ifdef __cplusplus
}
#endif
#endif
