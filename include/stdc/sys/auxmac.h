/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_AUXMAC_H
#define _SYS_AUXMAC_H
#include <errno.h>
#include <string.h>
#include <linux/lsm.h>
#include <stdc/syscall.h>

#define AUXMAC_CONTEXT_MAX 96

static inline int auxmac_set_context(unsigned int attr,const char *name)
{
	_Alignas(struct lsm_ctx) unsigned char data[sizeof(struct lsm_ctx)+AUXMAC_CONTEXT_MAX]={0};
	struct lsm_ctx *ctx=(void *)data;
	size_t size=strlen(name)+1;
	if(size>AUXMAC_CONTEXT_MAX)return E2BIG;
	ctx->id=LSM_ID_AUXTE;
	ctx->len=sizeof(*ctx)+size;
	ctx->ctx_len=size;
	memcpy(ctx->ctx,name,size);
	return -syscall(SYS_lsm_set_self_attr,attr,ctx,ctx->len,0,0,0);
}

static inline int auxmac_get_context(char *name,size_t capacity)
{
	_Alignas(struct lsm_ctx) unsigned char data[sizeof(struct lsm_ctx)+AUXMAC_CONTEXT_MAX]={0};
	struct lsm_ctx *ctx=(void *)data;
	uint32_t size=sizeof(data);
	ctx->id=LSM_ID_AUXTE;
	long n=syscall(SYS_lsm_get_self_attr,LSM_ATTR_CURRENT,ctx,&size,LSM_FLAG_SINGLE,0,0);
	if(n<0)return -n;
	if(n!=1||!ctx->ctx_len||ctx->ctx_len>AUXMAC_CONTEXT_MAX||ctx->ctx_len>capacity||ctx->ctx[ctx->ctx_len-1])return EINVAL;
	memcpy(name,ctx->ctx,ctx->ctx_len);
	return 0;
}
#endif
