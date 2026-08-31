/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-launcher.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>

static const char*const launcher_bmp_extensions[]={"bmp","dib"};
static const char*const launcher_png_extensions[]={"png"};
static const char*const launcher_jpeg_extensions[]={"jpg","jpeg","jpe"};
static const char*const launcher_pnm_extensions[]={"pbm","pgm","ppm","pnm"};
static const char*const launcher_text_extensions[]={
	"txt","text","md","markdown","log","c","h","cc","cpp","cxx","hh",
	"hpp","ini","conf","cfg","csv","json","xml","html","htm","css","js",
	"sh","mk",
};

static const gui_app_association launcher_default_associations[]={
	{
		.media_type="image/bmp",
		.extensions=launcher_bmp_extensions,
		.extension_count=sizeof(launcher_bmp_extensions)/sizeof(launcher_bmp_extensions[0]),
		.handler="/bin/image-viewer",
		.graphical=true,
	},
	{
		.media_type="image/x-portable-anymap",
		.extensions=launcher_pnm_extensions,
		.extension_count=sizeof(launcher_pnm_extensions)/sizeof(launcher_pnm_extensions[0]),
		.handler="/bin/image-viewer",
		.graphical=true,
	},
	{
		.media_type="image/png",
		.extensions=launcher_png_extensions,
		.extension_count=sizeof(launcher_png_extensions)/sizeof(launcher_png_extensions[0]),
		.handler="/bin/image-viewer",
		.graphical=true,
	},
	{
		.media_type="image/jpeg",
		.extensions=launcher_jpeg_extensions,
		.extension_count=sizeof(launcher_jpeg_extensions)/sizeof(launcher_jpeg_extensions[0]),
		.handler="/bin/image-viewer",
		.graphical=true,
	},
	{
		.media_type="text/plain",
		.extensions=launcher_text_extensions,
		.extension_count=sizeof(launcher_text_extensions)/sizeof(launcher_text_extensions[0]),
		.handler="/bin/text-editor",
		.graphical=true,
	},
};

const gui_app_association*gui_app_launcher_default_associations(size_t*count){
	if(count)*count=sizeof(launcher_default_associations)/sizeof(launcher_default_associations[0]);
	return launcher_default_associations;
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

static bool launcher_sample_is_text(const gui_app_launcher_file_info*info){
	for(size_t index=0;index<info->sample_size;index++){
		uint8_t value=info->sample[index];
		if(!value||value==0x7f)return false;
		if(value<0x20&&value!='\n'&&value!='\r'&&value!='\t'&&value!='\f'&&value!='\b')return false;
	}
	return true;
}

static const char*launcher_detect_media_type(const gui_app_launcher_file_info*info){
	static const uint8_t png_signature[]={0x89,'P','N','G','\r','\n',0x1a,'\n'};
	if(info->media_type&&info->media_type[0])return info->media_type;
	if(info->sample_size>=2&&info->sample[0]=='B'&&info->sample[1]=='M')return "image/bmp";
	if(info->sample_size>=2&&info->sample[0]=='P'&&info->sample[1]>='1'&&info->sample[1]<='6')
		return "image/x-portable-anymap";
	if(info->sample_size>=sizeof(png_signature)&&
		!memcmp(info->sample,png_signature,sizeof(png_signature)))return "image/png";
	if(info->sample_size>=2&&info->sample[0]==0xff&&info->sample[1]==0xd8)return "image/jpeg";
	if(launcher_sample_is_text(info))return "text/plain";
	return "application/octet-stream";
}

static bool launcher_association_valid(const gui_app_association*association){
	if(!association||!association->handler||!association->handler[0]||
		association->extension_count>GUI_APP_LAUNCHER_EXTENSION_MAX||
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
	const char*path,const char*program,const char*media_type,bool graphical,
	const gui_app_launcher_options*options,gui_app_launcher_request*request
){
	size_t count=0;
	int length;
	*request=(gui_app_launcher_request){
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
		path,"/bin/file-manager","inode/directory",true,options,request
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
	media_type=launcher_detect_media_type(info);
	if(strnlen(media_type,GUI_APP_LAUNCHER_MEDIA_TYPE_MAX)>=
		GUI_APP_LAUNCHER_MEDIA_TYPE_MAX){errno=EINVAL;return -1;}
	if(options&&options->associations){
		associations=options->associations,count=options->association_count;
	}else associations=gui_app_launcher_default_associations(&count);
	if(count>GUI_APP_LAUNCHER_ASSOCIATION_MAX||(!associations&&count)){
		errno=E2BIG;
		return -1;
	}
	for(size_t index=0;index<count;index++)if(!launcher_association_valid(&associations[index])){
		errno=EINVAL;
		return -1;
	}
	association=launcher_find_association(path,media_type,associations,count);
	if(!association){errno=EOPNOTSUPP;return -1;}
	return launcher_build_request(
		path,association->handler,association->media_type?:media_type,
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
