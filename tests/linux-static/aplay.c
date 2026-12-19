/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal raw PCM player over the Linux ALSA ioctl ABI. */
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<unistd.h>
#include<sound/asound.h>

#define RATE 48000U
#define CHANNELS 2U
#define PERIOD 1024U
#define PERIODS 4U

static void interval(struct snd_pcm_hw_params*hw,int param,unsigned value){
	struct snd_interval*v=&hw->intervals[param-
		SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
	v->min=v->max=value;
	v->integer=1;
}

static void mask(struct snd_mask*m,unsigned bit){
	m->bits[bit/32]|=1U<<(bit%32);
}

static int configure(int fd){
	struct snd_pcm_hw_params hw;
	struct snd_pcm_sw_params sw;
	memset(&hw,0,sizeof(hw));
	mask(&hw.masks[SNDRV_PCM_HW_PARAM_ACCESS],
		SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	mask(&hw.masks[SNDRV_PCM_HW_PARAM_FORMAT],
		SNDRV_PCM_FORMAT_S16_LE);
	interval(&hw,SNDRV_PCM_HW_PARAM_RATE,RATE);
	interval(&hw,SNDRV_PCM_HW_PARAM_CHANNELS,CHANNELS);
	interval(&hw,SNDRV_PCM_HW_PARAM_PERIOD_SIZE,PERIOD);
	interval(&hw,SNDRV_PCM_HW_PARAM_PERIODS,PERIODS);
	interval(&hw,SNDRV_PCM_HW_PARAM_BUFFER_SIZE,PERIOD*PERIODS);
	if(ioctl(fd,SNDRV_PCM_IOCTL_HW_PARAMS,&hw)<0)return -1;
	memset(&sw,0,sizeof(sw));
	sw.avail_min=1;
	sw.start_threshold=1;
	sw.boundary=1U<<30;
	return ioctl(fd,SNDRV_PCM_IOCTL_SW_PARAMS,&sw);
}

static int raw_offset(FILE*f){
	unsigned char header[12];
	if(fread(header,1,sizeof(header),f)!=sizeof(header))return -1;
	if(memcmp(header,"RIFF",4)||memcmp(header+8,"WAVE",4)){
		fseek(f,0,SEEK_SET);
		return 0;
	}
	for(;;){
		unsigned char chunk[8];
		uint32_t size;
		if(fread(chunk,1,sizeof(chunk),f)!=sizeof(chunk))return -1;
		memcpy(&size,chunk+4,sizeof(size));
		if(!memcmp(chunk,"data",4))return 0;
		if(fseek(f,(long)((size+1)&~1U),SEEK_CUR))return -1;
	}
}

int main(int argc,char**argv){
	const char*card="0",*path=NULL;
	int fd,i=1,c=0;
	FILE*f=stdin;
	char name[64];
	unsigned char buffer[4096];
	size_t bytes=0;
	while(i<argc){
		if(!strcmp(argv[i],"-D")&&i+1<argc){
			const char*d=argv[++i];
			if(!strncmp(d,"hw:",3))card=d+3;
			i++;
		}else if(!strcmp(argv[i],"--raw"))i++;
		else{
			path=argv[i++];
		}
	}
	if(path&&(f=fopen(path,"rb"))==NULL){
		fprintf(stderr,"aplay: %s: %s\n",path,strerror(errno));
		return 1;
	}
	(void)raw_offset(f);
	snprintf(name,sizeof(name),"/dev/snd/pcmC%sD0p",card);
	if((fd=open(name,O_WRONLY))<0){
		fprintf(stderr,"aplay: %s: %s\n",name,strerror(errno));
		return 1;
	}
	if(configure(fd)<0||ioctl(fd,SNDRV_PCM_IOCTL_PREPARE)<0||
	   ioctl(fd,SNDRV_PCM_IOCTL_START)<0){
		fprintf(stderr,"aplay: configure: %s\n",strerror(errno));
		return 1;
	}
	while((c=fread(buffer,1,sizeof(buffer),f))>0){
		size_t done=0;
		while(done<(size_t)c){
			ssize_t n=write(fd,buffer+done,(size_t)c-done);
			if(n<=0){
				fprintf(stderr,"aplay: write: %s\n",strerror(errno));
				return 1;
			}
			done+=(size_t)n;
			bytes+=(size_t)n;
		}
	}
	if(ioctl(fd,SNDRV_PCM_IOCTL_DRAIN)<0){
		fprintf(stderr,"aplay: drain: %s\n",strerror(errno));
		return 1;
	}
	close(fd);
	if(f!=stdin)fclose(f);
	printf("aplay: wrote %zu bytes\n",bytes);
	return 0;
}
