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
	int r;
	uint16_t cw=0,ch=0;
	if(unlikely(!con||!scr||!f))RET(EINVAL);
	memzero(con,sizeof(vconsole));
	if((r=font_direct_get_size(f,'#',&cw,&ch))!=0)return r;
	if(unlikely(cw<=0||ch<=0))RET(EILSEQ);
	if(unlikely(cw>=scr->width))RET(ENOSPC);
	if(unlikely(ch>=scr->height))RET(ENOSPC);
	con->char_width=cw,con->char_height=ch;
	con->cols_cnt=scr->width/con->char_width;
	con->rows_cnt=scr->height/con->char_height;
	if(unlikely(con->cols_cnt<10))RET(ENOSPC);
	if(unlikely(con->rows_cnt<5))RET(ENOSPC);
	con->screen=scr,con->f=f,con->tab_size=8;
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
	if(unlikely(!con||!con->screen))return 0;
	size_t pb=color_format_bits(con->screen->format);
	return (vconsole_get_row_pos_y(con,row)*con->screen->stride)+
		(vconsole_get_col_pos_x(con,col)*pb/8);
}

int vconsole_update(vconsole*con){
	int r;
	if(unlikely(!con||!con->screen))RET(EINVAL);
	if(con->cur_col>=con->cols_cnt){
		con->cur_col=0,con->cur_row++;
		if(con->scroll==SCROLL_LINE){
			area a;
			if(con->cur_row>=con->rows_cnt)con->cur_row=0;
			a.s.x=0,a.s.y=vconsole_get_row_pos_y(con,con->cur_row);
			a.d.x=con->screen->width,a.d.y=a.s.y+con->char_height;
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
	vconsole_update(con);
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
