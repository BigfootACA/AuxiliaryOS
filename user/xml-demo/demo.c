/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"demo.h"
#include"../script/script.h"
#include<gui/lvgl-app-host.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

extern const char xml_demo_xml[],xml_demo_xml_end[];
extern const char xml_demo_css[],xml_demo_css_end[];
extern const char xml_demo_js[],xml_demo_js_end[];

#define DEMO_EVENT_MAX 8U

static size_t xml_demo_size(const char*start,const char*end){
	return start&&end&&end>=start?(size_t)(end-start):0;
}

void xml_demo_init(xml_demo*demo){
	if(demo)memset(demo,0,sizeof(*demo));
}

static void xml_demo_reset(xml_demo*demo){
	if(!demo)return;
	/* Handles and callbacks refer to the bridge, so close it first. */
	if(demo->ui)aux_lv_script_ui_destroy(demo->ui);
	demo->ui=NULL;
	if(demo->script){
		script_shutdown(demo->script);
		script_js.destroy(demo->script);
		free(demo->script);
	}
	demo->script=NULL;
}

void xml_demo_build(lv_obj_t*screen,void*opaque){
	xml_demo*demo=opaque;
	aux_lv_script_ui_diag diag;
	const char*xml,*css,*js;
	size_t xml_length,css_length,js_length;
	if(!demo||!screen)return;
	xml_demo_reset(demo);
	demo->failed=false;
	xml=xml_demo_xml;css=xml_demo_css;js=xml_demo_js;
	xml_length=xml_demo_size(xml,xml_demo_xml_end);
	css_length=xml_demo_size(css,xml_demo_css_end);
	js_length=xml_demo_size(js,xml_demo_js_end);
	if(!xml_length||!js_length||
	   !(demo->script=calloc(1,sizeof(*demo->script)))){
		demo->failed=true;errno=ENOMEM;return;
	}
	demo->script->bus=-1;
	if(script_js.init(demo->script)<0){
		demo->failed=true;xml_demo_reset(demo);return;
	}
	demo->ui=aux_lv_script_ui_load(demo->script,screen,xml,xml_length,
		"<xml-demo.xml>",css,css_length,"<xml-demo.css>",&diag);
	if(!demo->ui){
		if(diag.css.error)fprintf(stderr,"xml-demo: css: %s:%u: %s\n",
			diag.css.path,diag.css.line,diag.css.message);
		else if(diag.xml.error)fprintf(stderr,"xml-demo: xml: %s:%u: %s\n",
			diag.xml.path,diag.xml.line,diag.xml.message);
		demo->failed=true;xml_demo_reset(demo);return;
	}
	if(script_js.eval(demo->script,js,js_length,"<xml-demo.js>",false)<0){
		demo->failed=true;xml_demo_reset(demo);return;
	}
}

int xml_demo_tick(void*opaque){
	xml_demo*demo=opaque;
	lv_obj_t*root;
	if(!demo||demo->failed||!demo->ui||!demo->script){
		errno=demo&&demo->failed?EINVAL:ENOENT;
		return -1;
	}
	if(aux_lv_script_ui_dispatch(demo->ui,DEMO_EVENT_MAX)<0)return -1;
	if(script_step(demo->script,&script_js,0,DEMO_EVENT_MAX)<0)return -1;
	if(aux_lv_script_ui_closed(demo->ui)){
		aux_lv_app_request_quit();
		return 0;
	}
	if(aux_lv_script_ui_take_redraw(demo->ui)&&(root=aux_lv_script_ui_root(demo->ui)))
		lv_obj_invalidate(root);
	return 0;
}

void xml_demo_cleanup(void*opaque){
	xml_demo*demo=opaque;
	if(demo)xml_demo_reset(demo);
}

aux_lv_script_ui*xml_demo_ui(const xml_demo*demo){
	return demo?demo->ui:NULL;
}
