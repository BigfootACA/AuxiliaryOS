/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel debugging functions
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stddef.h>
#include<string.h>
#include<elf.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/core/kernel.h>
#include<kernel/task/context.h>
#include<kernel/core/sections.h>
#include<kernel/core/debugging.h>

extern ksym_head symbols;

bool lookup_symbol_off(uintn_t addr,kern_symbol*sym){
	const char*str;
	uint64_t real_addr;
	uintn_t offset=UINTN_MAX;
	ksym*symbol,*match=NULL;
	ksym_head*head=(void*)&symbols_start;
	if(unlikely(!sym))return false;
	if(unlikely(memcmp(
		head->magic,"KSYM",
		sizeof(head->magic)
	)!=0))return false;
	assert(head==&symbols);
	const size_t kl=(void*)&kernel_end-(void*)&kernel_start;
	const uint64_t vks=VIRT_KERNEL_START;
	const uint64_t vke=vks+kl;
	const char*rs=(const char*)head+head->str_off;
	memzero(sym,sizeof(kern_symbol));
	for(uint32_t i=0;i<head->count;i++){
		symbol=&head->symbols[i];
		real_addr=symbol->addr;
		if(real_addr>=vks&&real_addr<=vke)real_addr-=vks;
		if(real_addr>addr||symbol->name<=0)continue;
		if(match&&addr-real_addr<offset)match=NULL;
		if(symbol->size>0&&real_addr+symbol->size<=addr)continue;
		if(addr-real_addr>offset)continue;
		offset=addr-real_addr;
		switch(symbol->type){
			case STT_FUNC:case STT_OBJECT:break;
			default:continue;
		}
		match=symbol;
	}
	if(!match)return false;
	str=rs+match->name;
	if(!*str)return false;
	strncpy(sym->name,str,sizeof(sym->name)-1);
	sym->req_addr=addr;
	sym->req_off=offset;
	sym->sym_addr=match->addr;
	sym->sym_size=match->size;
	sym->type=match->type;
	sym->bind=match->bind;
	return true;
}

bool lookup_symbol_mem(uintn_t addr,kern_symbol*sym){
	uintn_t ks=(uintn_t)&kernel_start;
	uintn_t ke=(uintn_t)&kernel_end;
	if(addr<ks||addr>ke)return false;
	return lookup_symbol_off(addr-ks,sym);
}

extern bool platform_valid_address(uintn_t addr,size_t len,mode_t mode);

bool valid_address(
	uintn_t addr,
	size_t len,
	mode_t mode
){
	memory_map item;
	void*start=(void*)addr,*end=start+len;
	if(
		end<(void*)&kernel_end&&
		start>=(void*)&kernel_start
	)return true;
	if(!platform_valid_address(addr,len,mode))return false;
	if(!mm_phy_is_initialized())return false;
	if(!mm_lookup_phy_map_item(&item,addr))return false;
	if(has_flag(mode,S_IROTH)&&!item.flags.bits.readable)return false;
	if(has_flag(mode,S_IWOTH)&&!item.flags.bits.writable)return false;
	if(has_flag(mode,S_IXOTH)&&!item.flags.bits.executable)return false;
	if(addr-item.base+len>item.size)return false;
	return true;
}

uintn_t*stack_backtrace_alloc(int skip,int*cnt){
	if(cnt)*cnt=0;
	int r=stack_backtrace(skip+1,NULL,0);
	if(unlikely(r<=0))return NULL;
	size_t len=(r+1)*sizeof(uintn_t);
	uintn_t*buff=zalloc(len);
	r=stack_backtrace(skip+1,buff,len);
	if(unlikely(r<=0)){
		free(buff);
		buff=NULL;
	}else if(cnt)*cnt=r;
	return buff;
}

uintn_t*stack_backtrace_context_alloc(cpu_context*ctx,int skip,int*cnt){
	if(cnt)*cnt=0;
	int r=stack_backtrace_context(ctx,skip,NULL,0);
	if(unlikely(r<=0))return NULL;
	size_t len=(r+1)*sizeof(uintn_t);
	uintn_t*buff=zalloc(len);
	r=stack_backtrace_context(ctx,skip,buff,len);
	if(unlikely(r<=0)){
		free(buff);
		buff=NULL;
	}else if(cnt)*cnt=r;
	return buff;
}

void address_stringify(
	uintn_t addr,
	char*buff,
	size_t len
){
	uintn_t off;
	kern_symbol sym;
	memory_map item;
	if(unlikely(!buff))return;
	if(unlikely(len<=0))return;
	memzero(buff,len);
	uintn_t ks=(uintn_t)&kernel_start;
	uintn_t ke=(uintn_t)&kernel_end;
	if(addr>=ks&&addr<ke){
		off=addr-ks;
		snlprintf(buff,len-1,"kernel+0x%"FMT_HN,off);
		if(lookup_symbol_off(off,&sym))snlprintf(
			buff,len-1,
			" %s+0x%"FMT_H32,
			sym.name,sym.req_off
		);
	}else if(
		mm_phy_is_initialized()&&
		mm_lookup_phy_map_item(&item,addr)
	){
		off=addr-item.base;
		snlprintf(buff,len-1,"memory %s+0x%"FMT_HN,item.name,off);
	}else if(addr==0)snlprintf(buff,len-1,"null pointer");
	else snlprintf(buff,len-1,"unknown address");
}

void stack_backtrace_print_from(log_level level,uintn_t*backtrace,int cnt){
	char buff[1024];
	if(unlikely(!backtrace))return;
	if(unlikely(cnt<=0))return;
	log_print(level,"Stack backtrace:");
	for(int i=0;i<cnt;i++){
		memzero(buff,sizeof(buff));
		address_stringify(backtrace[i],buff,sizeof(buff));
		log_printf(level,"  #%d 0x%"FMT_HN" %s",i,backtrace[i],buff);
	}
}

void stack_backtrace_print(log_level level,int skip){
	uintn_t*bt;
	int cnt=0;
	bt=stack_backtrace_alloc(skip+1,&cnt);
	if(unlikely(!bt))return;
	stack_backtrace_print_from(level,bt,cnt);
	free(bt);
}

void stack_backtrace_context_print(log_level level,cpu_context*ctx,int skip){
	uintn_t*bt;
	int cnt=0;
	bt=stack_backtrace_context_alloc(ctx,skip,&cnt);
	if(unlikely(!bt))return;
	stack_backtrace_print_from(level,bt,cnt);
	free(bt);
}
