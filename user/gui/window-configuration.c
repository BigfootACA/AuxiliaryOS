/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/window-configuration.h>
#include <errno.h>
#include <limits.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool configuration_string_valid(const char*value){
	size_t length;
	if(!value)return false;
	length=strnlen(value,GUI_WINDOW_CONFIGURATION_STRING_MAX);
	return length>0&&length<GUI_WINDOW_CONFIGURATION_STRING_MAX;
}

static bool configuration_input_valid(const char*value){
	return !strcmp(value,"pointer")||!strcmp(value,"touch")||
		!strcmp(value,"keyboard")||!strcmp(value,"stylus")||
		!strcmp(value,"gamepad")||!strcmp(value,"unknown");
}

static bool configuration_desktop_type_valid(const char*value){
	return !strcmp(value,"watch")||!strcmp(value,"phone")||
		!strcmp(value,"tablet")||!strcmp(value,"desktop")||
		!strcmp(value,"tv")||!strcmp(value,"handheld")||
		!strcmp(value,"car")||!strcmp(value,"kiosk")||
		!strcmp(value,"e-ink");
}

static bool configuration_copy_string(
	ipcbus_view map,const char*key,char*output
){
	ipcbus_view value=ipcbus_view_get(map,key);
	const char*text;
	size_t length;
	if(!(text=ipcbus_view_string(value,&length))||!length||
		length>=GUI_WINDOW_CONFIGURATION_STRING_MAX||memchr(text,0,length))
		return false;
	memcpy(output,text,length);
	output[length]=0;
	return true;
}

static void configuration_write_int(
	ipcbus_writer*writer,const char*key,int64_t value
){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static void configuration_write_string(
	ipcbus_writer*writer,const char*key,const char*value
){
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

static gui_size_class configuration_width_class(uint32_t dp){
	if(dp<600U)return GUI_SIZE_CLASS_COMPACT;
	if(dp<840U)return GUI_SIZE_CLASS_MEDIUM;
	return GUI_SIZE_CLASS_EXPANDED;
}

static gui_size_class configuration_height_class(uint32_t dp){
	if(dp<480U)return GUI_SIZE_CLASS_COMPACT;
	if(dp<900U)return GUI_SIZE_CLASS_MEDIUM;
	return GUI_SIZE_CLASS_EXPANDED;
}

int gui_window_configuration_validate(
	const gui_window_configuration*configuration
){
	if(!configuration||!configuration->revision||
		configuration->revision>INT64_MAX||
		configuration->output_generation>INT64_MAX||!configuration->width||
		!configuration->height||!configuration->content_width||
		!configuration->content_height||
		configuration->content_width>configuration->width||
		configuration->content_height>configuration->height||
		!configuration->dpi||
		(configuration->rotation!=0&&configuration->rotation!=90&&
			configuration->rotation!=180&&configuration->rotation!=270)||
		!configuration_string_valid(configuration->desktop_type)||
		!configuration_string_valid(configuration->orientation)||
		!configuration_string_valid(configuration->posture)||
		!configuration_string_valid(configuration->input)||
		!configuration_desktop_type_valid(configuration->desktop_type)||
		!configuration_input_valid(configuration->input)||
		!gui_size_class_name(configuration->width_class)||
		!gui_size_class_name(configuration->height_class)){
		errno=EINVAL;
		return -1;
	}
	if(strcmp(configuration->orientation,"portrait")&&
		strcmp(configuration->orientation,"landscape")&&
		strcmp(configuration->orientation,"square")){
		errno=EINVAL;
		return -1;
	}
	if(strcmp(configuration->posture,"unknown")&&
		strcmp(configuration->posture,"flat")&&
		strcmp(configuration->posture,"folded")&&
		strcmp(configuration->posture,"book")&&
		strcmp(configuration->posture,"tabletop")){
		errno=EINVAL;
		return -1;
	}
	{
		if(configuration_width_class(configuration->width_dp)!=
			configuration->width_class||
			configuration_height_class(configuration->height_dp)!=
			configuration->height_class||
		(configuration->width==configuration->height&&
			strcmp(configuration->orientation,"square"))||
		(configuration->width>configuration->height&&
			strcmp(configuration->orientation,"landscape"))||
		(configuration->width<configuration->height&&
			strcmp(configuration->orientation,"portrait"))){
			errno=EINVAL;
			return -1;
		}
	}
	return 0;
}

int gui_window_configuration_write(
	ipcbus_writer*writer,const gui_window_configuration*configuration
){
	if(!writer){errno=EINVAL;return -1;}
	ipcbus_writer_init(writer,NULL,0);
	if(gui_window_configuration_validate(configuration)<0){
		writer->error=EINVAL;
		return -1;
	}
	ipcbus_write_map_begin(writer);
	configuration_write_int(writer,"revision",(int64_t)configuration->revision);
	configuration_write_int(writer,"outputGeneration",
		(int64_t)configuration->output_generation);
	ipcbus_write_key(writer,"boundsPx");ipcbus_write_map_begin(writer);
	configuration_write_int(writer,"x",configuration->x);
	configuration_write_int(writer,"y",configuration->y);
	configuration_write_int(writer,"width",configuration->width);
	configuration_write_int(writer,"height",configuration->height);
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"contentBoundsPx");ipcbus_write_map_begin(writer);
	configuration_write_int(writer,"width",configuration->content_width);
	configuration_write_int(writer,"height",configuration->content_height);
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"layoutSizeDp");ipcbus_write_map_begin(writer);
	configuration_write_int(writer,"width",configuration->width_dp);
	configuration_write_int(writer,"height",configuration->height_dp);
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"sizeClass");ipcbus_write_map_begin(writer);
	configuration_write_string(writer,"width",gui_size_class_name(configuration->width_class));
	configuration_write_string(writer,"height",gui_size_class_name(configuration->height_class));
	ipcbus_write_map_end(writer);
	configuration_write_string(writer,"desktopType",configuration->desktop_type);
	configuration_write_string(writer,"orientation",configuration->orientation);
	configuration_write_string(writer,"posture",configuration->posture);
	configuration_write_string(writer,"input",configuration->input);
	configuration_write_int(writer,"dpi",configuration->dpi);
	configuration_write_int(writer,"rotation",configuration->rotation);
	ipcbus_write_map_end(writer);
	return writer->error? -1:0;
}

static bool configuration_view_int(
	ipcbus_view map,const char*key,int64_t minimum,int64_t maximum,int64_t*value
){
	return ipcbus_view_int(ipcbus_view_get(map,key),value)&&
		*value>=minimum&&*value<=maximum;
}

static int configuration_parse_size(
	ipcbus_view map,const char*key,int64_t minimum,uint32_t*value
){
	int64_t number;
	if(!configuration_view_int(map,key,minimum,UINT32_MAX,&number)){errno=EPROTO;return -1;}
	*value=(uint32_t)number;
	return 0;
}

int gui_window_configuration_parse(
	ipcbus_view value,gui_window_configuration*configuration
){
	ipcbus_view bounds,content,layout,size;
	int64_t revision,output_generation,x,y;
	if(!configuration||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP){errno=EPROTO;return -1;}
	memset(configuration,0,sizeof(*configuration));
	if(!configuration_view_int(value,"revision",1,INT64_MAX,&revision)||
		!configuration_view_int(value,"outputGeneration",0,INT64_MAX,&output_generation)||
		!(bounds=ipcbus_view_get(value,"boundsPx")).at||
		!(content=ipcbus_view_get(value,"contentBoundsPx")).at||
		!(layout=ipcbus_view_get(value,"layoutSizeDp")).at||
		!(size=ipcbus_view_get(value,"sizeClass")).at||
		!configuration_view_int(bounds,"x",INT64_MIN,INT64_MAX,&x)||
		!configuration_view_int(bounds,"y",INT64_MIN,INT64_MAX,&y)||
		configuration_parse_size(bounds,"width",1,&configuration->width)<0||
		configuration_parse_size(bounds,"height",1,&configuration->height)<0||
		configuration_parse_size(content,"width",1,&configuration->content_width)<0||
		configuration_parse_size(content,"height",1,&configuration->content_height)<0||
		configuration_parse_size(layout,"width",0,&configuration->width_dp)<0||
		configuration_parse_size(layout,"height",0,&configuration->height_dp)<0||
		!configuration_copy_string(value,"desktopType",configuration->desktop_type)||
		!configuration_copy_string(value,"orientation",configuration->orientation)||
		!configuration_copy_string(value,"posture",configuration->posture)||
		!configuration_copy_string(value,"input",configuration->input)||
		configuration_parse_size(value,"dpi",1,&configuration->dpi)<0||
		configuration_parse_size(value,"rotation",0,&configuration->rotation)<0||
		gui_size_class_parse(ipcbus_view_string(ipcbus_view_get(size,"width"),NULL),
			&configuration->width_class)<0||
		gui_size_class_parse(ipcbus_view_string(ipcbus_view_get(size,"height"),NULL),
			&configuration->height_class)<0){
		errno=EPROTO;
		return -1;
	}
	configuration->revision=(uint64_t)revision;
	configuration->output_generation=(uint64_t)output_generation;
	configuration->x=x;
	configuration->y=y;
	if(gui_window_configuration_validate(configuration)<0){errno=EPROTO;return -1;}
	return 0;
}

bool gui_window_configuration_equal(
	const gui_window_configuration*left,const gui_window_configuration*right
){
	if(!left||!right)return false;
	return left->revision==right->revision&&
		left->output_generation==right->output_generation&&
		left->x==right->x&&left->y==right->y&&
		left->width==right->width&&left->height==right->height&&
		left->content_width==right->content_width&&
		left->content_height==right->content_height&&
		left->width_dp==right->width_dp&&left->height_dp==right->height_dp&&
		left->width_class==right->width_class&&
		left->height_class==right->height_class&&
		!strcmp(left->desktop_type,right->desktop_type)&&
		!strcmp(left->orientation,right->orientation)&&
		!strcmp(left->posture,right->posture)&&
		!strcmp(left->input,right->input)&&left->dpi==right->dpi&&
		left->rotation==right->rotation;
}

static int configuration_write_value(
	const gui_window_configuration*configuration,ipcbus_writer*writer
){
	return gui_window_configuration_write(writer,configuration);
}

int gui_window_configuration_set_access(
	gui_window_configuration_bus*publisher,uint32_t uid,uint32_t gid
){
	struct{
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[6];
	}acl={
		.header={POSIX_ACL_XATTR_VERSION},
		.entries={
			{ACL_USER_OBJ,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_USER,ACL_READ,uid},
			{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
			{ACL_GROUP,ACL_READ,gid},
			{ACL_MASK,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_OTHER,0,ACL_UNDEFINED_ID},
		},
	};
	if(!publisher||!publisher->initialized){errno=EINVAL;return -1;}
	/* The named user is the app owner; the named group is the shell role. */
	if(ipcbus_set_acl(publisher->property,&acl,sizeof(acl))<0||
		ipcbus_set_acl(publisher->channel,&acl,sizeof(acl))<0||
		ipcbus_chmod(publisher->property,0440)<0||
		ipcbus_chmod(publisher->channel,0440)<0)return -1;
	return 0;
}

int gui_window_configuration_publish_init(
	gui_window_configuration_bus*publisher,int bus,const char*path,
	const gui_window_configuration*configuration
){
	ipcbus_writer writer;
	int length;
	if(!publisher||bus<0||!path||!configuration||
		strlen(path)>=sizeof(publisher->path)||
		gui_window_configuration_validate(configuration)<0){errno=EINVAL;return -1;}
	memset(publisher,0,sizeof(*publisher));
	publisher->bus=publisher->property=publisher->channel=-1;
	length=snprintf(publisher->path,sizeof(publisher->path),"%s",path);
	if(length<0||(size_t)length>=sizeof(publisher->path)){errno=ENAMETOOLONG;return -1;}
	if(configuration_write_value(configuration,&writer)<0){
		ipcbus_writer_fini(&writer);
		return -1;
	}
	publisher->property=ipcbus_create_property_writer(
		bus,path,GUI_WINDOW_CONFIGURATION_PROPERTY,IPCBUS_PROP_READONLY,
		&writer,NULL,NULL
	);
	ipcbus_writer_fini(&writer);
	if(publisher->property<0)return -1;
	publisher->channel=ipcbus_create_channel(
		bus,path,GUI_WINDOW_CONFIGURATION_CHANNEL
	);
	if(publisher->channel<0){int saved=errno;ipcbus_close(publisher->property);memset(publisher,0,sizeof(*publisher));publisher->property=publisher->channel=-1;errno=saved;return -1;}
	publisher->bus=bus;
	publisher->current=*configuration;
	publisher->initialized=true;
	if(gui_window_configuration_set_access(
		publisher,(uint32_t)geteuid(),(uint32_t)getegid()
	)<0){int saved=errno;gui_window_configuration_close(publisher);errno=saved;return -1;}
	return 0;
}

int gui_window_configuration_publish(
	gui_window_configuration_bus*publisher,
	const gui_window_configuration*configuration
){
	ipcbus_writer writer;
	if(!publisher||!publisher->initialized||!configuration||
		gui_window_configuration_validate(configuration)<0){errno=EINVAL;return -1;}
	if (gui_window_configuration_equal(&publisher->current, configuration)) {
		if (!publisher->event_pending)
			return 0;
	} else if (configuration->revision <= publisher->current.revision) {
		errno = ESTALE;
		return -1;
	}
	if(configuration_write_value(configuration,&writer)<0){
		ipcbus_writer_fini(&writer);
		return -1;
	}
	if(ipcbus_property_set_writer(publisher->property,&writer)<0){int saved=errno;ipcbus_writer_fini(&writer);errno=saved;return -1;}
	ipcbus_writer_fini(&writer);
	publisher->current = *configuration;
	publisher->event_pending = true;
	if(configuration_write_value(configuration,&writer)<0){
		ipcbus_writer_fini(&writer);
		return -1;
	}
	if(ipcbus_send_channel_writer(publisher->channel,&writer)<0){int saved=errno;ipcbus_writer_fini(&writer);errno=saved;return -1;}
	ipcbus_writer_fini(&writer);
	publisher->event_pending = false;
	return 0;
}

void gui_window_configuration_close(gui_window_configuration_bus*publisher){
	if(!publisher)return;
	if(!publisher->initialized){
		*publisher=(gui_window_configuration_bus){.bus=-1,.property=-1,.channel=-1};
		return;
	}
	if(publisher->channel>=0)ipcbus_close(publisher->channel);
	if(publisher->property>=0)ipcbus_close(publisher->property);
	*publisher=(gui_window_configuration_bus){.bus=-1,.property=-1,.channel=-1};
}

int gui_window_configuration_read(
	int bus,const char*path,gui_window_configuration*configuration
){
	ipcbus_result result={0};
	int saved;
	if(bus<0||!path||!configuration){errno=EINVAL;return -1;}
	if(ipcbus_read_property(bus,path,GUI_WINDOW_CONFIGURATION_PROPERTY,&result)<0)return -1;
	if(gui_window_configuration_parse(result.value,configuration)<0){saved=errno;ipcbus_result_release(bus,&result);errno=saved;return -1;}
	ipcbus_result_release(bus,&result);
	return 0;
}

int gui_window_configuration_path(
	const char*wm_path,uint32_t window_id,char*path,size_t capacity
){
	int length;
	if(!wm_path||!wm_path[0]||!path||!capacity||!window_id){errno=EINVAL;return -1;}
	length=snprintf(path,capacity,"%s/windows/%u",wm_path,window_id);
	if(length<0||(size_t)length>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int gui_window_configuration_watch(
	int bus,const char*path,ipcbus_event_cb callback,
	void*userdata
){
	if(bus<0||!path||!callback){errno=EINVAL;return -1;}
	return ipcbus_subscribe(
		bus,path,GUI_WINDOW_CONFIGURATION_CHANNEL,callback,userdata
	);
}
