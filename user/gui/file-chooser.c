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
	gui_file_chooser_mode mode;
	bool writable;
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
			ipcbus_view uri=ipcbus_view_get(item,"uri");
			const char*text;
			size_t length;
			int fd=-1,dirfd=-1,owned=-1,owned_dir=-1;
			result.files[i].fd=-1;
			result.files[i].dirfd=-1;
			if(!(text=ipcbus_view_string(path,&length))||!length||
				length>=sizeof(result.files[i].path)){error=EPROTO;break;}
			if(call->mode==GUI_FILE_CHOOSER_SAVE&&!call->writable){
				const char*name;
				size_t name_length;
				ipcbus_view target=ipcbus_view_get(item,"name");
				dirfd=ipcbus_view_fd(ipcbus_view_get(item,"dirfd"));
				if(!(name=ipcbus_view_string(target,&name_length))||!name_length||
					name_length>=sizeof(result.files[i].name)||
					strchr(name,'/')||!strcmp(name,".")||!strcmp(name,"..")||dirfd<0||
					(owned_dir=fcntl(dirfd,F_DUPFD_CLOEXEC,3))<0){error=EPROTO;break;}
				memcpy(result.files[i].name,name,name_length);
				result.files[i].name[name_length]=0;
				result.files[i].dirfd=owned_dir;
			}else{
				fd=ipcbus_view_fd(ipcbus_view_get(item,"fd"));
				if(fd<0||(owned=fcntl(fd,F_DUPFD_CLOEXEC,3))<0){error=EPROTO;break;}
				result.files[i].fd=owned;
			}
			memcpy(result.files[i].path,text,length);
			result.files[i].path[length]=0;
			text=ipcbus_view_string(uri,&length);
			if(text&&length<sizeof(result.files[i].uri)){
				memcpy(result.files[i].uri,text,length);
				result.files[i].uri[length]=0;
			}
			result.count++;
		}
		if(!error&&!accepted)error=ECANCELED;
	}
	if(error)for(size_t i=0;i<result.count;i++){
		if(result.files[i].fd>=0)close(result.files[i].fd);
		if(result.files[i].dirfd>=0)close(result.files[i].dirfd);
	}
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
	call->done=done,call->opaque=opaque,call->mode=options->mode,call->writable=options->writable;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"mode");ipcbus_write_string(&writer,modes[options->mode]);
	ipcbus_write_key(&writer,"title");ipcbus_write_string(&writer,options->title?:"Choose a file");
	ipcbus_write_key(&writer,"currentFolder");ipcbus_write_string(&writer,options->current_folder?:"");
	ipcbus_write_key(&writer,"currentName");ipcbus_write_string(&writer,options->current_name?:"");
	if(options->task&&options->task[0]){
		if(strlen(options->task)>=GUI_FILE_CHOOSER_URI_MAX){
			errno=EINVAL;ipcbus_writer_fini(&writer);free(call);return NULL;
		}
		ipcbus_write_key(&writer,"task");ipcbus_write_string(&writer,options->task);
	}
	if(options->package&&options->package[0]){
		if(strlen(options->package)>=GUI_FILE_CHOOSER_URI_MAX){
			ipcbus_writer_fini(&writer);free(call);return NULL;
		}
		ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,options->package);
	}
	ipcbus_write_key(&writer,"multiple");ipcbus_write_bool(&writer,options->multiple&&options->mode==GUI_FILE_CHOOSER_OPEN);
	if(options->writable){ipcbus_write_key(&writer,"writable");ipcbus_write_bool(&writer,true);}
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

static int gui_file_chooser_save_call(int bus,const char*path,int dirfd,
	const char*name,const char*text,size_t length){
	ipcbus_writer writer;
	ipcbus_result result={0};
	bool committed=false,durable=false;
	int r=-1,saved;
	int64_t error=0;
	if(bus<0||!text||length>GUI_FILE_CHOOSER_SAVE_MAX||memchr(text,0,length)){
		errno=EINVAL;return -1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(path){
		ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,path);
	}else{
		ipcbus_write_key(&writer,"dirfd");ipcbus_write_fd(&writer,dirfd);
		ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,name);
	}
	ipcbus_write_key(&writer,"data");ipcbus_write_string(&writer,text);
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;goto done;}
	if(ipcbus_call_method_writer(bus,GUI_FILE_CHOOSER_BUS_PATH,
		path?"SavePath":"SaveAt",&writer,&result)<0)goto done;
	if(result.status<0){errno=-result.status;goto done;}
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"error"),&error)||
		!ipcbus_view_bool(ipcbus_view_get(result.value,"committed"),&committed)||
		!ipcbus_view_bool(ipcbus_view_get(result.value,"durable"),&durable)){
		errno=EPROTO;goto done;
	}
	if(!error&&committed&&durable)r=0;
	else if(error&&committed&&!durable)errno=ENOTRECOVERABLE;
	else if(error)errno=error;
	else errno=EPROTO;
done:
	saved=errno;
	ipcbus_result_release(bus,&result);
	ipcbus_writer_fini(&writer);
	errno=saved;
	return r;
}

int gui_file_chooser_save_path(int bus,const char*path,const char*text,
	size_t length){
	if(!path||path[0]!='/'){errno=EINVAL;return -1;}
	return gui_file_chooser_save_call(bus,path,-1,NULL,text,length);
}

int gui_file_chooser_save_at(int bus,int dirfd,const char*name,
	const char*text,size_t length){
	if(dirfd<0||!name||!name[0]||strchr(name,'/')||
		!strcmp(name,".")||!strcmp(name,"..")){errno=EINVAL;return -1;}
	return gui_file_chooser_save_call(bus,NULL,dirfd,name,text,length);
}
