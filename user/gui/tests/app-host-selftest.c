/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-app-host.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/input.h>
#include<poll.h>
#include<pthread.h>
#include<signal.h>
#include<stdio.h>
#include<sys/ioctl.h>
#include<unistd.h>

typedef struct app_host_test{
	bool sent,input,tick;
	int input_error;
}app_host_test;

typedef struct app_host_deadline{
	pthread_t app;
	int done;
}app_host_deadline;

static int tablet_press(void){
	for(unsigned i=0;i<16;i++){
		struct input_absinfo x,y;
		char path[32];
		snprintf(path,sizeof(path),"/dev/input/event%u",i);
		int fd=open(path,O_WRONLY);
		if(fd<0)continue;
		if(ioctl(fd,EVIOCGABS(ABS_X),&x)==0&&ioctl(fd,EVIOCGABS(ABS_Y),&y)==0){
			/* Put the pointer inside the window near the output's top left. */
			struct input_event events[]={
				{.type=EV_ABS,.code=ABS_X,.value=x.minimum+(x.maximum-x.minimum)/32},
				{.type=EV_ABS,.code=ABS_Y,.value=y.minimum+(y.maximum-y.minimum)/32},
				{.type=EV_SYN,.code=SYN_REPORT},
				{.type=EV_KEY,.code=BTN_LEFT,.value=1},
				{.type=EV_SYN,.code=SYN_REPORT},
				{.type=EV_KEY,.code=BTN_LEFT,.value=0},
				{.type=EV_SYN,.code=SYN_REPORT},
			};
			ssize_t written=write(fd,events,sizeof(events));
			int error=written==(ssize_t)sizeof(events)?0:written<0?errno:EIO;
			close(fd);
			return error;
		}
		close(fd);
	}
	return ENODEV;
}

static void build(lv_obj_t*screen,void*opaque){
	(void)opaque;
	lv_label_set_text(lv_label_create(screen),"Standalone apphost");
}

static void present(uint64_t frame,void*opaque){
	app_host_test*test=opaque;
	(void)frame;
	if(test->sent)return;
	test->sent=true;
	test->input_error=tablet_press();
	if(test->input_error)aux_lv_app_request_quit();
}

static int event(const struct window_event*event,void*opaque){
	app_host_test*test=opaque;
	if(event->type==WINDOW_EVENT_POINTER_BUTTON&&event->input.input_code==BTN_LEFT&&
		event->input.input_value==1)test->input=true;
	return AUX_LV_APP_EVENT_NONE;
}

static int tick(void*opaque){
	app_host_test*test=opaque;
	test->tick=true;
	if(test->input)aux_lv_app_request_quit();
	return 0;
}

static void timeout(int signal_number){
	(void)signal_number;
	aux_lv_app_request_quit();
}

static void*watchdog(void*opaque){
	app_host_deadline*deadline=opaque;
	struct pollfd done={.fd=deadline->done,.events=POLLIN};
	if(poll(&done,1,8000)==0)(void)pthread_kill(deadline->app,SIGALRM);
	return NULL;
}

int main(void){
	app_host_test test={0};
	app_host_deadline deadline={.app=pthread_self()};
	pthread_t timer;
	int r,done[2];
	/* This is the guest's init: no desktop or window manager is started. */
	if(signal(SIGALRM,timeout)==SIG_ERR||pipe(done)<0)return 1;
	deadline.done=done[0];
	if(pthread_create(&timer,NULL,watchdog,&deadline)!=0)return 1;
	r=aux_lv_app_run(&(struct aux_lv_app_host){
		.title="Standalone apphost",.width=192,.height=128,.fullscreen=true,
		.build=build,.present=present,.event=event,.tick=tick,.opaque=&test,
	});
	close(done[1]);
	pthread_join(timer,NULL);
	close(done[0]);
	if(r<0||!test.sent||test.input_error){
		printf("FAIL: standalone apphost fixture (run=%d, present=%d, evdev=%d)\n",
			r,test.sent,test.input_error);
		return 1;
	}
	if(!test.input)puts("FAIL: standalone apphost receives pointer input");
	if(!test.tick)puts("FAIL: standalone apphost runs its tick callback");
	if(!test.input||!test.tick)return 1;
	puts("gui-app-host selftest: standalone input and tick passed");
	return 0;
}
