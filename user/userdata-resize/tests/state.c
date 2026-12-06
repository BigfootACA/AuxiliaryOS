/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include "../state.h"

static void expect(struct userdata_resize_record record,
	enum userdata_resize_stage stage,uint64_t gpt,uint64_t dm,uint64_t fs,
	uint64_t checkpoint,enum userdata_resize_action next){
	struct userdata_resize_observation observed={gpt,dm,fs,checkpoint,true,true,true,USERDATA_DM_ATTACHED};
	enum userdata_resize_action action=USERDATA_DONE;
	record.stage=stage;
	assert(!userdata_resize_next(&record,&observed,&action));
	assert(action==next);
}

static void expect_detached(struct userdata_resize_record record,
	enum userdata_resize_stage stage,uint64_t gpt,enum userdata_resize_mapping mapping,
	enum userdata_resize_action next){
	struct userdata_resize_observation observed={.gpt_size=gpt,.gpt_coherent=true,
		.identity_matches=true,.mapping=mapping};
	enum userdata_resize_action action=USERDATA_DONE;
	record.stage=stage;
	assert(!userdata_resize_next(&record,&observed,&action));
	assert(action==next);
}

int main(void){
	struct userdata_resize_record grow={100,200,10,11,USERDATA_OLD};
	struct userdata_resize_record shrink={200,100,10,11,USERDATA_OLD};
	expect(grow,USERDATA_OLD,100,100,100,10,USERDATA_DETACH_DM);
	expect_detached(grow,USERDATA_OLD,100,USERDATA_DM_DETACHED,USERDATA_GROW_GPT);
	expect_detached(grow,USERDATA_OLD,200,USERDATA_DM_DETACHED,USERDATA_RECORD_GPT_GROWN);
	expect_detached(grow,USERDATA_GPT_GROWN,200,USERDATA_DM_DETACHED,USERDATA_REBIND_DM);
	expect_detached(grow,USERDATA_OLD,100,USERDATA_DM_ABSENT,USERDATA_REBIND_DM);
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
	expect(shrink,USERDATA_FS_RESIZED,200,100,100,11,USERDATA_DETACH_DM);
	expect_detached(shrink,USERDATA_FS_RESIZED,200,USERDATA_DM_DETACHED,USERDATA_SHRINK_GPT);
	expect_detached(shrink,USERDATA_FS_RESIZED,100,USERDATA_DM_DETACHED,USERDATA_REBIND_DM);
	expect_detached(shrink,USERDATA_FS_RESIZED,200,USERDATA_DM_ABSENT,USERDATA_REBIND_DM);
	expect(shrink,USERDATA_FS_RESIZED,100,100,100,11,USERDATA_VERIFY);
	expect(shrink,USERDATA_VERIFIED,100,100,100,11,USERDATA_DONE);
	const struct userdata_resize_observation rejected[]={
		{100,100,200,11,true,true,true,USERDATA_DM_ATTACHED}, /* GPT truncated too early */
		{100,100,100,11,true,true,true,USERDATA_DM_ATTACHED}, /* GPT shortened without a durable FS check */
		{200,200,100,10,true,true,true,USERDATA_DM_ATTACHED}, /* no checkpoint proving the shrink */
		{200,200,100,9,true,true,true,USERDATA_DM_ATTACHED}, /* stale checkpoint */
		{200,200,100,11,false,true,true,USERDATA_DM_ATTACHED}, /* torn GPT */
		{200,200,100,11,true,false,true,USERDATA_DM_ATTACHED}, /* uncertain F2FS publication */
		{200,200,100,11,true,true,false,USERDATA_DM_ATTACHED}, /* media or DUN base changed */
	};
	for(unsigned i=0;i<sizeof(rejected)/sizeof(rejected[0]);i++){
		enum userdata_resize_action action=USERDATA_DONE;
		assert(userdata_resize_next(&shrink,&rejected[i],&action)==EUCLEAN);
		assert(action==USERDATA_DONE);
	}
	puts("userdata resize recovery: 29 cases passed");
	return 0;
}
