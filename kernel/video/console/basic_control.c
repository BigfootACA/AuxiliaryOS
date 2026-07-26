//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>

int vconsole_add_cr(vconsole*con){
	if(unlikely(!con||!con->screen))RET(EINVAL);
	con->cur_col=0;
	return vconsole_update(con);
}

int vconsole_add_lf(vconsole*con){
	if(unlikely(!con||!con->screen))RET(EINVAL);
	con->cur_row++;
	return vconsole_update(con);
}

int vconsole_add_tab(vconsole*con){
	if(unlikely(!con||!con->screen))RET(EINVAL);
	con->cur_col+=con->tab_size-(con->cur_col%con->tab_size);
	return vconsole_update(con);
}
