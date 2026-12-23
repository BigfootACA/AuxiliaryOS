/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pin-keys.h"
#include<errno.h>

int settings_pin_keys_wire(lv_obj_t*(*find)(void*ctx,const char*name),void*ctx,
	lv_event_cb_t callback){
	static const struct{const char*name,*key;}keys[]={
		{"p_0","0"},{"p_1","1"},{"p_2","2"},{"p_3","3"},{"p_4","4"},
		{"p_5","5"},{"p_6","6"},{"p_7","7"},{"p_8","8"},{"p_9","9"},
		{"p_backspace","backspace"},{"pin_submit","submit"},
	};
	lv_obj_t*buttons[sizeof(keys)/sizeof(*keys)];
	const size_t count=sizeof(keys)/sizeof(*keys);

	if(!find||!callback){errno=EINVAL;return -1;}
	for(size_t i=0;i<count;i++){
		if(!(buttons[i]=find(ctx,keys[i].name))){errno=ENOENT;return -1;}
		(void)lv_obj_remove_event_cb(buttons[i],callback);
	}
	for(size_t i=0;i<count;i++){
		if(lv_obj_add_event_cb(buttons[i],callback,LV_EVENT_CLICKED,(void*)keys[i].key))continue;
		while(i)(void)lv_obj_remove_event_cb(buttons[--i],callback);
		errno=ENOMEM;
		return -1;
	}
	return 0;
}
