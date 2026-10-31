/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>
#include"scrollback.h"

static vconsole_scrollback_row*vconsole_scrollback_row_at(
	vconsole_scrollback*sb,size_t index
){
	return &sb->rows[(sb->row_head+index)%sb->row_capacity];
}

static void vconsole_scrollback_evict(vconsole_scrollback*sb){
	vconsole_scrollback_row*row;
	if(!sb->row_count)return;
	row=vconsole_scrollback_row_at(sb,0);
	sb->head=(sb->head+row->length)%sb->capacity;
	sb->used-=row->length;
	sb->row_head=(sb->row_head+1U)%sb->row_capacity;
	sb->row_count--;
}

static vconsole_scrollback_row*vconsole_scrollback_push(vconsole_scrollback*sb){
	vconsole_scrollback_row*row;
	if(sb->row_count>=sb->row_capacity)vconsole_scrollback_evict(sb);
	row=vconsole_scrollback_row_at(sb,sb->row_count++);
	row->start=(uint32_t)((sb->head+sb->used)%sb->capacity);
	row->length=0;
	return row;
}

static void vconsole_scrollback_append(vconsole_scrollback*sb,char ch){
	vconsole_scrollback_row*row;
	if(!sb->row_count)vconsole_scrollback_push(sb);
	row=vconsole_scrollback_row_at(sb,sb->row_count-1U);
	if(row->length>=sb->width)row=vconsole_scrollback_push(sb);
	while(sb->used>=sb->capacity){
		if(sb->row_count>1)vconsole_scrollback_evict(sb);
		else{
			sb->head=(sb->head+1U)%sb->capacity;
			sb->used--;
			if(row->length)row->length--;
			row->start=(uint32_t)((row->start+1U)%sb->capacity);
		}
		row=vconsole_scrollback_row_at(sb,sb->row_count-1U);
	}
	sb->data[(sb->head+sb->used)%sb->capacity]=ch;
	sb->used++;
	row->length++;
}

int vconsole_scrollback_init(
	vconsole_scrollback*sb,size_t width,size_t capacity,size_t rows
){
	if(unlikely(!sb||!capacity||!rows))RET(EINVAL);
	memzero(sb,sizeof(*sb));
	if(unlikely(!(sb->data=malloc(capacity))))RET(ENOMEM);
	if(unlikely(!(sb->rows=calloc(rows,sizeof(*sb->rows))))){
		free(sb->data);
		sb->data=NULL;
		RET(ENOMEM);
	}
	sb->capacity=capacity;
	sb->row_capacity=rows;
	sb->width=width?width:1;
	spinlock_init(&sb->lock);
	vconsole_scrollback_push(sb);
	RET(0);
}

void vconsole_scrollback_free(vconsole_scrollback*sb){
	if(!sb)return;
	free(sb->data);
	free(sb->rows);
	memzero(sb,sizeof(*sb));
}

void vconsole_scrollback_resize(vconsole_scrollback*sb,size_t width){
	uintn_t flags;
	if(!sb)return;
	flags=spinlock_lock_irqsave(&sb->lock);
	sb->width=width?width:1;
	spinlock_unlock_irqrestore(&sb->lock,flags);
}

void vconsole_scrollback_putc(vconsole_scrollback*sb,uint8_t ch){
	vconsole_scrollback_row*row;
	size_t stop,spaces;
	uintn_t flags;
	if(unlikely(!sb||!sb->data||!sb->rows))return;
	flags=spinlock_lock_irqsave(&sb->lock);
	switch(ch){
		case '\r':goto out;
		case '\n':vconsole_scrollback_push(sb);goto out;
		case '\t':
			row=vconsole_scrollback_row_at(sb,sb->row_count-1U);
			stop=(row->length+8U)&~(size_t)7U;
			spaces=stop-row->length;
			while(spaces--)vconsole_scrollback_append(sb,' ');
			goto out;
		default:break;
	}
	if(ch<0x20U||ch>0x7eU)goto out;
	vconsole_scrollback_append(sb,(char)ch);
out:
	spinlock_unlock_irqrestore(&sb->lock,flags);
}

size_t vconsole_scrollback_rows(vconsole_scrollback*sb){
	size_t rows=0;
	uintn_t flags;
	if(!sb)return 0;
	flags=spinlock_lock_irqsave(&sb->lock);
	rows=sb->row_count;
	spinlock_unlock_irqrestore(&sb->lock,flags);
	return rows;
}

size_t vconsole_scrollback_back_limit(vconsole_scrollback*sb,size_t viewport){
	size_t limit=0;
	uintn_t flags;
	if(unlikely(!sb||!viewport))return 0;
	flags=spinlock_lock_irqsave(&sb->lock);
	if(sb->row_count>viewport)limit=sb->row_count-viewport;
	spinlock_unlock_irqrestore(&sb->lock,flags);
	return limit;
}

static size_t vconsole_scrollback_snapshot_locked(
	vconsole_scrollback*sb,size_t start,size_t count,
	char*data,size_t stride,size_t*lengths
){
	size_t written=0;
	if(unlikely(!sb||!data||!stride||!lengths))return 0;
	if(start>=sb->row_count)return 0;
	for(;written<count&&start+written<sb->row_count;written++){
		vconsole_scrollback_row*row=vconsole_scrollback_row_at(sb,start+written);
		size_t length=MIN((size_t)row->length,stride);
		size_t first=MIN(length,sb->capacity-row->start);
		memcpy(data+written*stride,sb->data+row->start,first);
		memcpy(data+written*stride+first,sb->data,length-first);
		lengths[written]=length;
	}
	return written;
}

size_t vconsole_scrollback_snapshot(
	vconsole_scrollback*sb,size_t start,size_t count,
	char*data,size_t stride,size_t*lengths
){
	size_t written;
	uintn_t flags;
	if(unlikely(!sb))return 0;
	flags=spinlock_lock_irqsave(&sb->lock);
	written=vconsole_scrollback_snapshot_locked(sb,start,count,data,stride,lengths);
	spinlock_unlock_irqrestore(&sb->lock,flags);
	return written;
}

size_t vconsole_scrollback_snapshot_tail(
	vconsole_scrollback*sb,size_t back,size_t viewport,
	char*data,size_t stride,size_t*lengths,size_t*actual_back
){
	size_t total,live,start,count,written;
	uintn_t flags;
	if(actual_back)*actual_back=0;
	if(unlikely(!sb||!data||!stride||!lengths||!viewport))return 0;
	flags=spinlock_lock_irqsave(&sb->lock);
	total=sb->row_count;
	live=total>viewport?total-viewport:0;
	back=MIN(back,live);
	start=live-back;
	count=MIN(viewport,total-start);
	written=vconsole_scrollback_snapshot_locked(
		sb,start,count,data,stride,lengths
	);
	if(actual_back)*actual_back=back;
	spinlock_unlock_irqrestore(&sb->lock,flags);
	return written;
}

static int vconsole_scrollback_draw_text(
	vconsole*con,size_t row,size_t column,const char*text,size_t len
){
	int r;
	for(size_t i=0;i<len&&column+i<con->cols_cnt;i++){
		uint8_t ch=(uint8_t)text[i];
		if(ch<0x20U||ch>0x7eU)ch='?';
		if((r=vconsole_draw_char_at(con,row,column+i,ch))!=0)return r;
	}
	RET(0);
}

static int vconsole_scrollback_draw_page(
	vconsole*con,vconsole_scrollback*sb,size_t back,size_t rows
){
	char*data=NULL;
	size_t*lengths=NULL,columns,copied,actual_back=0;
	int r;
	columns=con->cols_cnt;
	if(!rows||!columns)RET(ENOSPC);
	if(rows>SIZE_MAX/columns||rows>SIZE_MAX/sizeof(*lengths))RET(EOVERFLOW);
	if(unlikely(!(data=malloc(rows*columns))))RET(ENOMEM);
	if(unlikely(!(lengths=malloc(rows*sizeof(*lengths))))){
		r=ENOMEM;
		goto out;
	}
	memzero(data,rows*columns);
	copied=vconsole_scrollback_snapshot_tail(
		sb,back,rows,data,columns,lengths,&actual_back
	);
	if((r=screen_clear(con->screen))!=0)goto out;
	for(size_t row=0;row<copied;row++){
		size_t len=MIN(lengths[row],columns);
		if((r=vconsole_scrollback_draw_text(con,row,0,data+row*columns,len))!=0)goto out;
	}
	if(back&&actual_back){
		char text[64];
		size_t len,col;
		area wipe;
		snprintf(text,sizeof(text),"scrolled -%"FMT_S" lines",actual_back);
		len=strlen(text);
		if(len>columns)len=columns;
		col=columns-len;
		wipe=(area){{col*con->char_width,0},{(col+len)*con->char_width,con->char_height}};
		if((r=screen_fill_block(con->screen,&wipe,color_black))!=0)goto out;
		if((r=vconsole_scrollback_draw_text(con,0,col,text,len))!=0)goto out;
	}
	if((r=screen_flush(con->screen))==0)r=0;
out:
	free(lengths);
	free(data);
	return r;
}

int vconsole_scrollback_draw(
	vconsole*con,vconsole_scrollback*sb,size_t back,bool marker
){
	int r;
	size_t total,rows;
	if(unlikely(!con||!con->screen||!sb))RET(EINVAL);
	if(unlikely((r=vconsole_sync_screen(con))!=0))return r;
	vconsole_scrollback_resize(sb,con->cols_cnt);
	total=vconsole_scrollback_rows(sb);
	rows=MIN(con->rows_cnt,total);
	return vconsole_scrollback_draw_page(con,sb,marker?back:0,rows);
}

int vconsole_scrollback_draw_live(vconsole*con,vconsole_scrollback*sb){
	int r;
	char*data=NULL;
	size_t*lengths=NULL;
	size_t total,rows,last_len=0,columns,copied;
	if(unlikely(!con||!con->screen||!sb))RET(EINVAL);
	if(unlikely((r=vconsole_sync_screen(con))!=0))return r;
	vconsole_scrollback_resize(sb,con->cols_cnt);
	total=vconsole_scrollback_rows(sb);
	rows=MIN(con->rows_cnt,total);
	columns=con->cols_cnt;
	if(rows&&columns&&rows<=SIZE_MAX/columns&&rows<=SIZE_MAX/sizeof(*lengths)){
		data=malloc(rows*columns);
		lengths=malloc(rows*sizeof(*lengths));
	}
	if(data&&lengths){
		copied=vconsole_scrollback_snapshot_tail(
			sb,0,rows,data,columns,lengths,NULL
		);
		if(copied)last_len=MIN(lengths[copied-1U],columns);
	}
	free(lengths);
	free(data);
	if((r=vconsole_scrollback_draw_page(con,sb,0,rows))!=0)return r;
	con->cur_row=rows?rows-1U:0;
	con->cur_col=last_len;
	RET(0);
}
