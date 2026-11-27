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
#include<unistd.h>
#include<script/script.h>
#define LAUNCH_MAX (2U*1024U*1024U)
typedef struct package_script{char*source;size_t length;bool autorun;char id[128];char path[256];}package_script;
typedef struct package_ui{char*xml;size_t length;aux_lv_script_ui*ui;script engine;bool failed;package_script*scripts;size_t script_count;}package_ui;
#ifdef PKGD_TEST
static unsigned package_runtime_cleanup_count;
#endif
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
		if(!strncmp(name,"attr:",5)){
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
	mxml_node_t*tree,*root,*view,*node;char*text;size_t count=0,capacity=0;
	if(!(tree=mxmlLoadString(NULL,source,MXML_OPAQUE_CALLBACK)))return -1;
	root=mxmlFindElement(tree,tree,"SimpleInitGUI",NULL,NULL,MXML_DESCEND_FIRST);if(!root){mxmlDelete(tree);return -1;}
	collect_scripts(root,ui,&count,&capacity);
	mxmlSetElement(root,"component");
	mxmlElementDeleteAttr(root,"compatible");
	view=mxmlNewElement(root,"view");mxmlElementSetAttr(view,"extends","lv_obj");mxmlElementSetAttr(view,"name","root");
	for(node=mxmlGetFirstChild(root);node;){
		mxml_node_t*next=mxmlGetNextSibling(node);
		const char*tag=mxmlGetType(node)==MXML_ELEMENT?mxmlGetElement(node):NULL;
		/* Keep modern model metadata in component scope for XML bindings. */
		if(node!=view&&(!tag||(
			strcmp(tag,"consts")&&strcmp(tag,"styles")&&
			strcmp(tag,"subjects"))))
			mxmlAdd(view,MXML_ADD_BEFORE,NULL,node);
		node=next;
	}
	remove_legacy_nodes(view);
	text=mxmlSaveAllocString(tree,NULL);mxmlDelete(tree);if(!text)return -1;*output=text;*length=strlen(text);return 0;
}
static void package_runtime_cleanup(package_ui*ui){
	if(!ui)return;
#ifdef PKGD_TEST
	if(ui->ui||ui->engine.engine)package_runtime_cleanup_count++;
#endif
	if(ui->ui){
		aux_lv_script_ui_destroy(ui->ui);
		ui->ui=NULL;
	}
	if(ui->engine.engine){
		script_shutdown(&ui->engine);
		script_lua.destroy(&ui->engine);
	}
	ui->engine=(script){.bus=-1};
}

static void package_cleanup(void*opaque);
static void package_build(lv_obj_t*screen,void*opaque);

#ifdef PKGD_TEST
int pkgd_test_package_rebuild(void){
	static const char xml[]=
		"<component><view name=\"root\"><lv_label name=\"label\" "
		"text=\"package\"/></view></component>";
	static uint32_t pixels[64U*64U];
	package_ui ui={0};
	lv_display_t*display=NULL;
	lv_obj_t*screen;
	unsigned before;
	int result=-1;
	lv_init();
	display=lv_display_create(64,64);
	if(!display)goto done;
	lv_display_set_color_format(display,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(display,pixels,NULL,sizeof(pixels),
		LV_DISPLAY_RENDER_MODE_DIRECT);
	screen=lv_display_get_screen_active(display);
	ui.xml=strdup(xml);ui.length=strlen(xml);
	if(!screen||!ui.xml)goto done;
	before=package_runtime_cleanup_count;
	package_build(screen,&ui);
	if(ui.failed||!ui.ui||!ui.engine.engine)goto done;
	package_build(screen,&ui);
	if(ui.failed||!ui.ui||!ui.engine.engine||
		package_runtime_cleanup_count!=before+1U)goto done;
	result=0;
done:
	package_cleanup(&ui);
	if(display)lv_display_delete(display);
	lv_deinit();
	return result;
}
#endif
static void package_cleanup(void*opaque){
	package_ui*ui=opaque;
	package_runtime_cleanup(ui);
	if(!ui)return;
	free(ui->xml);
	for(size_t i=0;i<ui->script_count;i++)free(ui->scripts[i].source);
	free(ui->scripts);
	memset(ui,0,sizeof(*ui));
}
static void package_build(lv_obj_t*screen,void*opaque){
	package_ui*ui=opaque;aux_lv_script_ui_diag diag;
	package_runtime_cleanup(ui);
	ui->failed=false;
	ui->engine=(script){.bus=-1,.restricted=true};
	if(script_lua.init(&ui->engine)<0){ui->failed=true;return;}
	ui->ui=aux_lv_script_ui_load(&ui->engine,screen,ui->xml,ui->length,
		"package.xml",NULL,0,NULL,&diag);
	if(!ui->ui){ui->failed=true;package_runtime_cleanup(ui);return;}
	{
		const aux_lv_script_ui_property_source source={
			.alias="frameworkVersion",.path=PKGD_PATH,
			.name="FrameworkVersion",.type=AUX_LV_XML_SUBJECT_INT,
			.writer_uid=0,.check_writer=true,
		};
		if(aux_lv_script_ui_set_property_sources(ui->ui,&source,1)<0){
			ui->failed=true;package_runtime_cleanup(ui);return;
		}
	}
	for(size_t i=0;i<ui->script_count;i++)
		if(ui->scripts[i].autorun&&script_lua.eval(&ui->engine,
			ui->scripts[i].source,ui->scripts[i].length,
			ui->scripts[i].id,false)<0){
			ui->failed=true;package_runtime_cleanup(ui);return;
		}
}
static int package_tick(void*opaque){
	package_ui*ui=opaque;
	if(!ui||ui->failed||!ui->ui||!ui->engine.engine){errno=EIO;return -1;}
	if(aux_lv_script_ui_dispatch(ui->ui,8)<0||
	   script_step(&ui->engine,&script_lua,0,8)<0)return -1;
	if(aux_lv_script_ui_take_redraw(ui->ui)){
		if(aux_lv_script_ui_root(ui->ui))aux_lv_app_request_redraw();
	}
	if(aux_lv_script_ui_closed(ui->ui))aux_lv_app_request_quit();
	return 0;
}
static int run_activity(int package_root,const char*activity_path,const char*requested){
	char*layout,*app_xml,*converted;size_t layout_len,app_len,converted_len;
	mxml_node_t*tree,*activity,*node;package_ui ui={0};
	char app_path[PKGD_PATH_MAX],layout_path[PKGD_PATH_MAX];
	if(snprintf(app_path,sizeof(app_path),"/%s",activity_path)>=(int)sizeof(app_path))return -1;
	if(read_package(package_root,app_path,&app_xml,&app_len)<0)return -1;
	tree=mxmlLoadString(NULL,app_xml,MXML_OPAQUE_CALLBACK);free(app_xml);if(!tree)return -1;
	activity=mxmlFindElement(tree,tree,"SimpleInitActivity",NULL,NULL,MXML_DESCEND_FIRST);
	node=activity?mxmlFindElement(activity,activity,"Name",NULL,NULL,MXML_DESCEND_FIRST):NULL;
	const char*name=node?mxmlGetOpaque(node):NULL;if(requested&&requested[0]&&(!name||strcmp(name,requested))){mxmlDelete(tree);errno=ENOENT;return -1;}
	node=activity?mxmlFindElement(activity,activity,"LayoutFile",NULL,NULL,MXML_DESCEND_FIRST):NULL;const char*layout_name=node?mxmlGetOpaque(node):NULL;
	if(!layout_name||layout_name[0]!='/'){mxmlDelete(tree);return -1;}
	snprintf(layout_path,sizeof(layout_path),"%s",layout_name);
	mxmlDelete(tree);
	if(read_package(package_root,layout_path,&layout,&layout_len)<0)return -1;
	if(convert_layout(layout,&converted,&converted_len,&ui)<0){free(layout);package_cleanup(&ui);return -1;}
	free(layout);ui.xml=converted;ui.length=converted_len;
	for(size_t i=0;i<ui.script_count;i++)
		if(read_package(package_root,ui.scripts[i].path,
			&ui.scripts[i].source,&ui.scripts[i].length)<0){package_cleanup(&ui);return -1;}
	struct aux_lv_app_host host={.title="Package",.width=360,.height=280,.build=package_build,.tick=package_tick,.cleanup=package_cleanup,.opaque=&ui};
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
	int result=aux_lv_app_run(&host);return result<0?-1:0;
}
int apphost_main(int argc,char**argv){uid_t uid;gid_t gid;
	if(argc!=6){fprintf(stderr,"Usage: pkgd apphost ZIPFS_FD ACTIVITY_PATH ID UID GID\n");return 2;}
	int zipfs=atoi(argv[1]);
	uid=(uid_t)strtoul(argv[4],NULL,10);gid=(gid_t)strtoul(argv[5],NULL,10);
	if(uid<PKGD_APP_UID_BASE||uid>=PKGD_APP_UID_END||getuid()!=uid||geteuid()!=uid||
	   getgid()!=gid||getegid()!=gid)return 1;
	return run_activity(zipfs,argv[2],argv[3])<0?1:0;
}
