/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Moving data from one file to another: sendfile, splice, copy_file_range
 *
 * What the input is left with is what did not reach the output, whether the
 * output took less, failed, or a signal came. A file is read at a position
 * that moves by what was written. A pipe is read from only once the output has
 * taken the data. Anything else gives its data up when read: into a pipe it is
 * read only for room there is, else what an output refuses of it is lost.
 */
#include"fs.h"
#include<fcntl.h>
#include<limits.h>
#include<kernel/fs/pipe.h>
#include<kernel/task/task.h>

typedef struct file_transfer{
	file*in,*out;
	off_t*out_off;
	char*buffer;
	bool from_pipe,to_pipe;
	// the input is read at this position
	bool positioned;
	off_t at;
}file_transfer;

static int transfer_write(file_transfer*t,size_t done,size_t got,size_t*put){
	return t->out_off?file_write_at(t->out,*t->out_off+(off_t)done,t->buffer,got,put):
		file_write(t->out,t->buffer,got,put);
}

static int transfer_read(file_transfer*t,size_t done,size_t want,size_t*got){
	return t->positioned?file_read_at(t->in,t->at+(off_t)done,t->buffer,want,got):
		file_read(t->in,t->buffer,want,got);
}

// up to want bytes; none written without an error is the end of the input, or that another writer took the room
static int transfer_step(file_transfer*t,size_t done,size_t want,bool wait,size_t*got,size_t*put){
	bool hold=!t->positioned&&!t->from_pipe;
	int r;
	if(t->to_pipe&&(r=pipe_put_begin(t->out,want,wait,hold,&want)))return r;
	r=t->from_pipe?pipe_take_begin(t->in,t->buffer,want,wait,got):transfer_read(t,done,want,got);
	if(t->to_pipe){
		size_t size=r?0:*got;
		if(size||hold)*put=pipe_put(t->out,t->buffer,size,hold);
	}else if(!r&&*got){
		r=transfer_write(t,done,*got,put);
		// gone, so it cannot be read again by the call made again
		if(hold&&*put<*got)syscall_restart_forget();
	}
	if(t->from_pipe&&*got)pipe_take_end(t->in,*put);
	return r;
}

int file_transfer_data(
	file*in,off_t*in_off,file*out,off_t*out_off,
	size_t size,bool whole,size_t*moved
){
	file_transfer t={.in=in,.out=out,.out_off=out_off,.from_pipe=file_is_pipe(in),.to_pipe=file_is_pipe(out)};
	size_t done=0;
	off_t end;
	int r;
	*moved=0;
	if((r=security_file_permission(in,FILE_READ))||(r=security_file_permission(out,FILE_WRITE)))return r;
	if(!has_bit(in->flags,FILE_READ)||!has_bit(out->flags,FILE_WRITE))return EBADF;
	if(t.from_pipe&&t.to_pipe&&pipe_same(in,out))return EINVAL;
	if(in_off)t.positioned=true,t.at=*in_off;
	else if(!t.from_pipe&&in->positional_io)t.positioned=!file_seek(in,0,SEEK_CUR,&t.at);
	if(t.positioned)size=MIN(size,(uint64_t)(INT64_MAX-t.at));
	if(!size)return 0;
	if(!(t.buffer=malloc(PAGE_SIZE)))return ENOMEM;
	while(done<size){
		size_t got=0,put=0;
		r=transfer_step(&t,done,MIN(size-done,(size_t)PAGE_SIZE),whole||!done,&got,&put);
		done+=put;
		if(r||!got)break;
		if(put<got&&!t.to_pipe)break;
		// there is no telling whether reading more would block
		if(!whole&&!t.positioned&&!t.from_pipe)break;
	}
	free(t.buffer);
	if(done){
		if(in_off)*in_off+=(off_t)done;
		else if(t.positioned)(void)file_seek(in,t.at+(off_t)done,SEEK_SET,&end);
		if(out_off)*out_off+=(off_t)done;
	}
	*moved=done;
	return done?0:r;
}
