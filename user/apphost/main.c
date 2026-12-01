/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<pkgd/pkgd.h>
#include"window.h"
#include<aux-log.h>
#include<gui/css.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-script-ui.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include<script/script.h>
#include<zip.h>

#define APPHOST_XML_MAX AUX_LV_XML_SOURCE_MAX
#define APPHOST_CSS_MAX (512U*1024U)
#define APPHOST_SCRIPT_MAX (256U*1024U)
#define APPHOST_MANIFEST_MAX (1024U*1024U)

typedef struct apphost_runtime{
	char*xml;
	size_t xml_length;
	char*css;
	size_t css_length;
	char*script_source;
	size_t script_length;
	char script_name[PKGD_PATH_MAX];
	pkgd_manifest manifest;
	pkgd_activity activity;
	aux_lv_script_ui*ui;
	script engine;
	bool failed,first_present,input_seen,close_logged;
}apphost_runtime;

static void apphost_report_close(apphost_runtime*runtime);

static void apphost_event_log(
	const apphost_runtime*runtime,const char*event,const char*detail
){
	if(!runtime||!event)return;
	(void)aux_log(AUX_LOG_INFO,"apphost","activity=%s event=%s%s%s",
		runtime->manifest.id,event,detail?" ":"",detail?:"");
}

static void apphost_present(uint64_t frame,void*opaque){
	apphost_runtime*runtime=opaque;
	char detail[48];
	if(!runtime||runtime->first_present)return;
	runtime->first_present=true;
	snprintf(detail,sizeof(detail),"frame=%llu",(unsigned long long)frame);
	apphost_event_log(runtime,"first-present",detail);
}

static void apphost_closed(void*opaque){
	apphost_runtime*runtime=opaque;
	apphost_report_close(runtime);
}

static void apphost_theme_changed(shell_prefs_theme theme,void*opaque)
{
	apphost_runtime *runtime=opaque;
	apphost_event_log(runtime,"rebuild",shell_prefs_theme_name(theme));
}

static void apphost_report_close(apphost_runtime*runtime){
	if(!runtime||runtime->close_logged)return;
	runtime->close_logged=true;
	apphost_event_log(runtime,"close",runtime->input_seen?
		"source=script-input":"source=script");
}

static int apphost_event(const struct window_event*event,void*opaque){
	apphost_runtime*runtime=opaque;
	if(!runtime||!event||runtime->input_seen)return 0;
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&
		event->input.input_type==EV_KEY&&event->input.input_code==KEY_ENTER&&
		event->input.input_value==1){
		runtime->input_seen=true;
		apphost_event_log(runtime,"input-enter",NULL);
	}
	return 0;
}

static bool utf8_valid(const char*text,size_t length){
	for(size_t at=0;at<length;){
		unsigned char c=(unsigned char)text[at++];
		uint32_t code;size_t need;
		if(!c) return false;
		if(c<0x80)continue;
		if(c>=0xc2&&c<=0xdf){code=c&0x1fU;need=1;}
		else if(c>=0xe0&&c<=0xef){code=c&0x0fU;need=2;}
		else if(c>=0xf0&&c<=0xf4){code=c&0x07U;need=3;}
		else return false;
		if(at+need>length)return false;
		for(size_t i=0;i<need;i++){
			unsigned char next=(unsigned char)text[at++];
			if((next&0xc0U)!=0x80U)return false;
			code=(code<<6)|(next&0x3fU);
		}
		if((need==2&&code<0x800U)||(need==3&&code<0x10000U)||
		   (code>=0xd800U&&code<=0xdfffU)||code>0x10ffffU)return false;
	}
	return true;
}

static zip_t*open_bundle(int root){
	int fd,saved;
	struct stat st;
	size_t used=0,length;
	char*data=NULL;
	zip_t*archive=NULL;
	zip_source_t*source;
	fd=openat(root,"archive.zip",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
	if(fd<0)return NULL;
	if(fstat(fd,&st)<0)goto out;
	if(!S_ISREG(st.st_mode)||st.st_uid!=0){errno=EACCES;goto out;}
	if(st.st_size<=0||(uint64_t)st.st_size>PKGD_ARCHIVE_MAX){
		errno=EINVAL;goto out;
	}
	length=(size_t)st.st_size;
	if(!(data=malloc(length)))goto out;
	while(used<length){
		ssize_t n=read(fd,data+used,length-used);
		if(n<0&&errno==EINTR)continue;
		if(n<0)goto out;
		if(n==0){errno=EIO;goto out;}
		used+=(size_t)n;
	}
	source=zip_source_buffer_create(data,length,1,NULL);
	if(!source){errno=ENOMEM;goto out;}
	data=NULL;
	archive=zip_open_from_source(source,ZIP_RDONLY,NULL);
	if(!archive){zip_source_free(source);errno=EINVAL;}
out:
	saved=errno;
	free(data);
	close(fd);
	errno=saved;
	return archive;
}

static int read_bundle(zip_t*archive,const char*path,size_t limit,char**data,size_t*length){
	zip_stat_t entry;
	zip_file_t*file;
	char*buffer;
	size_t used=0;
	if(!pkgd_path_valid(path)){errno=EINVAL;return -1;}
	if(zip_stat(archive,path+1,ZIP_FL_ENC_RAW,&entry)<0){errno=ENOENT;return -1;}
	if((entry.valid&(ZIP_STAT_SIZE|ZIP_STAT_INDEX))!=(ZIP_STAT_SIZE|ZIP_STAT_INDEX)){
		errno=EINVAL;return -1;
	}
	if(entry.size>limit){errno=EFBIG;return -1;}
	if(!(buffer=malloc((size_t)entry.size+1U)))return -1;
	file=zip_fopen_index(archive,entry.index,0);
	if(!file){free(buffer);errno=EIO;return -1;}
	while(used<(size_t)entry.size){
		zip_int64_t n=zip_fread(file,buffer+used,(size_t)entry.size-used);
		if(n<=0)break;
		used+=(size_t)n;
	}
	if(zip_fclose(file)!=0||used!=(size_t)entry.size){
		free(buffer);errno=EIO;return -1;
	}
	if(!utf8_valid(buffer,used)){free(buffer);errno=EINVAL;return -1;}
	buffer[used]=0;*data=buffer;*length=used;return 0;
}

static int css_preflight(const char*text,size_t length){
	aux_css_diag diag;aux_css_sheet*sheet=aux_css_parse(text,length,"<package.css>",&diag);
	if(!sheet)return -1;
	if(aux_css_warning_count(sheet)){
		aux_css_free(sheet);errno=EINVAL;return -1;
	}
	aux_css_free(sheet);return 0;
}

static void apphost_runtime_reset(apphost_runtime*runtime){
	if(!runtime)return;
	if(runtime->ui){
		aux_lv_script_ui_destroy(runtime->ui);runtime->ui=NULL;
	}
	if(runtime->engine.engine){
		script_shutdown(&runtime->engine);
		script_lua.destroy(&runtime->engine);
	}
	runtime->engine=(script){.bus=-1};
	runtime->first_present=false;
	runtime->input_seen=false;
	runtime->close_logged=false;
}

static void apphost_cleanup(void*opaque){
	apphost_runtime*runtime=opaque;
	if(!runtime)return;
	if(runtime->ui&&aux_lv_script_ui_closed(runtime->ui))apphost_report_close(runtime);
	apphost_runtime_reset(runtime);
	free(runtime->xml);free(runtime->css);free(runtime->script_source);
	runtime->xml=NULL;runtime->css=NULL;runtime->script_source=NULL;
}

static void apphost_build(lv_obj_t*screen,void*opaque){
	apphost_runtime*runtime=opaque;aux_lv_script_ui_diag diag;
	if(!runtime||!screen){errno=EINVAL;return;}
	apphost_runtime_reset(runtime);runtime->failed=false;
	runtime->engine=(script){.bus=-1,.restricted=true};
	if(script_lua.init(&runtime->engine)<0){runtime->failed=true;return;}
	runtime->ui=aux_lv_script_ui_load(&runtime->engine,screen,
		runtime->xml,runtime->xml_length,"<package.xml>",runtime->css,
		runtime->css_length,"<package.css>",&diag);
	if(!runtime->ui){runtime->failed=true;apphost_runtime_reset(runtime);return;}
	{
		const aux_lv_script_ui_property_source source={
			.alias="frameworkVersion",.path=PKGD_PATH,
			.name="FrameworkVersion",.type=AUX_LV_XML_SUBJECT_INT,
			.writer_uid=0,.check_writer=true,
		};
		if(aux_lv_script_ui_set_property_sources(runtime->ui,&source,1)<0){
			runtime->failed=true;apphost_runtime_reset(runtime);return;
		}
	}
	(void)aux_lv_script_ui_set_close_observer(runtime->ui,apphost_closed,runtime);
	if(script_lua.eval(&runtime->engine,runtime->script_source,
		runtime->script_length,runtime->script_name,false)<0){
		runtime->failed=true;apphost_runtime_reset(runtime);
	}
}

static int apphost_tick(void*opaque){
	apphost_runtime*runtime=opaque;lv_obj_t*root;
	int dispatched;
	if(!runtime||runtime->failed||!runtime->ui||!runtime->engine.engine){
		errno=EIO;return -1;
	}
	dispatched=aux_lv_script_ui_dispatch(runtime->ui,8);
	if(dispatched<0&&!aux_lv_script_ui_closed(runtime->ui))return -1;
	if(!aux_lv_script_ui_closed(runtime->ui)&&
	   script_step(&runtime->engine,&script_lua,0,8)<0)return -1;
	if(aux_lv_script_ui_closed(runtime->ui)){
		apphost_report_close(runtime);
		printf("apphost: closed %s\n",runtime->manifest.id);
		aux_lv_app_request_quit();return 0;
	}
	if(aux_lv_script_ui_take_redraw(runtime->ui)&&
	   (root=aux_lv_script_ui_root(runtime->ui)))lv_obj_invalidate(root);
	return 0;
}

static int parse_fd(const char*text,int*result){
	char*end;unsigned long value;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>INT_MAX||value<3){errno=EINVAL;return -1;}
	*result=(int)value;return 0;
}

static bool apphost_gui_group(void){
	gid_t groups[32];int count=getgroups(0,NULL);
	if(count<0||count>(int)(sizeof(groups)/sizeof(*groups))){errno=EACCES;return false;}
	if(count&&getgroups(count,groups)<0){errno=EACCES;return false;}
	for(int i=0;i<count;i++)if(groups[i]==WINDOW_GUI_CLIENT_GID)return true;
	errno=EACCES;
	return false;
}

static int load_activity(int root,const char*activity_id,apphost_runtime*runtime){
	char*manifest_text=NULL;size_t manifest_length=0;int result=-1,saved;
	zip_t*archive=open_bundle(root);
	if(!archive)return -1;
	if(read_bundle(archive,"/manifest.json",APPHOST_MANIFEST_MAX,&manifest_text,
		&manifest_length)<0||pkgd_manifest_parse(&runtime->manifest,manifest_text,
		manifest_length)<0)goto done;
	if(strcmp(runtime->manifest.runtime_kind,"script")||
	   strcmp(runtime->manifest.runtime_engine,"lua")){errno=ENOTSUP;goto done;}
	for(size_t i=0;i<runtime->manifest.activity_count;i++)
		if(!strcmp(runtime->manifest.activities[i].id,activity_id)){
			runtime->activity=runtime->manifest.activities[i];break;
		}
	if(!runtime->activity.id[0]){errno=ENOENT;goto done;}
	if(!runtime->activity.view[0]||!runtime->activity.script[0]){errno=EINVAL;goto done;}
	if(read_bundle(archive,runtime->activity.view,APPHOST_XML_MAX,
		&runtime->xml,&runtime->xml_length)<0||
	   read_bundle(archive,runtime->activity.script,APPHOST_SCRIPT_MAX,
		&runtime->script_source,&runtime->script_length)<0)goto done;
	if(runtime->activity.css[0]&&read_bundle(archive,runtime->activity.css,
		APPHOST_CSS_MAX,&runtime->css,&runtime->css_length)<0)goto done;
	if(runtime->css&&css_preflight(runtime->css,runtime->css_length)<0)goto done;
	if(snprintf(runtime->script_name,sizeof(runtime->script_name),"%s",
		runtime->activity.script)>=(int)sizeof(runtime->script_name)){errno=E2BIG;goto done;}
	result=0;
done:
	saved=errno;
	zip_discard(archive);
	free(manifest_text);
	if(result<0)apphost_cleanup(runtime);
	errno=saved;
	return result;
}

int main(int argc,char**argv){
	int root;struct stat st;uid_t uid;gid_t gid;
	apphost_runtime runtime={.engine={.bus=-1}};
	struct aux_lv_app_host host;int result;
	if(argc!=3){fprintf(stderr,"Usage: apphost ROOT_FD ACTIVITY_ID\n");return 2;}
	if(parse_fd(argv[1],&root)<0||!pkgd_identifier_valid(argv[2]))return 2;
	uid=getuid();gid=getgid();
	if(uid<PKGD_APP_UID_BASE||uid>=PKGD_APP_UID_END||geteuid()!=uid||getegid()!=gid||
		!apphost_gui_group()){
		fprintf(stderr,"apphost: identity rejected\n");
		return 1;
	}
	if(fstat(root,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=0){
		fprintf(stderr,"apphost: bundle root rejected: %s\n",strerror(errno));
		return 1;
	}
	if(load_activity(root,argv[2],&runtime)<0){
		fprintf(stderr,"apphost: activity load failed: %s\n",strerror(errno));
		return 1;
	}
	setvbuf(stdout,NULL,_IONBF,0);
	host=(struct aux_lv_app_host){
		.title=runtime.manifest.name[0]?runtime.manifest.name:runtime.manifest.id,
		.build=apphost_build,.event=apphost_event,.present=apphost_present,
		.theme_changed = apphost_theme_changed,
		.tick=apphost_tick,.cleanup=apphost_cleanup,.opaque=&runtime,
	};
	result=apphost_run_window(&host,&runtime.activity);
	apphost_cleanup(&runtime);
	if(result<0)fprintf(stderr,"apphost: window failed: %s\n",strerror(errno));
	return result<0?1:result;
}
