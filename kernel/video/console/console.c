//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stdbool.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>

int vconsole_init(vconsole*con,screen*scr,font*f){
	if(unlikely(!con||!scr||!f))RET(EINVAL);
	memzero(con,sizeof(vconsole));
	con->screen=scr,con->f=f,con->tab_size=8;
	return vconsole_sync_screen(con);
}

int vconsole_sync_screen(vconsole*con){
	int r;
	uint16_t cw=0,ch=0;
	screen_info info;
	if(unlikely(!con||!con->screen))RET(EINVAL);
	if((r=screen_get_info(con->screen,&info))!=0)return r;
	if(con->screen_generation==info.generation)RET(0);
	/* A few low-level tests use geometry-only consoles without a font. */
	if(!con->f){
		con->screen_generation=info.generation;
		RET(0);
	}
	if((r=font_direct_get_size(con->f,'#',&cw,&ch))!=0)return r;
	if(unlikely(!cw||!ch))RET(EILSEQ);
	if(unlikely(cw>=info.width||ch>=info.height))RET(ENOSPC);
	con->char_width=cw,con->char_height=ch;
	con->cols_cnt=info.width/con->char_width;
	con->rows_cnt=info.height/con->char_height;
	if(unlikely(con->cols_cnt<10||con->rows_cnt<5))RET(ENOSPC);
	if(con->cur_col>=con->cols_cnt)con->cur_col=con->cols_cnt-1;
	if(con->cur_row>=con->rows_cnt)con->cur_row=con->rows_cnt-1;
	con->screen_generation=info.generation;
	RET(0);
}

uint64_t vconsole_get_row_pos_y(vconsole*con,uint64_t row){
	if(unlikely(!con))return 0;
	return row*con->char_height;
}

uint64_t vconsole_get_col_pos_x(vconsole*con,uint64_t col){
	if(unlikely(!con))return 0;
	return col*con->char_width;
}

uint64_t vconsole_get_pos_pixel(vconsole*con,uint64_t row,uint64_t col){
	screen_info info;
	if(unlikely(!con||!con->screen))return 0;
	if(screen_get_info(con->screen,&info)!=0)return 0;
	size_t pb=color_format_bits(info.format);
	return (vconsole_get_row_pos_y(con,row)*info.stride)+
		(vconsole_get_col_pos_x(con,col)*pb/8);
}

int vconsole_update(vconsole*con){
	int r;
	screen_info info;
	if(unlikely(!con||!con->screen))RET(EINVAL);
	if(unlikely((r=vconsole_sync_screen(con))!=0))return r;
	if(unlikely((r=screen_get_info(con->screen,&info))!=0))return r;
	if(con->cur_col>=con->cols_cnt){
		con->cur_col=0,con->cur_row++;
		if(con->scroll==SCROLL_LINE){
			area a;
			if(con->cur_row>=con->rows_cnt)con->cur_row=0;
			a.s.x=0,a.s.y=vconsole_get_row_pos_y(con,con->cur_row);
			a.d.x=info.width,a.d.y=a.s.y+con->char_height;
			if(unlikely((r=screen_fill_block(con->screen,&a,color_black))!=0))return r;
		}
	}
	return vconsole_scroll(con);
}

int vconsole_add_char(vconsole*con,uint64_t ch){
	int r;
	point p;
	uint16_t w=0,h=0;
	if(unlikely(!con||!con->f||!con->screen))RET(EINVAL);
	r=font_direct_get_size(con->f,ch,&w,&h);
	if(unlikely(r!=0))return r;
	if(unlikely(w<=0||h<=0))RET(EILSEQ);
	if(unlikely((r=vconsole_update(con))!=0))return r;
	p.x=con->cur_col*con->char_width;
	p.y=con->cur_row*con->char_height;
	r=screen_draw_char(con->screen,&p,con->f,ch);
	if(unlikely(r!=0))return r;
	con->cur_col+=MAX(1,((uint64_t)w+con->char_width-1)/con->char_width);
	return vconsole_update(con);
}

int vconsole_putchar(vconsole*con,uint64_t ch){
	switch(ch){
		case '\r':return vconsole_add_cr(con);
		case '\n':return vconsole_add_lf(con);
		case '\t':return vconsole_add_tab(con);
		default:return vconsole_add_char(con,ch);
	}
}
