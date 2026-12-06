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
		(!grow&&record->stage==USERDATA_GPT_GROWN)||
		(unsigned)observed->mapping>USERDATA_DM_ABSENT)return EINVAL;
	if(!observed->identity_matches||!observed->gpt_coherent||(gpt!=old&&gpt!=new)||
		(grow&&record->stage>=USERDATA_GPT_GROWN&&gpt!=new)||
		(!grow&&record->stage==USERDATA_OLD&&gpt!=old)||
		(record->stage==USERDATA_VERIFIED&&gpt!=new))return EUCLEAN;
	if(observed->mapping!=USERDATA_DM_ATTACHED){
		if(dm||fs)return EUCLEAN;
		if(observed->mapping==USERDATA_DM_ABSENT)*action=USERDATA_REBIND_DM;
		else if(grow&&record->stage==USERDATA_OLD)
			*action=gpt==old?USERDATA_GROW_GPT:USERDATA_RECORD_GPT_GROWN;
		else if(!grow&&record->stage==USERDATA_FS_RESIZED&&gpt==old)
			*action=USERDATA_SHRINK_GPT;
		else if((grow&&record->stage==USERDATA_GPT_GROWN)||
			(!grow&&record->stage==USERDATA_FS_RESIZED))
			*action=USERDATA_REBIND_DM;
		else return EUCLEAN;
		return 0;
	}
	if(!observed->fs_clean||(dm!=old&&dm!=new)||(fs!=old&&fs!=new)||
		fs>dm||dm>gpt||delta>=(UINT64_C(1)<<63))return EUCLEAN;
	if(fs==new&&!delta)return EUCLEAN;
	if(record->stage>=USERDATA_FS_RESIZED&&
		(fs!=new||observed->checkpoint!=record->resized_checkpoint))return EUCLEAN;
	if(record->stage==USERDATA_VERIFIED){
		if(gpt!=new||dm!=new)return EUCLEAN;
		*action=USERDATA_DONE;
	}else if(grow){
		if(gpt==old){
			*action=USERDATA_DETACH_DM;
		}else if(record->stage==USERDATA_OLD){
			/* Power was lost after GPT commit, before recording it. */
			if(fs!=old)return EUCLEAN;
			*action=USERDATA_RECORD_GPT_GROWN;
		}else if(dm==old)*action=USERDATA_SET_DM_LENGTH;
		else if(fs==old)*action=USERDATA_RESIZE_FS;
		else if(record->stage==USERDATA_GPT_GROWN)*action=USERDATA_CHECK_FS;
		else *action=USERDATA_VERIFY;
	}else if(record->stage==USERDATA_OLD){
		*action=fs==old?USERDATA_RESIZE_FS:USERDATA_CHECK_FS;
	}else if(dm==old)*action=USERDATA_SET_DM_LENGTH;
	else if(gpt==old)*action=USERDATA_DETACH_DM;
	else *action=USERDATA_VERIFY;
	return 0;
}
