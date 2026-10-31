/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<linux/input.h>
#include<sys/ioctl.h>

#define INPUT_DEVICES 64U
#define INPUT_EVENTS 64U

static bool has_key(const uint8_t*bits,unsigned code){
	return bits[code/8U]&(1U<<(code%8U));
}

static int open_volume_device(char*path,size_t length){
	for(unsigned index=0;index<INPUT_DEVICES;index++){
		uint8_t keys[(KEY_CNT+7U)/8U];
		int fd;
		snprintf(path,length,"/dev/input/event%u",index);
		fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);
		if(fd<0)continue;
		memzero(keys,sizeof(keys));
		if(ioctl(fd,EVIOCGBIT(EV_KEY,sizeof(keys)),keys)>=0&&
			has_key(keys,KEY_VOLUMEUP)&&has_key(keys,KEY_VOLUMEDOWN))
			return fd;
		close(fd);
	}
	errno=ENODEV;
	return -1;
}

int main(void){
	struct input_event events[INPUT_EVENTS];
	char path[64];
	unsigned seen=0;
	int fd;
	setvbuf(stdout,NULL,_IONBF,0);
	if((fd=open_volume_device(path,sizeof(path)))<0){
		printf("console-scrollback-input: %s\n",strerror(errno));
		return 1;
	}
	printf("console-scrollback-input: ready %s\n",path);
	while(seen<2){
		struct pollfd ready={.fd=fd,.events=POLLIN};
		int r=poll(&ready,1,15000);
		if(r<0&&errno==EINTR)continue;
		if(r<0||!r){
			if(!r)errno=ETIMEDOUT;
			printf("console-scrollback-input: %s\n",strerror(errno));
			close(fd);
			return 1;
		}
		ssize_t length=read(fd,events,sizeof(events));
		if(length<0&&(errno==EAGAIN||errno==EWOULDBLOCK))continue;
		if(length<0||length%(ssize_t)sizeof(*events)){
			printf("console-scrollback-input: read: %s\n",strerror(errno));
			close(fd);
			return 1;
		}
		for(size_t index=0;index<(size_t)length/sizeof(*events);index++){
			struct input_event*event=&events[index];
			if(event->type!=EV_KEY||event->code!=KEY_VOLUMEUP)continue;
			printf("console-scrollback-input: volume-up value=%d\n",event->value);
			seen++;
		}
	}
	close(fd);
	printf("console-scrollback-input: userspace received volume key events\n");
	return 0;
}
