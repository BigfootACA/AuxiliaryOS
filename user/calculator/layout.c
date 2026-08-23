/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<string.h>

static uint32_t calculator_subtract(uint32_t value,uint32_t amount){
	return value>amount?value-amount:0;
}

static void calculator_track(
	int32_t origin,uint32_t extent,uint32_t gap,unsigned count,unsigned index,
	int32_t*position,uint32_t*size
){
	uint32_t gaps=count>1?gap*(count-1U):0;
	uint32_t available=calculator_subtract(extent,gaps);
	uint32_t base=count?available/count:0;
	uint32_t remainder=count?available%count:0;
	uint32_t before=index*base+(index<remainder?index:remainder)+index*gap;
	*position=origin+(int32_t)before;
	*size=base+(index<remainder);
}

int calculator_layout_compute(
	calculator_layout*layout,uint32_t width,uint32_t height,const gui_theme*theme
){
	uint32_t padding,gap,inner_width,inner_height,title_height;
	uint32_t remaining,readout_height,keypad_height,history_height;
	int32_t keypad_y;
	if(!layout||!width||!height||!theme){errno=EINVAL;return -1;}
	memset(layout,0,sizeof(*layout));
	layout->compact=width<300||height<380;
	padding=layout->compact?4U:theme->padding;
	if(padding>16)padding=16;
	if(padding>width/4)padding=width/4;
	if(padding>height/8)padding=height/8;
	gap=layout->compact?3U:theme->spacing;
	if(!gap)gap=3;
	if(gap>10)gap=10;
	inner_width=calculator_subtract(width,padding*2);
	inner_height=calculator_subtract(height,padding*2);
	title_height=inner_height/6;
	if(title_height>(layout->compact?28U:36U))title_height=layout->compact?28U:36U;
	remaining=calculator_subtract(inner_height,title_height+gap*2);
	readout_height=remaining/4;
	if(readout_height>(layout->compact?68U:96U))readout_height=layout->compact?68U:96U;
	keypad_height=calculator_subtract(remaining,readout_height);
	layout->title=(gui_rect){(int32_t)padding,(int32_t)padding,inner_width,title_height};
	layout->readout=(gui_rect){
		(int32_t)padding,layout->title.y+(int32_t)title_height+(int32_t)gap,
		inner_width,readout_height,
	};
	history_height=readout_height/3;
	layout->history=(gui_rect){
		layout->readout.x,layout->readout.y,layout->readout.width,history_height,
	};
	layout->display=(gui_rect){
		layout->readout.x,layout->readout.y+(int32_t)history_height,
		layout->readout.width,calculator_subtract(readout_height,history_height),
	};
	keypad_y=layout->readout.y+(int32_t)readout_height+(int32_t)gap;
	for(unsigned row=0;row<CALCULATOR_BUTTON_ROWS;row++){
		int32_t y;
		uint32_t cell_height;
		calculator_track(keypad_y,keypad_height,gap,CALCULATOR_BUTTON_ROWS,row,&y,&cell_height);
		for(unsigned column=0;column<CALCULATOR_BUTTON_COLUMNS;column++){
			int32_t x;
			uint32_t cell_width;
			unsigned index=row*CALCULATOR_BUTTON_COLUMNS+column;
			calculator_track(
				(int32_t)padding,inner_width,gap,CALCULATOR_BUTTON_COLUMNS,column,
				&x,&cell_width
			);
			layout->buttons[index]=(gui_rect){x,y,cell_width,cell_height};
		}
	}
	return 0;
}

uint32_t calculator_layout_hit(const calculator_layout*layout,gui_point point){
	if(!layout)return CALCULATOR_BUTTON_NONE;
	for(uint32_t index=0;index<CALCULATOR_BUTTON_COUNT;index++)
		if(!gui_rect_empty(&layout->buttons[index])&&gui_rect_contains(&layout->buttons[index],point))return index;
	return CALCULATOR_BUTTON_NONE;
}
