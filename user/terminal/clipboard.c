/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define TERMINAL_CLIPBOARD_READ_ATTEMPTS 3U

static bool terminal_multiply_size(size_t first,size_t second,size_t*result){
	if(first&&second>SIZE_MAX/first)return false;
	*result=first*second;
	return true;
}

static size_t terminal_encode(uint32_t code,char text[4]){
	if(code<0x80){text[0]=(char)code;return 1;}
	if(code<0x800){
		text[0]=(char)(0xc0|(code>>6)),text[1]=(char)(0x80|(code&0x3f));
		return 2;
	}
	if(code<0x10000){
		text[0]=(char)(0xe0|(code>>12));
		text[1]=(char)(0x80|((code>>6)&0x3f)),text[2]=(char)(0x80|(code&0x3f));
		return 3;
	}
	text[0]=(char)(0xf0|(code>>18)),text[1]=(char)(0x80|((code>>12)&0x3f));
	text[2]=(char)(0x80|((code>>6)&0x3f)),text[3]=(char)(0x80|(code&0x3f));
	return 4;
}

static void terminal_clipboard_replace(
	terminal_app*app,char*text,size_t length,uint64_t generation
){
	free(app->clipboard);
	app->clipboard=text,app->clipboard_length=length;
	app->clipboard_generation=generation;
}

static bool terminal_system_clipboard_available(const terminal_app*app){
	return app->window_alive&&gui_window_client_is_open(app->client)&&
		(app->client->caps.features&WINDOW_FEATURE_CLIPBOARD);
}

int terminal_app_clipboard_refresh(terminal_app*app){
	gui_window_clipboard_status status;
	gui_window_clipboard_read read;
	char*copy;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(!terminal_system_clipboard_available(app))return 0;
	for(unsigned attempt=0;attempt<TERMINAL_CLIPBOARD_READ_ATTEMPTS;attempt++){
		if(gui_window_client_clipboard_query(app->client,&status)<0)return -1;
		if(status.format==WINDOW_CLIPBOARD_FORMAT_NONE){
			terminal_clipboard_replace(app,NULL,0,status.generation);
			return 0;
		}
		if(status.length>SIZE_MAX-1){errno=EOVERFLOW;return -1;}
		if(!(copy=malloc((size_t)status.length+1)))return -1;
		if(gui_window_client_clipboard_read_text(
			app->client,status.generation,copy,(size_t)status.length,false,&read
		)<0){
			int saved=errno;
			free(copy);
			if(saved==EAGAIN||saved==ENOSPC)continue;
			errno=saved;
			return -1;
		}
		if(read.generation!=status.generation||read.length!=status.length||
			read.copied!=status.length){
			free(copy);
			errno=EPROTO;
			return -1;
		}
		copy[read.copied]=0;
		terminal_clipboard_replace(app,copy,(size_t)read.copied,read.generation);
		return 0;
	}
	errno=EAGAIN;
	return -1;
}

int terminal_app_copy_selection(terminal_app*app){
	terminal_selection_point first,last;
	char*copy,*at;
	size_t line_count,row_capacity,total;
	if(!app||!terminal_selection_available(app)){errno=EINVAL;return -1;}
	terminal_selection_bounds(app,&first,&last);
	line_count=(size_t)(last.line-first.line+1);
	if(!terminal_multiply_size(
		app->screen.columns,4U*(GUI_TERMINAL_MAX_COMBINING+1U),&row_capacity
	)||
		row_capacity==SIZE_MAX||!terminal_multiply_size(line_count,row_capacity+1,&total)||
		total==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(!(copy=malloc(total+1)))return -1;
	at=copy;
	for(uint64_t line=first.line;;line++){
		const gui_terminal_cell*cells=terminal_line_at(app,line);
		size_t begin=line==first.line?first.column:0;
		size_t end=line==last.line?last.column+1:app->screen.columns;
		if(!cells){free(copy);errno=ERANGE;return -1;}
		if(begin&&cells[begin].continuation)begin--;
		while(end>begin&&(cells[end-1].continuation||
			(cells[end-1].code==' '&&!cells[end-1].combining_count)))end--;
		for(size_t column=begin;column<end;column++){
			char text[4];
			size_t length;
			if(cells[column].continuation)continue;
			length=terminal_encode(cells[column].code?:' ',text);
			memcpy(at,text,length),at+=length;
			for(size_t index=0;index<cells[column].combining_count;index++){
				length=terminal_encode(cells[column].combining[index],text);
				memcpy(at,text,length),at+=length;
			}
		}
		if(line==last.line)break;
		*at++='\n';
	}
	*at=0;
	terminal_clipboard_replace(app,copy,(size_t)(at-copy),0);
	if(!terminal_system_clipboard_available(app))return 0;
	if(gui_window_client_clipboard_set_text(
		app->client,app->clipboard,app->clipboard_length,&app->clipboard_generation
	)<0){
		/* The text stays copied here; only the system clipboard missed it. */
		app->clipboard_generation=0;
		app->clipboard_failed=app->dirty=true;
	}
	return 0;
}

int terminal_app_paste(terminal_app*app){
	static const char begin[]="\033[200~",end[]="\033[201~";
	size_t framing,total;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(terminal_system_clipboard_available(app)){
		/*
		 * Prefer the system selection. Failures must not paste a stale local
		 * snapshot that disagrees with the compositor, nor end the terminal.
		 */
		if(terminal_app_clipboard_refresh(app)<0){
			app->clipboard_failed=app->dirty=true;
			return 0;
		}
	}
	if(!app->clipboard_length)return 0;
	framing=app->screen.bracketed_paste?(sizeof(begin)-1)+(sizeof(end)-1):0;
	if(app->clipboard_length>SIZE_MAX-framing){errno=EOVERFLOW;return -1;}
	total=app->clipboard_length+framing;
	if(app->pty_fd<0||app->pty_eof){errno=EPIPE;return -1;}
	if(terminal_input_reserve(app,total)<0)return -1;
	if(app->screen.bracketed_paste){
		memcpy(app->input_buffer+app->input_length,begin,sizeof(begin)-1);
		app->input_length+=sizeof(begin)-1;
	}
	for(size_t index=0;index<app->clipboard_length;index++){
		/* An escape in the pasted text could end the bracket and have the rest typed as commands. */
		if(app->screen.bracketed_paste&&app->clipboard[index]=='\033')continue;
		app->input_buffer[app->input_length++]=app->clipboard[index];
	}
	if(app->screen.bracketed_paste){
		memcpy(app->input_buffer+app->input_length,end,sizeof(end)-1);
		app->input_length+=sizeof(end)-1;
	}
	return 0;
}
