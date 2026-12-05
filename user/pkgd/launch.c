/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-script-ui.h>
#include<gui/lvgl-xml.h>
#include<ipcbus.h>
#include<mxml.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/window.h>
#include<unistd.h>
#include<script/script.h>
#define LAUNCH_MAX (2U*1024U*1024U)
typedef struct package_script{char*source;size_t length;bool autorun;char id[128];char path[256];}package_script;
typedef struct package_ui{char*xml;size_t length;aux_lv_script_ui*ui;script engine;bool failed;struct pkgd_app*app;package_script*scripts;size_t script_count;}package_ui;
static int read_package(int root,const char*entry,char**data,size_t*size){
	struct stat st;int fd;size_t used=0;ssize_t n;char*out;char path[PKGD_PATH_MAX];
	if(!entry||entry[0]!='/'){errno=EINVAL;return -1;}
	if(snprintf(path,sizeof(path),"%s",entry+1)>=(int)sizeof(path)||!pkgd_path_valid(entry)){errno=EINVAL;return -1;}
	if((fd=openat(root,path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
	if(fstat(fd,&st)<0||st.st_size<0||(size_t)st.st_size>LAUNCH_MAX){close(fd);errno=EFBIG;return -1;}
	if(!S_ISREG(st.st_mode)){close(fd);errno=EINVAL;return -1;}
	if(!(out=malloc((size_t)st.st_size+1U))){close(fd);return -1;}
	while(used<(size_t)st.st_size&&(n=read(fd,out+used,(size_t)st.st_size-used))>0)used+=(size_t)n;
	close(fd);if(used!=(size_t)st.st_size){free(out);errno=EIO;return -1;}
	out[used]=0;*data=out;*size=used;return 0;
}
static void collect_scripts(mxml_node_t*node,package_ui*ui,size_t*count,size_t*capacity){
	mxml_node_t*child;
	if(!node)return;
	if(mxmlGetType(node)==MXML_ELEMENT&&
	   !strcmp(mxmlGetElement(node),"Code")){
		package_script*grown;
		if(*count==*capacity){
			*capacity=*capacity?*capacity*2U:4;
			grown=realloc(ui->scripts,*capacity*sizeof(*grown));
			if(!grown)return;
			ui->scripts=grown;
		}
		memset(ui->scripts+*count,0,sizeof(*ui->scripts));
		const char*value=mxmlElementGetAttr(node,"id");if(value)snprintf(ui->scripts[*count].id,sizeof(ui->scripts[*count].id),"%s",value);
		value=mxmlElementGetAttr(node,"src");if(value)snprintf(ui->scripts[*count].path,sizeof(ui->scripts[*count].path),"%s",value);
		value=mxmlElementGetAttr(node,"autorun");ui->scripts[*count].autorun=value&&(!strcmp(value,"true")||!strcmp(value,"1"));
		(*count)++;ui->script_count=*count;
	}
	for(child=mxmlGetFirstChild(node);child;child=mxmlGetNextSibling(child))
		collect_scripts(child,ui,count,capacity);
}
static void convert_attrs(mxml_node_t*node){
	const char*tag=mxmlGetElement(node);
	int index;
	if(!strcmp(tag,"Label"))mxmlSetElement(node,"lv_label");
	else if(!strcmp(tag,"Button"))mxmlSetElement(node,"lv_button");
	else if(!strcmp(tag,"Wrapper")||!strcmp(tag,"Container"))mxmlSetElement(node,"lv_obj");
	for(index=mxmlElementGetAttrCount(node)-1;index>=0;index--){
		const char*name=NULL,*value=mxmlElementGetAttrByIndex(node,index,&name);
		char key[80];
		if(!name||!value)continue;
		if(!strcmp(name,"id")){
			mxmlElementSetAttr(node,"name",value);
			mxmlElementDeleteAttr(node,name);
		}else if(!strncmp(name,"attr:",5)){
			const char*attribute=name+5;
			if(!strcmp(attribute,"center")&&(!strcmp(value,"true")||!strcmp(value,"1")))
				attribute="align",value="center";
			snprintf(key,sizeof(key),"%s",attribute);
			for(char*p=key;*p;p++)if(*p=='-')*p='_';
			mxmlElementSetAttr(node,key,value);
			mxmlElementDeleteAttr(node,name);
		}else if(!strncmp(name,"style:",6)){
			const char*style=name+6;
			if(!strcmp(style,"text-align"))style="text_align";
			else if(!strcmp(style,"bg-color"))style="bg_color";
			else if(!strcmp(style,"text-color"))style="text_color";
			else if(!strcmp(style,"border-width"))style="border_width";
			else if(!strcmp(style,"pad-all"))style="pad_all";
			else if(!strcmp(style,"pad-column"))style="pad_column";
			else if(!strcmp(style,"radius"))style="radius";
			snprintf(key,sizeof(key),"style_%s",style);
			for(char*p=key+6;*p;p++)if(*p=='-')*p='_';
			mxmlElementSetAttr(node,key,value);
			mxmlElementDeleteAttr(node,name);
		}
	}
}
static void convert_events(mxml_node_t*node){
	struct{char trigger[32];char callback[64];}events[8];unsigned count=0;
	for(int index=mxmlElementGetAttrCount(node)-1;index>=0;index--){
		const char*name=NULL,*value=mxmlElementGetAttrByIndex(node,index,&name);
		if(!name||!value||strncmp(name,"event:",6))continue;
		if(count>=sizeof(events)/sizeof(*events)||strlen(name+6)>=sizeof(events[count].trigger)||strlen(value)>=sizeof(events[count].callback))continue;
		snprintf(events[count].trigger,sizeof(events[count].trigger),"%s",name+6);
		snprintf(events[count].callback,sizeof(events[count].callback),"%s",value);
		count++;mxmlElementDeleteAttr(node,name);
	}
	for(unsigned index=0;index<count;index++){
		mxml_node_t*event=mxmlNewElement(node,"lv_event-call_function");
		if(!event)continue;
		mxmlElementSetAttr(event,"trigger",events[index].trigger);
		mxmlElementSetAttr(event,"callback",events[index].callback);
	}
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;child=mxmlGetNextSibling(child))
		if(mxmlGetType(child)==MXML_ELEMENT)convert_events(child);
}
static void remove_legacy_nodes(mxml_node_t*parent){
	mxml_node_t*node,*next;
	for(node=mxmlGetFirstChild(parent);node;node=next){
		next=mxmlGetNextSibling(node);
		if(mxmlGetType(node)==MXML_ELEMENT){
			const char*tag=mxmlGetElement(node);
			if(!strcmp(tag,"Code")||!strcmp(tag,"Style")){mxmlDelete(node);continue;}
			remove_legacy_nodes(node);
			convert_attrs(node);
		}
	}
}
static int convert_layout(const char*source,char**output,size_t*length,package_ui*ui){
	mxml_node_t*tree,*root,*view,*node,*next;char*text;size_t count=0,capacity=0;
	if(!(tree=mxmlLoadString(NULL,source,MXML_OPAQUE_CALLBACK)))return -1;
	root=mxmlFindElement(tree,tree,"SimpleInitGUI",NULL,NULL,MXML_DESCEND_FIRST);if(!root){mxmlDelete(tree);return -1;}
	collect_scripts(root,ui,&count,&capacity);
	mxmlSetElement(root,"component");
	mxmlElementDeleteAttr(root,"compatible");
	view=mxmlNewElement(root,"view");mxmlElementSetAttr(view,"extends","lv_obj");mxmlElementSetAttr(view,"name","root");
	for(node=mxmlGetFirstChild(root);node;node=next){
		next=mxmlGetNextSibling(node);
		if(node!=view)mxmlAdd(view,MXML_ADD_BEFORE,NULL,node);
	}
	remove_legacy_nodes(view);
	convert_events(view);
	text=mxmlSaveAllocString(tree,NULL);mxmlDelete(tree);if(!text)return -1;*output=text;*length=strlen(text);return 0;
}
static void package_cleanup(void*opaque){
	package_ui*ui=opaque;if(!ui)return;
	if(ui->ui)aux_lv_script_ui_destroy(ui->ui);
	if(ui->engine.engine){script_shutdown(&ui->engine);script_lua.destroy(&ui->engine);}
	if(ui->app)pkgd_app_close(ui->app);
	free(ui->xml);for(size_t i=0;i<ui->script_count;i++)free(ui->scripts[i].source);free(ui->scripts);memset(ui,0,sizeof(*ui));
}
static void package_build(lv_obj_t*screen,void*opaque){
	package_ui*ui=opaque;aux_lv_script_ui_diag diag;size_t count=0;
	const script_api*apis=pkgd_app_api_table(&count);
	aux_lv_script_ui_apis host={.apis=apis,.count=count,.data=ui->app};
	ui->engine=(script){.bus=-1,.restricted=true};
	if(script_lua.init(&ui->engine)<0){ui->failed=true;return;}
	ui->ui=aux_lv_script_ui_load_with_apis(&ui->engine,screen,ui->xml,ui->length,
		"package.xml",NULL,0,NULL,&host,&diag);
	if(!ui->ui){ui->failed=true;package_cleanup(ui);return;}
	for(size_t i=0;i<ui->script_count;i++)
		if(ui->scripts[i].autorun&&script_lua.eval(&ui->engine,
			ui->scripts[i].source,ui->scripts[i].length,
			ui->scripts[i].id,false)<0){ui->failed=true;return;}
}
static int package_tick(void*opaque){package_ui*ui=opaque;if(ui->failed)return -1;if(aux_lv_script_ui_dispatch(ui->ui,8)<0||script_step(&ui->engine,&script_lua,0,8)<0)return -1;if(aux_lv_script_ui_closed(ui->ui))aux_lv_app_request_quit();return 0;}
static bool apphost_gui_group(void){
	gid_t groups[32];int count=getgroups(0,NULL);

	if(count<0||count>(int)(sizeof(groups)/sizeof(*groups))){errno=EACCES;return false;}
	if(count&&getgroups(count,groups)<0){errno=EACCES;return false;}
	for(int i=0;i<count;i++)if(groups[i]==WINDOW_GUI_CLIENT_GID)return true;
	errno=EACCES;
	return false;
}

static bool apphost_network_grant(const char*id){
	int bus=ipcbus_create();bool granted=false;int64_t cursor=0;
	if(bus<0)return false;
	for(;;){
		ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
		int64_t next=0;
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"cursor");ipcbus_write_int(&writer,cursor);
		ipcbus_write_map_end(&writer);
		if(ipcbus_call_method_writer(bus,PKGD_PATH,"Grants",&writer,&reply)>=0&&reply.status>=0){
			ipcbus_view entries=ipcbus_view_get(reply.value,"entries");
			(void)ipcbus_view_int(ipcbus_view_get(reply.value,"next"),&next);
			for(size_t i=0;entries.at&&i<ipcbus_view_count(entries);i++){
				ipcbus_view entry=ipcbus_view_at(entries,i);
				const char*entry_id=ipcbus_view_string(ipcbus_view_get(entry,"id"),NULL);
				ipcbus_view grants;
				if(!entry_id||strcmp(entry_id,id))continue;
				grants=ipcbus_view_get(entry,"grants");
				for(size_t j=0;grants.at&&j<ipcbus_view_count(grants);j++){
					const char*name=ipcbus_view_string(ipcbus_view_get(
						ipcbus_view_at(grants,j),"name"),NULL);
					if(name&&!strcmp(name,PKGD_PERMISSION_NETWORK))granted=true;
				}
			}
		}
		ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);
		if(granted||next<=cursor)break;
		cursor=next;
	}
	ipcbus_destroy(bus);
	return granted;
}
static int run_activity(int package_root,const char*activity_path,const char*requested,
	const char*package_id,const char*allowed,bool network){
	char*layout,*app_xml,*converted;size_t layout_len,app_len,converted_len;
	mxml_node_t*tree,*activity,*node;package_ui ui={0};int zipfs=-1;
	char app_path[PKGD_PATH_MAX],layout_path[PKGD_PATH_MAX];
	zipfs=openat(package_root,"zipfs",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(zipfs>=0)package_root=zipfs;
	else if(errno!=ENOENT)return -1;
	if(snprintf(app_path,sizeof(app_path),"/%s",activity_path)>=(int)sizeof(app_path))goto fail;
	if(read_package(package_root,app_path,&app_xml,&app_len)<0)goto fail;
	tree=mxmlLoadString(NULL,app_xml,MXML_OPAQUE_CALLBACK);free(app_xml);if(!tree)goto fail;
	activity=mxmlFindElement(tree,tree,"SimpleInitActivity",NULL,NULL,MXML_DESCEND_FIRST);
	node=activity?mxmlFindElement(activity,activity,"Name",NULL,NULL,MXML_DESCEND_FIRST):NULL;
	const char*name=node?mxmlGetOpaque(node):NULL;
	if(requested&&requested[0]&&(!name||strcmp(name,requested))){
		mxmlDelete(tree);errno=ENOENT;goto fail;
	}
	node=activity?mxmlFindElement(activity,activity,"LayoutFile",NULL,NULL,MXML_DESCEND_FIRST):NULL;const char*layout_name=node?mxmlGetOpaque(node):NULL;
	if(!layout_name||layout_name[0]!='/'){mxmlDelete(tree);goto fail;}
	snprintf(layout_path,sizeof(layout_path),"%s",layout_name);
	mxmlDelete(tree);
	if(read_package(package_root,layout_path,&layout,&layout_len)<0)goto fail;
	if(convert_layout(layout,&converted,&converted_len,&ui)<0){free(layout);package_cleanup(&ui);goto fail;}
	free(layout);ui.xml=converted;ui.length=converted_len;
	for(size_t i=0;i<ui.script_count;i++)
		if(read_package(package_root,ui.scripts[i].path,
			&ui.scripts[i].source,&ui.scripts[i].length)<0){package_cleanup(&ui);goto fail;}
	if(pkgd_app_open(package_id,network,allowed,&ui.app)<0){package_cleanup(&ui);goto fail;}
	struct aux_lv_app_host host={.title="Package",.width=360,.height=280,.build=package_build,.tick=package_tick,.cleanup=package_cleanup,.opaque=&ui,.once=true};
	shell_prefs prefs;
	gui_window_caps caps;
	uint32_t dpi;
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.dpi=dpi;
	host.width=shell_prefs_scale(host.width,dpi);
	host.height=shell_prefs_scale(host.height,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	int result=aux_lv_app_run(&host);
	if(zipfs>=0)close(zipfs);
	return result<0?-1:0;

fail:
	if(zipfs>=0)close(zipfs);
	return -1;
}
int apphost_main(int argc,char**argv){uid_t uid,gid;bool network=false;struct stat st;
	if(argc!=8&&argc!=9){fprintf(stderr,"Usage: apphost ROOT_FD ACTIVITY_PATH ID ACTIVITY UID GID ALLOWED\n");return 2;}
	int zipfs=atoi(argv[1]);
	uid=(uid_t)strtoul(argv[5],NULL,10);gid=(gid_t)strtoul(argv[6],NULL,10);
	if(uid<PKGD_APP_UID_BASE||uid>=PKGD_APP_UID_END||getuid()!=uid||geteuid()!=uid||
	   getgid()!=gid||getegid()!=gid||!apphost_gui_group())return 1;
	if(fstat(zipfs,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=0)return 1;
	network=apphost_network_grant(argv[3]);
	return run_activity(zipfs,argv[2],argv[4],argv[3],argv[7],network)<0?1:0;
}
