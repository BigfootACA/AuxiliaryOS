/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/file-chooser.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define GUI_FILE_CHOOSER_BUS_PATH "/system/portal"

struct gui_file_chooser_call{
	gui_file_chooser_done_fn done;
	void*opaque;
	int handle;
	struct gui_file_chooser_call*next;
};

static gui_file_chooser_call*gui_file_chooser_calls;

static void gui_file_chooser_untrack(gui_file_chooser_call*call){
	for(gui_file_chooser_call**at=&gui_file_chooser_calls;*at;at=&(*at)->next)
		if(*at==call){*at=call->next;return;}
}

static void gui_file_chooser_answer(int bus,int handle,const ipcbus_message*msg,void*opaque){
	gui_file_chooser_call*call=opaque;
	gui_file_chooser_result result={0};
	int error=msg->error?:-msg->status;
	(void)bus;(void)handle;
	gui_file_chooser_untrack(call);
	result.files=calloc(GUI_FILE_CHOOSER_FILES_MAX,sizeof(*result.files));
	if(!result.files)error=ENOMEM;
	if(!error){
		ipcbus_view files=ipcbus_view_get(msg->value,"files");
		size_t count=ipcbus_view_count(files);
		bool accepted=false;
		if(!ipcbus_view_bool(ipcbus_view_get(msg->value,"accepted"),&accepted))error=EPROTO;
		else if(accepted&&(ipcbus_view_type(files)!=IPCBUS_TYPE_ARRAY||!count||
			count>GUI_FILE_CHOOSER_FILES_MAX))error=EPROTO;
		else if(!accepted&&count)error=EPROTO;
		for(size_t i=0;!error&&accepted&&i<count;i++){
			ipcbus_view item=ipcbus_view_at(files,i),path=ipcbus_view_get(item,"path");
			const char*text;
			size_t length;
			int fd=ipcbus_view_fd(ipcbus_view_get(item,"fd"));
			if(!(text=ipcbus_view_string(path,&length))||!length||
				length>=sizeof(result.files[i].path)||fd<0||
				(result.files[i].fd=fcntl(fd,F_DUPFD_CLOEXEC,3))<0){error=EPROTO;break;}
			memcpy(result.files[i].path,text,length);
			result.files[i].path[length]=0;
			result.count++;
		}
		if(!error&&!accepted)error=ECANCELED;
	}
	if(error)for(size_t i=0;i<result.count;i++)close(result.files[i].fd);
	if(call->done)call->done(call->opaque,error,error?NULL:&result);
	free(result.files);
	free(call);
}

gui_file_chooser_call*gui_file_chooser_request(
	int bus,const struct gui_file_chooser_options*options,
	gui_file_chooser_done_fn done,void*opaque
){
	static const char*const modes[]={"open","save","folder"};
	gui_file_chooser_call*call;
	ipcbus_writer writer;
	int handle;
	if(bus<0||!options||options->mode>GUI_FILE_CHOOSER_FOLDER||!done||
		options->filter_count>GUI_FILE_CHOOSER_FILTERS_MAX||
		(options->filter_count&&!options->filters)){errno=EINVAL;return NULL;}
	if(!(call=calloc(1,sizeof(*call))))return NULL;
	call->done=done,call->opaque=opaque;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"mode");ipcbus_write_string(&writer,modes[options->mode]);
	ipcbus_write_key(&writer,"title");ipcbus_write_string(&writer,options->title?:"Choose a file");
	ipcbus_write_key(&writer,"currentFolder");ipcbus_write_string(&writer,options->current_folder?:"");
	ipcbus_write_key(&writer,"currentName");ipcbus_write_string(&writer,options->current_name?:"");
	ipcbus_write_key(&writer,"multiple");ipcbus_write_bool(&writer,options->multiple&&options->mode==GUI_FILE_CHOOSER_OPEN);
	ipcbus_write_key(&writer,"filters");ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<options->filter_count;i++){
		if(!options->filters[i]||!options->filters[i][0]||
			strlen(options->filters[i])>=GUI_FILE_CHOOSER_FILTER_NAME_MAX){
			errno=EINVAL;ipcbus_writer_fini(&writer);free(call);return NULL;
		}
		ipcbus_write_string(&writer,options->filters[i]);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;ipcbus_writer_fini(&writer);free(call);return NULL;}
	handle=ipcbus_call_method_async_writer(
		bus,GUI_FILE_CHOOSER_BUS_PATH,"FileChooser",&writer,0,
		gui_file_chooser_answer,call
	);
	ipcbus_writer_fini(&writer);
	if(handle<0)free(call),call=NULL;
	else call->handle=handle,call->next=gui_file_chooser_calls,gui_file_chooser_calls=call;
	return call;
}

int gui_file_chooser_cancel(gui_file_chooser_call*call){
	gui_file_chooser_call**at;
	if(!call){errno=EINVAL;return -1;}
	for(at=&gui_file_chooser_calls;*at&&*at!=call;at=&(*at)->next);
	if(!*at){errno=ENOENT;return -1;}
	gui_file_chooser_untrack(call);
	(void)ipcbus_close(call->handle);
	if(call->done)call->done(call->opaque,ECANCELED,NULL);
	free(call);
	return 0;
}

int gui_file_chooser_open_path(int bus,const char*path){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int fd=-1,saved;
	if(bus<0||!path||path[0]!='/'){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,path);
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;goto done;}
	if(ipcbus_call_method_writer(bus,GUI_FILE_CHOOSER_BUS_PATH,"OpenPath",
		&writer,&result)<0)goto done;
	if(result.status<0)errno=-result.status;
	else fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,"fd"));
done:
	saved=errno;
	ipcbus_result_release(bus,&result);
	ipcbus_writer_fini(&writer);
	errno=saved;
	return fd;
}
