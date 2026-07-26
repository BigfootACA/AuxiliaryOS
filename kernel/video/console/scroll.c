//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>

int vconsole_scroll(vconsole*con){
	if(unlikely(!con||!con->screen))RET(EINVAL);
	switch(con->scroll){
		case SCROLL_MOVE:{
			if(con->rows_cnt>con->cur_row)break;
			size_t row=con->cur_row-con->rows_cnt+1;
			uint64_t sw=con->screen->width;
			uint64_t sh=con->screen->height;
			uint64_t ms=con->char_height*row;
			uint64_t me=con->char_height*(con->rows_cnt-row);
			area src={{0,ms},{sw-1,sh-1}};
			area dest={{0,0},{sw-1,me-1}};
			area fill={{0,me},{sw-1,sh-1}};
			screen_move_block(con->screen,&src,&dest);
			screen_fill_block(con->screen,&fill,color_black);
			con->cur_row=con->rows_cnt-1;
		}break;
		case SCROLL_CLEAR:
			if(con->cur_row<con->rows_cnt)break;
			screen_clear(con->screen);
			con->cur_row=0;
		break;
		case SCROLL_LINE:
			if(con->cur_row>=con->rows_cnt)
				con->cur_row=0;
		break;
		default:RET(ENOTSUP);
	}
	RET(0);
}
