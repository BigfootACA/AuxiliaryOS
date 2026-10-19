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
	int r;
	screen_info info;
	if(unlikely(!con||!con->screen))RET(EINVAL);
	if(unlikely((r=vconsole_sync_screen(con))!=0))return r;
	if(unlikely((r=screen_get_info(con->screen,&info))!=0))return r;
	switch(con->scroll){
		case SCROLL_MOVE:{
			if(con->rows_cnt>con->cur_row)break;
			size_t row=con->cur_row-con->rows_cnt+1;
			/* Each move rewrites the whole framebuffer, so scroll a quarter screen at once. */
			row=MAX(row,con->rows_cnt/4);
			uint64_t sw=info.width;
			uint64_t sh=info.height;
			uint64_t ms;
			if(unlikely(!con->char_height||row>=sh/con->char_height)){
				if(unlikely((r=screen_clear(con->screen))!=0))return r;
				con->cur_row=0;
				break;
			}
			ms=con->char_height*row;
			area src={{0,ms},{sw,sh}};
			area dest={{0,0},{sw,sh-ms}};
			area fill={{0,sh-ms},{sw,sh}};
			if(unlikely((r=screen_move_block(con->screen,&src,&dest))!=0))return r;
			if(unlikely((r=screen_fill_block(con->screen,&fill,color_black))!=0))return r;
			con->cur_row-=row;
		}break;
		case SCROLL_CLEAR:
			if(con->cur_row<con->rows_cnt)break;
			if(unlikely((r=screen_clear(con->screen))!=0))return r;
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
