/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"preferences.h"
#include<gui/i18n.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static const settings_idle_lock_option settings_idle_lock_options[]={
	{0U,N_("Never")},
	{15U,N_("15 seconds")},
	{30U,N_("30 seconds")},
	{60U,N_("1 minute")},
	{300U,N_("5 minutes")},
	{900U,N_("15 minutes")},
};

static void settings_pin_clear(void*memory,size_t length){
	volatile unsigned char*bytes=memory;
	while(length--)*bytes++=0;
}

int settings_preferences_wm_socket(
	unsigned output,const char*override_path,char*path,size_t path_size
){
	int written;
	if(!path||!path_size||(override_path&&!override_path[0])){errno=EINVAL;return -1;}
	if(!override_path)return gui_wm_client_path(output,path,path_size);
	written=snprintf(path,path_size,"%s",override_path);
	if(written<0||(size_t)written>=path_size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

uint32_t settings_preferences_step_dpi(uint32_t dpi,bool increase){
	if(dpi<SETTINGS_PREFERENCES_DPI_MIN)return SETTINGS_PREFERENCES_DPI_MIN;
	if(dpi>SETTINGS_PREFERENCES_DPI_MAX)return SETTINGS_PREFERENCES_DPI_MAX;
	if(increase){
		if(SETTINGS_PREFERENCES_DPI_MAX-dpi<SETTINGS_PREFERENCES_DPI_STEP)
			return SETTINGS_PREFERENCES_DPI_MAX;
		return dpi+SETTINGS_PREFERENCES_DPI_STEP;
	}
	if(dpi-SETTINGS_PREFERENCES_DPI_MIN<SETTINGS_PREFERENCES_DPI_STEP)
		return SETTINGS_PREFERENCES_DPI_MIN;
	return dpi-SETTINGS_PREFERENCES_DPI_STEP;
}

uint32_t settings_preferences_step_brightness(uint32_t value,bool increase){
	const uint32_t step=5U;
	if(value<SHELL_PREFS_BRIGHTNESS_MIN)return SHELL_PREFS_BRIGHTNESS_MIN;
	if(value>SHELL_PREFS_BRIGHTNESS_MAX)return SHELL_PREFS_BRIGHTNESS_MAX;
	if(increase){
		if(SHELL_PREFS_BRIGHTNESS_MAX-value<step)return SHELL_PREFS_BRIGHTNESS_MAX;
		return value+step;
	}
	if(value-SHELL_PREFS_BRIGHTNESS_MIN<step)return SHELL_PREFS_BRIGHTNESS_MIN;
	return value-step;
}

uint32_t settings_preferences_step_pointer_speed(uint32_t value,bool increase){
	const uint32_t step=10U;
	if(value<SHELL_PREFS_POINTER_SPEED_MIN)return SHELL_PREFS_POINTER_SPEED_MIN;
	if(value>SHELL_PREFS_POINTER_SPEED_MAX)return SHELL_PREFS_POINTER_SPEED_MAX;
	if(increase){
		if(SHELL_PREFS_POINTER_SPEED_MAX-value<step)return SHELL_PREFS_POINTER_SPEED_MAX;
		return value+step;
	}
	if(value-SHELL_PREFS_POINTER_SPEED_MIN<step)return SHELL_PREFS_POINTER_SPEED_MIN;
	return value-step;
}

size_t settings_preferences_idle_lock_option_count(void){
	return sizeof(settings_idle_lock_options)/sizeof(settings_idle_lock_options[0]);
}

const settings_idle_lock_option*settings_preferences_idle_lock_option_at(
	size_t index
){
	if(index>=settings_preferences_idle_lock_option_count())return NULL;
	return &settings_idle_lock_options[index];
}

const settings_idle_lock_option*settings_preferences_idle_lock_option_for_seconds(
	uint32_t seconds
){
	for(size_t index=0;index<settings_preferences_idle_lock_option_count();index++)
		if(settings_idle_lock_options[index].seconds==seconds)
			return &settings_idle_lock_options[index];
	return NULL;
}

int settings_preferences_set_pin(shell_prefs*prefs,const char*pin){
	char hash[SHELL_PREFS_PIN_HASH_MAX];
	size_t length;
	if(!prefs||!pin){errno=EINVAL;return -1;}
	length=strlen(pin);
	if(length<SETTINGS_PIN_MIN_LENGTH||length>SETTINGS_PIN_MAX_LENGTH){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<length;index++)if(pin[index]<'0'||pin[index]>'9'){
		errno=EINVAL;
		return -1;
	}
	if(shell_prefs_store_pin(pin,hash,sizeof(hash))<0)return -1;
	memcpy(prefs->lock_pin_hash,hash,strlen(hash)+1U);
	prefs->lock_enabled=true;
	settings_pin_clear(hash,sizeof(hash));
	return 0;
}

void settings_pin_entry_cancel(settings_pin_entry*entry){
	if(entry)settings_pin_clear(entry,sizeof(*entry));
}

void settings_pin_entry_begin(settings_pin_entry*entry){
	if(!entry)return;
	settings_pin_entry_cancel(entry);
	entry->stage=SETTINGS_PIN_STAGE_ENTER;
}

bool settings_pin_entry_active(const settings_pin_entry*entry){
	return entry&&(entry->stage==SETTINGS_PIN_STAGE_ENTER||
		entry->stage==SETTINGS_PIN_STAGE_CONFIRM);
}

bool settings_pin_entry_wants_ime(
	const settings_pin_entry*entry,bool focused,bool window_alive
){
	return settings_pin_entry_active(entry)&&focused&&window_alive;
}

int settings_pin_entry_digit(settings_pin_entry*entry,unsigned digit){
	size_t length;
	if(!settings_pin_entry_active(entry)||digit>9U){errno=EINVAL;return -1;}
	length=strlen(entry->input);
	if(length>=SETTINGS_PIN_MAX_LENGTH){errno=ENOSPC;return -1;}
	entry->input[length]=(char)('0'+digit);
	entry->input[length+1U]=0;
	entry->feedback=SETTINGS_PIN_FEEDBACK_NONE;
	return 1;
}

int settings_pin_entry_backspace(settings_pin_entry*entry){
	size_t length;
	if(!settings_pin_entry_active(entry)){errno=EINVAL;return -1;}
	length=strlen(entry->input);
	if(!length)return 0;
	entry->input[length-1U]=0;
	entry->feedback=SETTINGS_PIN_FEEDBACK_NONE;
	return 1;
}

int settings_pin_entry_submit(
	settings_pin_entry*entry,char*confirmed_pin,size_t confirmed_size
){
	size_t length;
	if(!settings_pin_entry_active(entry)||!confirmed_pin||
		confirmed_size<SETTINGS_PIN_MAX_LENGTH+1U){errno=EINVAL;return -1;}
	length=strlen(entry->input);
	if(length<SETTINGS_PIN_MIN_LENGTH){
		entry->feedback=SETTINGS_PIN_FEEDBACK_TOO_SHORT;
		return SETTINGS_PIN_SUBMIT_REJECTED;
	}
	if(entry->stage==SETTINGS_PIN_STAGE_ENTER){
		memcpy(entry->first,entry->input,length+1U);
		settings_pin_clear(entry->input,sizeof(entry->input));
		entry->stage=SETTINGS_PIN_STAGE_CONFIRM;
		entry->feedback=SETTINGS_PIN_FEEDBACK_NONE;
		return SETTINGS_PIN_SUBMIT_CONFIRM;
	}
	if(strcmp(entry->first,entry->input)){
		settings_pin_clear(entry->input,sizeof(entry->input));
		entry->feedback=SETTINGS_PIN_FEEDBACK_MISMATCH;
		return SETTINGS_PIN_SUBMIT_REJECTED;
	}
	memcpy(confirmed_pin,entry->input,length+1U);
	settings_pin_entry_cancel(entry);
	return SETTINGS_PIN_SUBMIT_COMPLETE;
}

void settings_cutout_entry_cancel(settings_cutout_entry*entry){
	if(entry)memset(entry,0,sizeof(*entry));
}

static int settings_cutout_entry_format(settings_cutout_entry*entry){
	int written;
	switch(entry->stage){
	case SETTINGS_CUTOUT_STAGE_X:
		written=snprintf(entry->input,sizeof(entry->input),"%d",(int)entry->x);
		break;
	case SETTINGS_CUTOUT_STAGE_Y:
		written=snprintf(entry->input,sizeof(entry->input),"%d",(int)entry->y);
		break;
	case SETTINGS_CUTOUT_STAGE_WIDTH:
		written=snprintf(entry->input,sizeof(entry->input),"%u",(unsigned)entry->width);
		break;
	case SETTINGS_CUTOUT_STAGE_HEIGHT:
		written=snprintf(entry->input,sizeof(entry->input),"%u",(unsigned)entry->height);
		break;
	default:errno=EINVAL;return -1;
	}
	if(written<0||(size_t)written>=sizeof(entry->input)){errno=EOVERFLOW;return -1;}
	entry->replace_input=true;
	entry->feedback=SETTINGS_CUTOUT_FEEDBACK_NONE;
	return 0;
}

void settings_cutout_entry_begin(
	settings_cutout_entry*entry,const shell_prefs*prefs
){
	if(!entry)return;
	settings_cutout_entry_cancel(entry);
	if(!prefs)return;
	entry->stage=SETTINGS_CUTOUT_STAGE_X;
	entry->x=prefs->cutout_x;
	entry->y=prefs->cutout_y;
	entry->width=prefs->cutout_w;
	entry->height=prefs->cutout_h;
	if(settings_cutout_entry_format(entry)<0)settings_cutout_entry_cancel(entry);
}

bool settings_cutout_entry_active(const settings_cutout_entry*entry){
	return entry&&entry->stage>=SETTINGS_CUTOUT_STAGE_X&&
		entry->stage<=SETTINGS_CUTOUT_STAGE_HEIGHT;
}

bool settings_cutout_entry_wants_ime(
	const settings_cutout_entry*entry,bool focused,bool window_alive
){
	return settings_cutout_entry_active(entry)&&focused&&window_alive;
}

bool settings_cutout_entry_signed(const settings_cutout_entry*entry){
	return settings_cutout_entry_active(entry)&&
		(entry->stage==SETTINGS_CUTOUT_STAGE_X||entry->stage==SETTINGS_CUTOUT_STAGE_Y);
}

static void settings_cutout_entry_replace(settings_cutout_entry*entry){
	if(!entry->replace_input)return;
	entry->input[0]=0;
	entry->replace_input=false;
}

int settings_cutout_entry_digit(settings_cutout_entry*entry,unsigned digit){
	size_t length;
	if(!settings_cutout_entry_active(entry)||digit>9U){errno=EINVAL;return -1;}
	settings_cutout_entry_replace(entry);
	length=strlen(entry->input);
	if(length+1U>=sizeof(entry->input)){errno=ENOSPC;return -1;}
	entry->input[length]=(char)('0'+digit);
	entry->input[length+1U]=0;
	entry->feedback=SETTINGS_CUTOUT_FEEDBACK_NONE;
	return 1;
}

int settings_cutout_entry_toggle_sign(settings_cutout_entry*entry){
	size_t length;
	if(!settings_cutout_entry_signed(entry)){errno=EINVAL;return -1;}
	entry->replace_input=false;
	length=strlen(entry->input);
	if(entry->input[0]=='-'){
		memmove(entry->input,entry->input+1U,length);
	}else{
		if(length+1U>=sizeof(entry->input)){errno=ENOSPC;return -1;}
		memmove(entry->input+1U,entry->input,length+1U);
		entry->input[0]='-';
	}
	entry->feedback=SETTINGS_CUTOUT_FEEDBACK_NONE;
	return 1;
}

int settings_cutout_entry_backspace(settings_cutout_entry*entry){
	size_t length;
	if(!settings_cutout_entry_active(entry)){errno=EINVAL;return -1;}
	if(entry->replace_input){
		entry->input[0]=0;
		entry->replace_input=false;
		entry->feedback=SETTINGS_CUTOUT_FEEDBACK_NONE;
		return 1;
	}
	length=strlen(entry->input);
	if(!length)return 0;
	entry->input[length-1U]=0;
	entry->feedback=SETTINGS_CUTOUT_FEEDBACK_NONE;
	return 1;
}

static int settings_cutout_entry_parse(settings_cutout_entry*entry){
	char*end;
	if(!entry->input[0]||!strcmp(entry->input,"-")){
		entry->feedback=SETTINGS_CUTOUT_FEEDBACK_REQUIRED;
		return SETTINGS_CUTOUT_SUBMIT_REJECTED;
	}
	errno=0;
	if(settings_cutout_entry_signed(entry)){
		long value=strtol(entry->input,&end,10);
		if(errno||end==entry->input||*end||value<INT32_MIN||value>INT32_MAX){
			entry->feedback=SETTINGS_CUTOUT_FEEDBACK_RANGE;
			return SETTINGS_CUTOUT_SUBMIT_REJECTED;
		}
		if(entry->stage==SETTINGS_CUTOUT_STAGE_X)entry->x=(int32_t)value;
		else entry->y=(int32_t)value;
	}else{
		unsigned long value;
		if(entry->input[0]=='-'){
			entry->feedback=SETTINGS_CUTOUT_FEEDBACK_RANGE;
			return SETTINGS_CUTOUT_SUBMIT_REJECTED;
		}
		value=strtoul(entry->input,&end,10);
		if(errno||end==entry->input||*end||value>SETTINGS_CUTOUT_SIZE_MAX){
			entry->feedback=SETTINGS_CUTOUT_FEEDBACK_RANGE;
			return SETTINGS_CUTOUT_SUBMIT_REJECTED;
		}
		if(entry->stage==SETTINGS_CUTOUT_STAGE_WIDTH)entry->width=(uint32_t)value;
		else entry->height=(uint32_t)value;
	}
	return SETTINGS_CUTOUT_SUBMIT_NEXT;
}

int settings_cutout_entry_submit(
	settings_cutout_entry*entry,shell_prefs*prefs
){
	int result;
	if(!settings_cutout_entry_active(entry)||!prefs){errno=EINVAL;return -1;}
	result=settings_cutout_entry_parse(entry);
	if(result!=SETTINGS_CUTOUT_SUBMIT_NEXT)return result;
	if(entry->stage!=SETTINGS_CUTOUT_STAGE_HEIGHT){
		entry->stage=(settings_cutout_stage)(entry->stage+1);
		if(settings_cutout_entry_format(entry)<0)return -1;
		return SETTINGS_CUTOUT_SUBMIT_NEXT;
	}
	prefs->cutout_x=entry->x;
	prefs->cutout_y=entry->y;
	prefs->cutout_w=entry->width;
	prefs->cutout_h=entry->height;
	settings_cutout_entry_cancel(entry);
	return SETTINGS_CUTOUT_SUBMIT_COMPLETE;
}

int settings_preferences_commit(
	shell_prefs*current,const shell_prefs*previous,
	const settings_preferences_ops*ops,void*opaque,
	char*status,size_t status_size
){
	int saved;
	if(!current||!previous||!ops||!ops->save||
		!status||!status_size){errno=EINVAL;return -1;}
	if(ops->save(opaque,current)<0){
		saved=errno?:EIO;
		*current=*previous;
		snprintf(status,status_size,"Save failed: %s",strerror(saved));
		errno=saved;
		return -1;
	}
	if(ops->notify&&ops->notify(opaque)<0){
		saved=errno?:EIO;
		snprintf(
			status,status_size,"Saved; desktop reload failed: %s",
			strerror(saved)
		);
		return 1;
	}
	strlcpy(status,"Saved",status_size);
	return 0;
}
