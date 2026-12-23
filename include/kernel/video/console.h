//
// Created by bigfoot on 2023/11/1.
//

#ifndef _VIDEO_CONSOLE_H
#define _VIDEO_CONSOLE_H
#include<stddef.h>
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct vconsole vconsole;
typedef enum vconsole_scroll_type vconsole_scroll_type;
typedef struct screen screen;
typedef struct font font;
struct display_endpoint;

enum vconsole_scroll_type{
	SCROLL_MOVE,  // move all contents in vconsole up one line
	SCROLL_CLEAR, // just clear screen and move cursor to (0, 0)
	SCROLL_LINE,  // move cursor to (0, 0) and clear next line
};

struct vconsole{
	screen*screen;
	uint16_t tab_size;
	uint64_t cur_row;
	uint64_t cur_col;
	uint64_t rows_cnt;
	uint64_t cols_cnt;
	uint64_t char_width;
	uint64_t char_height;
	uint64_t screen_generation;
	vconsole_scroll_type scroll;
	font*f;
	char buffer[64];
	size_t buff_len;
	uint16_t scale;
	void*glyph;
	size_t glyph_size;
};

extern int vconsole_init(vconsole*con,screen*scr,font*f);
extern int vconsole_sync_screen(vconsole*con);
extern int vconsole_set_scale(vconsole*con,uint16_t scale);
extern int vconsole_update(vconsole*con);
extern int vconsole_scroll(vconsole*con);
extern int vconsole_add_char(vconsole*con,uint64_t ch);
extern int vconsole_add_cr(vconsole*con);
extern int vconsole_add_lf(vconsole*con);
extern int vconsole_add_tab(vconsole*con);
extern int vconsole_putchar(vconsole*con,uint64_t ch);
extern int vconsole_draw_char_at(vconsole*con,uint64_t row,uint64_t col,uint64_t ch);
extern uint64_t vconsole_get_row_pos_y(vconsole*con,uint64_t row);
extern uint64_t vconsole_get_col_pos_x(vconsole*con,uint64_t col);
extern uint64_t vconsole_get_pos_pixel(vconsole*con,uint64_t row,uint64_t col);

/* Returns a reference to the scanout of an attached screen console. */
extern struct display_endpoint*screen_console_get_output(void);

/* Panic only: replace every screen console with the end of the log. Never waits. */
extern void screen_console_panic(const char*reason);

#ifdef __cplusplus
}
#endif
#endif
