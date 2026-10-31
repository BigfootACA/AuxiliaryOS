//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stdlib.h>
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

static int vconsole_apply_geometry(vconsole*con,screen_info*info){
	int r;
	uint16_t cw=0,ch=0;
	uint64_t scale=con->scale?con->scale:1;
	/* A few low-level tests use geometry-only consoles without a font. */
	if(!con->f){
		con->screen_generation=info->generation;
		RET(0);
	}
	if((r=font_direct_get_size(con->f,'#',&cw,&ch))!=0)return r;
	if(unlikely(!cw||!ch))RET(EILSEQ);
	if(unlikely(cw*scale>=info->width||ch*scale>=info->height))RET(ENOSPC);
	con->char_width=cw*scale,con->char_height=ch*scale;
	con->cols_cnt=info->width/con->char_width;
	con->rows_cnt=info->height/con->char_height;
	if(unlikely(con->cols_cnt<10||con->rows_cnt<5))RET(ENOSPC);
	if(con->cur_col>=con->cols_cnt)con->cur_col=con->cols_cnt-1;
	if(con->cur_row>=con->rows_cnt)con->cur_row=con->rows_cnt-1;
	con->screen_generation=info->generation;
	RET(0);
}

int vconsole_set_scale(vconsole*con,uint16_t scale){
	int r;
	uint16_t old;
	screen_info info;
	if(unlikely(!con||!con->screen||!scale))RET(EINVAL);
	if((r=screen_get_info(con->screen,&info))!=0)return r;
	old=con->scale,con->scale=scale;
	if((r=vconsole_apply_geometry(con,&info))!=0){
		con->scale=old;
		(void)vconsole_apply_geometry(con,&info);
	}
	return r;
}

int vconsole_sync_screen(vconsole*con){
	int r;
	screen_info info;
	if(unlikely(!con||!con->screen))RET(EINVAL);
	if((r=screen_get_info(con->screen,&info))!=0)return r;
	if(con->screen_generation==info.generation)RET(0);
	return vconsole_apply_geometry(con,&info);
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

static int vconsole_draw_scaled(vconsole*con,point*p,uint64_t ch){
	int r;
	screen_info info;
	void*bitmap=NULL;
	uint16_t w=0,h=0;
	size_t bpp,size,sw,sh;
	uint8_t*src,*dst;
	size_t scale=con->scale;
	if((r=screen_get_info(con->screen,&info))!=0)return r;
	if((r=font_get_bitmap(con->f,ch,&w,&h,info.format,&bitmap))!=0)return r;
	bpp=color_format_bits(info.format)/8;
	if(unlikely(!bpp||!bitmap))RET(EINVAL);
	sw=(size_t)w*scale,sh=(size_t)h*scale,size=sw*sh*bpp;
	if(size>con->glyph_size){
		void*grown=realloc(con->glyph,size);
		if(unlikely(!grown))RET(ENOMEM);
		con->glyph=grown,con->glyph_size=size;
	}
	src=bitmap,dst=con->glyph;
	for(size_t y=0;y<sh;y++)
		for(size_t x=0;x<sw;x++)
			memcpy(dst+(y*sw+x)*bpp,src+((y/scale)*w+x/scale)*bpp,bpp);
	return screen_draw_image(con->screen,p,info.format,con->glyph,sw,sh,NULL);
}

int vconsole_add_char(vconsole*con,uint64_t ch){
	int r;
	point p;
	uint16_t w=0,h=0;
	uint64_t scale;
	if(unlikely(!con||!con->f||!con->screen))RET(EINVAL);
	r=font_direct_get_size(con->f,ch,&w,&h);
	if(unlikely(r!=0))return r;
	if(unlikely(w<=0||h<=0))RET(EILSEQ);
	if(unlikely((r=vconsole_update(con))!=0))return r;
	scale=con->scale?con->scale:1;
	p.x=con->cur_col*con->char_width;
	p.y=con->cur_row*con->char_height;
	if(scale>1)r=vconsole_draw_scaled(con,&p,ch);
	else r=screen_draw_char(con->screen,&p,con->f,ch);
	if(unlikely(r!=0))return r;
	con->cur_col+=MAX(1,((uint64_t)w*scale+con->char_width-1)/con->char_width);
	return vconsole_update(con);
}

int vconsole_draw_char_at(vconsole*con,uint64_t row,uint64_t col,uint64_t ch){
	point p;
	uint64_t scale;
	if(unlikely(!con||!con->f||!con->screen))RET(EINVAL);
	if(unlikely(row>=con->rows_cnt||col>=con->cols_cnt))RET(ERANGE);
	scale=con->scale?con->scale:1;
	p.x=col*con->char_width;
	p.y=row*con->char_height;
	if(scale>1)return vconsole_draw_scaled(con,&p,ch);
	return screen_draw_char(con->screen,&p,con->f,ch);
}

int vconsole_putchar(vconsole*con,uint64_t ch){
	switch(ch){
		case '\r':return vconsole_add_cr(con);
		case '\n':return vconsole_add_lf(con);
		case '\t':return vconsole_add_tab(con);
		default:return vconsole_add_char(con,ch);
	}
}
