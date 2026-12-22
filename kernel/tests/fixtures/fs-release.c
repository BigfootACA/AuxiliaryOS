/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/tests/fs-release.h>
#include<kernel/core/log.h>
#include<kernel/fs/buffer.h>
#include<kernel/storage/block.h>
#include<stdlib.h>

#define TAG "selftest"

typedef struct release_wait{
	struct release_wait*next;
	void*source;
	void(*release)(void*source);
	completion done;
}release_wait;

static spinlock waits_lock=spinlock_initiator;
static release_wait*waits;

static void released(void*source){
	release_wait**at,*wait=NULL;
	spinlock_lock(&waits_lock);
	for(at=&waits;*at;at=&(*at)->next)if((*at)->source==source){
		wait=*at,*at=wait->next;
		break;
	}
	spinlock_unlock(&waits_lock);
	if(!wait)return;
	if(wait->release)wait->release(source);
	complete(&wait->done);
}

bool selftest_filesystem_release(filesystem*fs){
	gendisk*d=fs->source;
	release_wait*wait=zalloc(sizeof(*wait));
	bool done,no_media;
	if(!wait){
		log_error("FAIL: cannot wait for a test volume release");
		return false;
	}
	completion_init(&wait->done,"test-volume-release");
	wait->source=d,wait->release=fs->source_release;
	fs->source_release=released;
	spinlock_lock(&waits_lock);
	wait->next=waits,waits=wait;
	spinlock_unlock(&waits_lock);
	filesystem_unref(fs);
	if(d)buffer_release_retry(d);
	done=!wait_for_completion_timeout(&wait->done,1000);
	if(!done&&d){
		/* A deliberately broken volume cannot be written back any more. */
		spinlock_lock(&d->lifetime_lock);
		no_media=d->no_media,d->no_media=true;
		spinlock_unlock(&d->lifetime_lock);
		buffer_release_retry(d);
		done=!wait_for_completion_timeout(&wait->done,10000);
		if(done){
			spinlock_lock(&d->lifetime_lock);
			d->no_media=no_media;
			spinlock_unlock(&d->lifetime_lock);
		}
	}
	/* The entry of a release which never came stays for its late caller. */
	if(done)free(wait);
	else log_error("FAIL: a test volume is still not released");
	return done;
}
