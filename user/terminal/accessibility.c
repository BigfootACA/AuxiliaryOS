/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static void terminal_accessibility_append_codepoint(
	terminal_app*app,uint32_t code,size_t*length,bool*truncated
){
	char encoded[4];
	size_t count;
	if(*truncated)return;
	if(code>0x10ffffU||(code>=0xd800U&&code<=0xdfffU))code=0xfffdU;
	if(code<=0x7fU){encoded[0]=(char)code;count=1;}
	else if(code<=0x7ffU){
		encoded[0]=(char)(0xc0U|(code>>6));
		encoded[1]=(char)(0x80U|(code&0x3fU));
		count=2;
	}else if(code<=0xffffU){
		encoded[0]=(char)(0xe0U|(code>>12));
		encoded[1]=(char)(0x80U|((code>>6)&0x3fU));
		encoded[2]=(char)(0x80U|(code&0x3fU));
		count=3;
	}else{
		encoded[0]=(char)(0xf0U|(code>>18));
		encoded[1]=(char)(0x80U|((code>>12)&0x3fU));
		encoded[2]=(char)(0x80U|((code>>6)&0x3fU));
		encoded[3]=(char)(0x80U|(code&0x3fU));
		count=4;
	}
	if(*length>app->accessibility_text_capacity-count-1){
		*truncated=true;
		return;
	}
	memcpy(app->accessibility_text+*length,encoded,count);
	*length+=count;
}

/* Drops whole lines from the front, or whole characters of a single one, down to limit. */
static void terminal_accessibility_keep_tail(terminal_app*app,size_t*length,size_t limit){
	size_t least,cut;
	if(!limit||*length<=limit)return;
	least=cut=*length-limit;
	while(cut<*length&&app->accessibility_text[cut-1]!='\n')cut++;
	if(cut==*length){
		cut=least;
		while(cut<*length&&((unsigned char)app->accessibility_text[cut]&0xc0)==0x80)cut++;
	}
	*length-=cut;
	memmove(app->accessibility_text,app->accessibility_text+cut,*length);
}

static void terminal_accessibility_append_text(
	terminal_app*app,size_t*length,bool*truncated,size_t limit
){
	uint64_t top=app->history_sequence-app->view_offset;
	for(size_t row=0;row<app->screen.rows&&!*truncated;row++){
		const gui_terminal_cell*line=terminal_line_at(app,top+row);
		size_t last=0;
		if(!line)return;
		if(row)terminal_accessibility_append_codepoint(app,'\n',length,truncated);
		for(size_t column=0;column<app->screen.columns;column++)
			if(!line[column].continuation&&line[column].code&&
				(line[column].code!=' '||line[column].combining_count))last=column+1;
		for(size_t column=0;column<last&&!*truncated;column++)
			if(!line[column].continuation){
				terminal_accessibility_append_codepoint(
					app,line[column].code?:' ',length,truncated
				);
				for(size_t index=0;index<line[column].combining_count;index++)
					terminal_accessibility_append_codepoint(
						app,line[column].combining[index],length,truncated
					);
			}
		terminal_accessibility_keep_tail(app,length,limit);
	}
}

const char*terminal_accessibility_text(terminal_app*app,size_t limit){
	size_t length=0;
	bool truncated=false;
	if(!app||!app->tsm){errno=EINVAL;return NULL;}
	if(!app->accessibility_text){
		app->accessibility_text=malloc(TERMINAL_ACCESSIBILITY_TEXT_MAX);
		if(!app->accessibility_text)return NULL;
		app->accessibility_text_capacity=TERMINAL_ACCESSIBILITY_TEXT_MAX;
	}
	terminal_accessibility_append_text(app,&length,&truncated,limit);
	app->accessibility_text_length=length;
	app->accessibility_text[length]=0;
	return app->accessibility_text;
}

static int terminal_accessibility_add_button(
	terminal_app*app,uint64_t id,const gui_rect*frame,const char*label
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=TERMINAL_ACCESSIBILITY_SEARCH_GROUP_ID,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=*frame,
		.name=_(label),
		.name_length=strlen(_(label)),
	};
	return gui_accessibility_upsert(&app->accessibility_tree,&node);
}

int terminal_accessibility_build(terminal_app*app){
	gui_accessibility_node node;
	terminal_search_layout layout;
	if(!app||!app->window_alive||!app->tsm){errno=EINVAL;return -1;}
	if(!terminal_accessibility_text(app,0))return -1;
	if(gui_accessibility_tree_init(
		&app->accessibility_tree,app->accessibility_nodes,
		TERMINAL_ACCESSIBILITY_NODE_COUNT
	)<0)return -1;
	node=(gui_accessibility_node){
		.id=TERMINAL_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=app->surface,
		.name=app->title,
		.name_length=strlen(app->title),
	};
	if(gui_accessibility_upsert(&app->accessibility_tree,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TERMINAL_ACCESSIBILITY_WINDOW_ID,
		.parent_id=TERMINAL_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=app->surface,
		.name=app->title,
		.name_length=strlen(app->title),
	};
	if(gui_accessibility_upsert(&app->accessibility_tree,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TERMINAL_ACCESSIBILITY_TERMINAL_ID,
		.parent_id=TERMINAL_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_TERMINAL,
		.state=GUI_ACCESSIBILITY_STATE_MULTILINE,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_INCREMENT)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_DECREMENT)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_SET_VALUE),
		.frame=app->terminal_frame,
		.name=_("Terminal output"),
		.name_length=strlen(_("Terminal output")),
		.value=app->accessibility_text,
		.value_length=app->accessibility_text_length,
		.value_now=(int64_t)app->view_offset,
		.value_minimum=0,
		.value_maximum=(int64_t)app->history_count,
		.value_step=(int64_t)(app->screen.rows>1?app->screen.rows-1:1),
		.numeric=true,
	};
	if(app->focused&&!app->search_active)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	if(gui_accessibility_upsert(&app->accessibility_tree,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TERMINAL_ACCESSIBILITY_SERIAL_ID,
		.parent_id=TERMINAL_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=app->serial_action_frame,
		.name=_("Open serial port"),
		.name_length=strlen(_("Open serial port")),
	};
	if(gui_accessibility_upsert(&app->accessibility_tree,&node)<0)return -1;
	if(!app->search_active)return 0;
	layout=app->search_layout;
	node=(gui_accessibility_node){
		.id=TERMINAL_ACCESSIBILITY_SEARCH_GROUP_ID,
		.parent_id=TERMINAL_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=layout.bar,
		.name=_("Find"),
		.name_length=strlen(_("Find")),
	};
	if(gui_accessibility_upsert(&app->accessibility_tree,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TERMINAL_ACCESSIBILITY_SEARCH_FIELD_ID,
		.parent_id=TERMINAL_ACCESSIBILITY_SEARCH_GROUP_ID,
		.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
		.state=app->focused?GUI_ACCESSIBILITY_STATE_FOCUSED:0,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
		.frame=layout.field,
		.name=_("Find"),
		.name_length=strlen(_("Find")),
		.value=app->search_query?:"",
		.value_length=app->search_length,
	};
	if(gui_accessibility_upsert(&app->accessibility_tree,&node)<0||
		terminal_accessibility_add_button(
			app,TERMINAL_ACCESSIBILITY_SEARCH_PREVIOUS_ID,&layout.previous,N_("Previous match")
		)<0||terminal_accessibility_add_button(
			app,TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID,&layout.next,N_("Next match")
		)<0||terminal_accessibility_add_button(
			app,TERMINAL_ACCESSIBILITY_SEARCH_CLOSE_ID,&layout.close,N_("Close search")
		)<0)return -1;
	return 0;
}

int terminal_accessibility_publish(terminal_app*app){
	uint64_t generation;
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(!(app->client->caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(terminal_accessibility_build(app)<0)return -1;
	return gui_window_client_accessibility_set(
		app->client,&app->accessibility_tree,&generation
	);
}

int terminal_accessibility_handle_event(
	terminal_app*app,const struct window_event*event
){
	uint64_t id;
	int64_t rows;
	size_t target;
	if(!app||!event||event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	id=event->accessibility.node_id;
	if(id==TERMINAL_ACCESSIBILITY_SERIAL_ID){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			app->focused=true;
			app->dirty=true;
			return 1;
		}
		if(event->accessibility.action!=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			errno=ENOTSUP;
			return -1;
		}
		app->serial_request=true;
		app->dirty=true;
		return 1;
	}
	if(id>=TERMINAL_ACCESSIBILITY_SEARCH_FIELD_ID&&
		id<=TERMINAL_ACCESSIBILITY_SEARCH_CLOSE_ID){
		if(!app->search_active){errno=ENOENT;return -1;}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			app->focused=true,app->dirty=true;
			return 1;
		}
		if(event->accessibility.action!=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE||
			id==TERMINAL_ACCESSIBILITY_SEARCH_FIELD_ID){errno=ENOTSUP;return -1;}
		if(id==TERMINAL_ACCESSIBILITY_SEARCH_PREVIOUS_ID){
			if(terminal_app_search_next(app,true)<0)return -1;
		}else if(id==TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID){
			if(terminal_app_search_next(app,false)<0)return -1;
		}else terminal_app_search_close(app);
		return 1;
	}
	if(id!=TERMINAL_ACCESSIBILITY_TERMINAL_ID){
		errno=ENOENT;
		return -1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		app->focused=true;
		app->dirty=true;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_INCREMENT)
		rows=(int64_t)(app->screen.rows>1?app->screen.rows-1:1);
	else if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_DECREMENT)
		rows=-(int64_t)(app->screen.rows>1?app->screen.rows-1:1);
	else if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_SET_VALUE){
		if(event->accessibility.value<0)target=0;
		else if((uint64_t)event->accessibility.value>app->history_count)
			target=app->history_count;
		else target=(size_t)event->accessibility.value;
		rows=(int64_t)target-(int64_t)app->view_offset;
	}else{
		errno=ENOTSUP;
		return -1;
	}
	if(terminal_app_scroll(app,rows)<0)return -1;
	return 1;
}
