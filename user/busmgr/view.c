/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"view.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

size_t busmgr_tree_build(const busmgr_model*model,const char*dir,const busmgr_tree_sink*sink){
	const char*last_path=NULL;
	size_t shown=0,dir_len;
	if(model->filter[0]){
		for(size_t i=0;i<model->count;i++){
			const busmgr_entry*entry=&model->entries[i];
			if(!busmgr_entry_visible(model,entry))continue;
			if(!last_path||strcmp(last_path,entry->path)){
				last_path=entry->path;
				sink->entry(entry,true,sink->opaque);
			}
			sink->entry(entry,false,sink->opaque);
			shown++;
		}
		return shown;
	}
	dir_len=!strcmp(dir,"/")?0U:strlen(dir);
	for(size_t i=0;i<model->count;i++){
		const busmgr_entry*entry=&model->entries[i];
		const char*rest,*slash;
		char folder[BUSMGR_NAME_MAX],path[BUSMGR_PATH_MAX];
		size_t length;
		if(!busmgr_entry_visible(model,entry))continue;
		if(!strcmp(entry->path,dir)){
			sink->entry(entry,false,sink->opaque),shown++;
			continue;
		}
		if(dir_len&&!strncmp(entry->path,dir,dir_len)&&entry->path[dir_len]=='/')
			rest=entry->path+dir_len+1U;
		else if(!dir_len&&entry->path[0]=='/')rest=entry->path+1;
		else continue;
		if(!*rest)continue;
		slash=strchr(rest,'/');
		length=slash?(size_t)(slash-rest):strlen(rest);
		if(length>=sizeof(folder))length=sizeof(folder)-1U;
		memcpy(folder,rest,length),folder[length]=0;
		snprintf(path,sizeof(path),dir_len?"%s/%s":"/%s",dir,folder);
		if(sink->folder(folder,path,sink->opaque))shown++;
	}
	return shown;
}

const char*busmgr_error_reason(int error){
	switch(error){
		case ENOENT:return N_("Not found");
		case EACCES:
		case EPERM:return N_("Permission denied");
		case EBUSY:return N_("Busy");
		case ENOMEM:return N_("Out of memory");
		default:return N_("Unknown error");
	}
}

busmgr_message busmgr_model_error_message(const busmgr_model*model){
	busmgr_message message={
		.text=busmgr_error_reason(model->error_code),.translate_text=true,
	};
	switch(model->error){
		case BUSMGR_ERROR_LIST:message.format=N_("Could not list objects: %s");break;
		case BUSMGR_ERROR_WATCH:message.format=N_("Could not watch properties: %s");break;
		case BUSMGR_ERROR_NAME_WATCH:message.format=N_("Could not watch object names: %s");break;
		case BUSMGR_ERROR_READ:message.format=N_("Could not read properties: %s");break;
		case BUSMGR_ERROR_SUBSCRIBE:message.format=N_("Could not subscribe: %s");break;
		default:break;
	}
	return message;
}

busmgr_message busmgr_call_message(const busmgr_model*model){
	busmgr_message message={0};
	switch(model->call_kind){
		case BUSMGR_CALL_VALUE:message.text=model->call_result?model->call_result:"";break;
		case BUSMGR_CALL_INTEGER_EXPECTED:message.format=N_("Integer expected");break;
		case BUSMGR_CALL_BOOLEAN_EXPECTED:message.format=N_("True or false expected");break;
		case BUSMGR_CALL_JSON_INVALID:message.format=N_("Invalid JSON");break;
		case BUSMGR_CALL_REMOTE_ERROR:
			message.format=N_("Method failed: %s");
			message.text=model->call_result?model->call_result:"";
			break;
		case BUSMGR_CALL_STATUS:
			if(model->call_status<0){
				message.format=N_("Method failed: %s");
				message.text=busmgr_error_reason(-model->call_status);
				message.translate_text=true;
			}else{
				message.format=N_("Method returned status %d");
				message.number=model->call_status;
			}
			break;
		case BUSMGR_CALL_FAILED:
			message.format=N_("Call failed: %s");
			message.text=busmgr_error_reason(model->call_status);
			message.translate_text=true;
			break;
		case BUSMGR_CALL_NONE:message.format=N_("No reply value");break;
		default:message.text="";break;
	}
	return message;
}
