/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-launcher.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>

static gui_mime_database launcher_mime_database;
static int launcher_mime_database_status;

static const gui_mime_database*launcher_mime_database_get(void){
	if(!launcher_mime_database_status)
		launcher_mime_database_status=gui_mime_database_load(
			&launcher_mime_database,GUI_MIME_DATABASE_PATH
		)<0?-errno:1;
	if(launcher_mime_database_status<0){errno=-launcher_mime_database_status;return NULL;}
	return &launcher_mime_database;
}

const char*gui_app_launcher_detect_type(
	const char*path,const gui_app_launcher_file_info*info
){
	const gui_mime_database*database;
	const char*canonical;
	if(!path||!info||info->sample_size>GUI_APP_LAUNCHER_SAMPLE_MAX){errno=EINVAL;return NULL;}
	if(!(database=launcher_mime_database_get()))return NULL;
	if(info->media_type&&info->media_type[0]){
		canonical=gui_mime_canonical_type(database,info->media_type);
		return canonical?:info->media_type;
	}
	return gui_mime_detect(database,path,info->sample,info->sample_size);
}

static unsigned char launcher_fold(unsigned char value){
	return value>='A'&&value<='Z'?(unsigned char)(value-'A'+'a'):value;
}

static bool launcher_extension_matches(const char*path,const char*extension){
	const char*base,*dot;
	size_t path_length,extension_length;
	if(!path||!extension||!extension[0])return false;
	path_length=strnlen(path,GUI_APP_LAUNCHER_PATH_MAX);
	if(!path_length||path_length>=GUI_APP_LAUNCHER_PATH_MAX)return false;
	base=strrchr(path,'/');
	base=base?base+1:path;
	dot=strrchr(base,'.');
	if(!dot||dot==base||!dot[1])return false;
	dot++;
	extension_length=strlen(extension);
	if(strlen(dot)!=extension_length)return false;
	for(size_t index=0;index<extension_length;index++)
		if(launcher_fold((unsigned char)dot[index])!=
			launcher_fold((unsigned char)extension[index]))return false;
	return true;
}

static bool launcher_association_valid(const gui_app_association*association){
	if(!association||!association->handler||!association->handler[0]||
		strnlen(association->handler,GUI_APP_LAUNCHER_PATH_MAX)>=
		GUI_APP_LAUNCHER_PATH_MAX)return false;
	if(association->extension_count&&!association->extensions)return false;
	if(association->media_type&&strnlen(
		association->media_type,GUI_APP_LAUNCHER_MEDIA_TYPE_MAX
	)>=GUI_APP_LAUNCHER_MEDIA_TYPE_MAX)return false;
	for(size_t index=0;index<association->extension_count;index++)if(
		!association->extensions[index]||!association->extensions[index][0]||
		strnlen(
			association->extensions[index],GUI_APP_LAUNCHER_EXTENSION_NAME_MAX
		)>=GUI_APP_LAUNCHER_EXTENSION_NAME_MAX
	)return false;
	return true;
}

static const gui_app_association*launcher_find_association(
	const char*path,const char*media_type,const gui_app_association*associations,
	size_t count
){
	for(size_t index=0;index<count;index++)if(
		associations[index].media_type&&
		!strcmp(associations[index].media_type,media_type)
	)return &associations[index];
	for(size_t index=0;index<count;index++)
		for(size_t extension=0;extension<associations[index].extension_count;extension++)
			if(launcher_extension_matches(path,associations[index].extensions[extension]))
				return &associations[index];
	return NULL;
}

static int launcher_build_request(
	const char*path,const char*app_id,const char*program,
	const char*media_type,bool graphical,
	const gui_app_launcher_options*options,gui_app_launcher_request*request
){
	size_t count=0;
	int length;
	*request=(gui_app_launcher_request){
		.app_id=app_id,
		.program=program,
		.media_type=media_type,
		.graphical=graphical,
	};
	request->arguments[count++]=(char*)program;
	if(graphical&&options&&options->pass_display){
		length=snprintf(request->display,sizeof(request->display),"%u",options->display);
		if(length<0||(size_t)length>=sizeof(request->display)){errno=EOVERFLOW;return -1;}
		request->arguments[count++]="--display";
		request->arguments[count++]=request->display;
	}
	request->arguments[count++]="--";
	request->arguments[count++]=(char*)path;
	request->arguments[count]=NULL;
	request->argument_count=count;
	return 0;
}

/* The package gets the path alone, and opens the file with its own rights. */
static int launcher_build_package_request(
	const char*path,const gui_app_registry_entry*app,const char*media_type,
	gui_app_launcher_request*request
){
	/* It runs in another directory. */
	if(path[0]!='/'){errno=EINVAL;return -1;}
	*request=(gui_app_launcher_request){
		.app_id=app->id,
		.program=app->program,
		.arguments={app->program,"pkg","launch",app->id,app->activity,(char*)path},
		.argument_count=6,
		.media_type=media_type,
		.graphical=true,
	};
	return 0;
}

int gui_app_launcher_resolve(
	const char*path,const gui_app_launcher_file_info*info,
	const gui_app_launcher_options*options,gui_app_launcher_request*request
){
	const gui_app_association*associations,*association;
	const char*media_type;
	size_t count;
	if(!path||!path[0]||!info||!request||
		strnlen(path,GUI_APP_LAUNCHER_PATH_MAX)>=GUI_APP_LAUNCHER_PATH_MAX||
		info->sample_size>GUI_APP_LAUNCHER_SAMPLE_MAX){errno=EINVAL;return -1;}
	if(S_ISDIR(info->mode))return launcher_build_request(
		path,"file-manager","/bin/file-manager","inode/directory",true,options,request
	);
	if(!S_ISREG(info->mode)){errno=EOPNOTSUPP;return -1;}
	if(info->mode&(S_IXUSR|S_IXGRP|S_IXOTH)){
		*request=(gui_app_launcher_request){
			.program=path,
			.media_type="application/x-executable",
			.argument_count=1,
			.graphical=false,
		};
		request->arguments[0]=(char*)path;
		return 0;
	}
	media_type=gui_app_launcher_detect_type(path,info);
	if(!media_type)return -1;
	if(strnlen(media_type,GUI_APP_LAUNCHER_MEDIA_TYPE_MAX)>=
		GUI_APP_LAUNCHER_MEDIA_TYPE_MAX){errno=EINVAL;return -1;}
	if(options&&options->registry){
		const gui_app_registry_entry*app;
		if(!gui_app_registry_id_valid(options->default_app_id)||
			!(app=gui_app_registry_find(options->registry,options->default_app_id))||
			!gui_app_registry_handles(app,media_type)){errno=ENOENT;return -1;}
		if(app->activity)return launcher_build_package_request(path,app,media_type,request);
		return launcher_build_request(
			path,app->id,app->program,media_type,true,options,request
		);
	}
	if(options&&options->associations){
		associations=options->associations,count=options->association_count;
	}else{
		if(options&&options->association_count){errno=EINVAL;return -1;}
		errno=EOPNOTSUPP;return -1;
	}
	if(!associations&&count){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<count;index++)if(!launcher_association_valid(&associations[index])){
		errno=EINVAL;
		return -1;
	}
	association=launcher_find_association(path,media_type,associations,count);
	if(!association){errno=EOPNOTSUPP;return -1;}
	return launcher_build_request(
		path,NULL,association->handler,association->media_type?:media_type,
		association->graphical,options,request
	);
}

int gui_app_launcher_open_with_backend(
	const char*path,const gui_app_launcher_options*options,
	const gui_app_launcher_backend*backend,void*opaque
){
	gui_app_launcher_file_info info={0};
	gui_app_launcher_request request;
	if(!path||!path[0]||strnlen(path,GUI_APP_LAUNCHER_PATH_MAX)>=
		GUI_APP_LAUNCHER_PATH_MAX||!backend||!backend->inspect||
		!backend->execute){errno=EINVAL;return -1;}
	if(backend->inspect(opaque,path,&info)<0||
		gui_app_launcher_resolve(path,&info,options,&request)<0)return -1;
	return backend->execute(opaque,&request);
}

int gui_app_launcher_open(const char*path,const gui_app_launcher_options*options){
	return gui_app_launcher_open_with_backend(
		path,options,gui_app_launcher_posix_backend(),NULL
	);
}
