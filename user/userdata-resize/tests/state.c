/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include "../state.h"

static void expect(struct userdata_resize_record record,
	enum userdata_resize_stage stage,uint64_t gpt,uint64_t dm,uint64_t fs,
	uint64_t checkpoint,enum userdata_resize_action next){
	struct userdata_resize_observation observed={gpt,dm,fs,checkpoint,true,true,true};
	enum userdata_resize_action action=USERDATA_DONE;
	record.stage=stage;
	assert(!userdata_resize_next(&record,&observed,&action));
	assert(action==next);
}

int main(void){
	struct userdata_resize_record grow={100,200,10,11,USERDATA_OLD};
	struct userdata_resize_record shrink={200,100,10,11,USERDATA_OLD};
	expect(grow,USERDATA_OLD,100,100,100,10,USERDATA_GROW_GPT);
	expect(grow,USERDATA_OLD,200,100,100,10,USERDATA_RECORD_GPT_GROWN);
	expect(grow,USERDATA_OLD,200,200,100,10,USERDATA_RECORD_GPT_GROWN);
	expect(grow,USERDATA_GPT_GROWN,200,100,100,10,USERDATA_SET_DM_LENGTH);
	expect(grow,USERDATA_GPT_GROWN,200,200,100,10,USERDATA_RESIZE_FS);
	expect(grow,USERDATA_GPT_GROWN,200,200,200,11,USERDATA_CHECK_FS);
	expect(grow,USERDATA_FS_RESIZED,200,200,200,11,USERDATA_VERIFY);
	expect(grow,USERDATA_VERIFIED,200,200,200,11,USERDATA_DONE);
	expect(shrink,USERDATA_OLD,200,200,200,10,USERDATA_RESIZE_FS);
	expect(shrink,USERDATA_OLD,200,200,200,11,USERDATA_RESIZE_FS);
	expect(shrink,USERDATA_OLD,200,200,100,11,USERDATA_CHECK_FS);
	expect(shrink,USERDATA_FS_RESIZED,200,200,100,11,USERDATA_SET_DM_LENGTH);
	expect(shrink,USERDATA_FS_RESIZED,200,100,100,11,USERDATA_SHRINK_GPT);
	expect(shrink,USERDATA_FS_RESIZED,100,100,100,11,USERDATA_VERIFY);
	expect(shrink,USERDATA_VERIFIED,100,100,100,11,USERDATA_DONE);
	const struct userdata_resize_observation rejected[]={
		{100,100,200,11,true,true,true}, /* GPT truncated too early */
		{100,100,100,11,true,true,true}, /* GPT shortened without a durable FS check */
		{200,200,100,10,true,true,true}, /* no checkpoint proving the shrink */
		{200,200,100,9,true,true,true}, /* stale checkpoint */
		{200,200,100,11,false,true,true}, /* torn GPT */
		{200,200,100,11,true,false,true}, /* uncertain F2FS publication */
		{200,200,100,11,true,true,false}, /* media or DUN base changed */
	};
	for(unsigned i=0;i<sizeof(rejected)/sizeof(rejected[0]);i++){
		enum userdata_resize_action action=USERDATA_DONE;
		assert(userdata_resize_next(&shrink,&rejected[i],&action)==EUCLEAN);
		assert(action==USERDATA_DONE);
	}
	puts("userdata resize recovery: 22 cases passed");
	return 0;
}
