/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static bool terminal_search_query_valid(const char*text,size_t length){
	size_t offset=0;
	while(offset<length){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(text+offset,length-offset,&used,&code)<0)return false;
		if(!code||code=='\r'||code=='\n')return false;
		offset+=used;
	}
	return true;
}

static bool terminal_search_match_at(
	const terminal_app*app,const gui_terminal_cell*line,size_t start,
	size_t*last
){
	size_t query=0,column=start,combining=0,matched=start;
	if(!app->search_length||start>=app->screen.columns||line[start].continuation)return false;
	while(query<app->search_length){
		const gui_terminal_cell*cell;
		size_t used;
		uint32_t actual,expected;
		if(column>=app->screen.columns||(cell=&line[column])->continuation)return false;
		if(gui_utf8_decode(
			app->search_query+query,app->search_length-query,&used,&expected
		)<0)return false;
		actual=combining?cell->combining[combining-1U]:cell->code?:' ';
		if(actual!=expected)return false;
		query+=used,matched=column,combining++;
		if(combining>cell->combining_count){
			combining=0,column++;
			while(column<app->screen.columns&&line[column].continuation)column++;
		}
	}
	*last=matched;
	return true;
}

static void terminal_search_reveal(terminal_app*app,uint64_t line){
	uint64_t top=app->history_sequence-app->view_offset;
	uint64_t bottom=top+app->screen.rows;
	size_t offset;
	if(line>=top&&line<bottom)return;
	if(line>=app->history_sequence)offset=0;
	else if(line<top)offset=(size_t)(app->history_sequence-line);
	else{
		uint64_t desired_top=line-(app->screen.rows-1U);
		offset=(size_t)(app->history_sequence-desired_top);
	}
	if(offset>app->history_count)offset=app->history_count;
	app->view_offset=offset;
}

static void terminal_search_select(
	terminal_app*app,uint64_t line,size_t first,size_t last
){
	app->search_match_first=(terminal_selection_point){line,first};
	app->search_match_last=(terminal_selection_point){line,last};
	app->selection_anchor=app->search_match_first;
	app->selection_focus=app->search_match_last;
	app->search_match_valid=true,app->search_not_found=false;
	app->selection_valid=true,app->selecting=false,app->touch_selecting=false;
	terminal_search_reveal(app,line);
	app->dirty=true;
}

static void terminal_search_clear_match(terminal_app*app){
	terminal_app_selection_cancel(app);
	app->search_match_valid=false,app->search_not_found=false;
}

static int terminal_search_find(terminal_app*app,bool previous){
	uint64_t oldest,line_count,total,current,start,position,line_offset;
	size_t column,last;
	if(!app->search_length){terminal_search_clear_match(app);return 0;}
	oldest=app->history_sequence-app->history_count;
	line_count=(uint64_t)app->history_count+app->screen.rows;
	if(!line_count||line_count>UINT64_MAX/app->screen.columns){errno=EOVERFLOW;return -1;}
	total=line_count*app->screen.columns;
	if(app->search_match_valid){
		current=(app->search_match_first.line-oldest)*app->screen.columns+
			app->search_match_first.column;
		start=previous?(current?current-1U:total-1U):(current+1U<total?current+1U:0);
	}else start=previous?total-1U:0;
	for(uint64_t step=0;step<total;step++){
		if(previous)
			position=start>=step?start-step:total-1U-(step-start-1U);
		else position=start+step<total?start+step:start+step-total;
		line_offset=position/app->screen.columns;
		column=(size_t)(position%app->screen.columns);
		const gui_terminal_cell*cells=terminal_line_at(app,oldest+line_offset);
		if(cells&&terminal_search_match_at(app,cells,column,&last)){
			terminal_search_select(app,oldest+line_offset,column,last);
			return 1;
		}
	}
	terminal_search_clear_match(app);
	app->search_not_found=true,app->dirty=true;
	return 0;
}

int terminal_app_search_begin(terminal_app*app){
	if(!app||!app->screen_cells){errno=EINVAL;return -1;}
	app->search_active=true,app->search_pointer_down=false;
	app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
	app->dirty=true;
	if(app->search_length){
		terminal_search_clear_match(app);
		return terminal_search_find(app,true)<0?-1:0;
	}
	return 0;
}

void terminal_app_search_close(terminal_app*app){
	if(!app)return;
	app->search_active=false,app->search_match_valid=false;
	app->search_pointer_down=false,app->search_pointer_touch=false;
	app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
	app->dirty=true;
}

int terminal_app_search_insert(
	terminal_app*app,const char*text,size_t length
){
	char*query;
	size_t required,capacity;
	if(!app||!app->search_active||(!text&&length)){errno=EINVAL;return -1;}
	if(!length)return 0;
	if(length>TERMINAL_SEARCH_LIMIT-app->search_length||
		!terminal_search_query_valid(text,length)){errno=EINVAL;return -1;}
	required=app->search_length+length+1U;
	if(required>app->search_capacity){
		capacity=app->search_capacity?:64U;
		while(capacity<required){
			if(capacity>TERMINAL_SEARCH_LIMIT/2U){capacity=TERMINAL_SEARCH_LIMIT+1U;break;}
			capacity*=2U;
		}
		if(!(query=realloc(app->search_query,capacity)))return -1;
		app->search_query=query,app->search_capacity=capacity;
	}
	memcpy(app->search_query+app->search_length,text,length);
	app->search_length+=length,app->search_query[app->search_length]=0;
	terminal_search_clear_match(app);
	return terminal_search_find(app,true)<0?-1:1;
}

int terminal_app_search_backspace(terminal_app*app){
	if(!app||!app->search_active){errno=EINVAL;return -1;}
	if(!app->search_length)return 0;
	do app->search_length--;while(
		app->search_length&&
		((uint8_t)app->search_query[app->search_length]&0xc0U)==0x80U
	);
	app->search_query[app->search_length]=0;
	terminal_search_clear_match(app);
	if(app->search_length&&terminal_search_find(app,true)<0)return -1;
	app->dirty=true;
	return 1;
}

int terminal_app_search_clear(terminal_app*app){
	if(!app||!app->search_active){errno=EINVAL;return -1;}
	if(!app->search_length)return 0;
	app->search_length=0;
	if(app->search_query)app->search_query[0]=0;
	terminal_search_clear_match(app);
	app->dirty=true;
	return 1;
}

int terminal_app_search_next(terminal_app*app,bool previous){
	if(!app||!app->search_active){errno=EINVAL;return -1;}
	return terminal_search_find(app,previous);
}

int terminal_app_search_refresh(terminal_app*app){
	const gui_terminal_cell*line;
	size_t last;
	uint64_t oldest,newest;
	if(!app||!app->screen_cells){errno=EINVAL;return -1;}
	if(!app->search_active||!app->search_length)return 0;
	oldest=app->history_sequence-app->history_count;
	newest=app->history_sequence+app->screen.rows-1U;
	if(app->search_match_valid&&app->search_match_first.line>=oldest&&
		app->search_match_first.line<=newest&&
		(line=terminal_line_at(app,app->search_match_first.line))&&
		terminal_search_match_at(app,line,app->search_match_first.column,&last)&&
		last==app->search_match_last.column){
		if(!terminal_selection_available(app)||
			app->selection_anchor.line!=app->search_match_first.line||
			app->selection_anchor.column!=app->search_match_first.column||
			app->selection_focus.line!=app->search_match_last.line||
			app->selection_focus.column!=app->search_match_last.column)
			terminal_search_select(
				app,app->search_match_first.line,
				app->search_match_first.column,app->search_match_last.column
			);
		return 0;
	}
	terminal_search_clear_match(app);
	return terminal_search_find(app,true)<0?-1:0;
}
