/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include "state.h"

int userdata_resize_next(const struct userdata_resize_record *record,
	const struct userdata_resize_observation *observed,
	enum userdata_resize_action *action){
	if(!record||!observed||!action)return EINVAL;
	uint64_t old=record->old_size,new=record->new_size;
	uint64_t gpt=observed->gpt_size,dm=observed->dm_size,fs=observed->fs_size;
	uint64_t delta=observed->checkpoint-record->old_checkpoint;
	bool grow=new>old;
	if(!old||!new||old==new||(unsigned)record->stage>USERDATA_VERIFIED||
		(!grow&&record->stage==USERDATA_GPT_GROWN))return EINVAL;
	if(!observed->identity_matches||!observed->gpt_coherent||!observed->fs_clean||
		(gpt!=old&&gpt!=new)||(dm!=old&&dm!=new)||(fs!=old&&fs!=new)||
		fs>dm||dm>gpt||delta>=(UINT64_C(1)<<63))return EUCLEAN;
	if(fs==new&&!delta)return EUCLEAN;
	if(record->stage>=USERDATA_FS_RESIZED&&
		(fs!=new||observed->checkpoint!=record->resized_checkpoint))return EUCLEAN;
	if(record->stage==USERDATA_VERIFIED){
		if(gpt!=new||dm!=new)return EUCLEAN;
		*action=USERDATA_DONE;
	}else if(grow){
		if(gpt==old){
			if(record->stage!=USERDATA_OLD)return EUCLEAN;
			*action=USERDATA_GROW_GPT;
		}else if(record->stage==USERDATA_OLD){
			/* Power was lost after GPT commit, before recording it. */
			if(fs!=old)return EUCLEAN;
			*action=USERDATA_RECORD_GPT_GROWN;
		}else if(dm==old)*action=USERDATA_SET_DM_LENGTH;
		else if(fs==old)*action=USERDATA_RESIZE_FS;
		else if(record->stage==USERDATA_GPT_GROWN)*action=USERDATA_CHECK_FS;
		else *action=USERDATA_VERIFY;
	}else if(record->stage==USERDATA_OLD){
		if(gpt!=old)return EUCLEAN;
		*action=fs==old?USERDATA_RESIZE_FS:USERDATA_CHECK_FS;
	}else if(dm==old)*action=USERDATA_SET_DM_LENGTH;
	else if(gpt==old)*action=USERDATA_SHRINK_GPT;
	else *action=USERDATA_VERIFY;
	return 0;
}
