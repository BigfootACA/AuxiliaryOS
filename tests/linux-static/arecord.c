/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal raw PCM recorder over the Linux ALSA ioctl ABI. */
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

int main(int argc,char**argv){
	const char*card="1",*path=NULL;
	int fd,i=1;
	FILE*f=stdout;
	char name[64];
	unsigned char buffer[4096];
	unsigned duration=2000;
	size_t total=0;
	while(i<argc){
		if(!strcmp(argv[i],"-D")&&i+1<argc){
			const char*d=argv[++i];
			if(!strncmp(d,"hw:",3))card=d+3;
			i++;
		}else if(!strcmp(argv[i],"-d")&&i+1<argc)duration=
			(unsigned)strtoul(argv[++i],NULL,10);
		else if(!strcmp(argv[i],"--raw"))i++;
		else path=argv[i++];
	}
	if(path&&(f=fopen(path,"wb"))==NULL){
		fprintf(stderr,"arecord: %s: %s\n",path,strerror(errno));
		return 1;
	}
	snprintf(name,sizeof(name),"/dev/snd/pcmC%sD0c",card);
	if((fd=open(name,O_RDONLY))<0){
		fprintf(stderr,"arecord: %s: %s\n",name,strerror(errno));
		return 1;
	}
	if(configure(fd)<0||ioctl(fd,SNDRV_PCM_IOCTL_PREPARE)<0||
	   ioctl(fd,SNDRV_PCM_IOCTL_START)<0){
		fprintf(stderr,"arecord: configure: %s\n",strerror(errno));
		return 1;
	}
	{
		size_t need=(size_t)((uint64_t)duration*RATE/1000U)*CHANNELS*2U;
		while(total<need){
			size_t want=sizeof(buffer)<need-total?
				sizeof(buffer):need-total;
			ssize_t n=read(fd,buffer,want);
			if(n<=0){
				fprintf(stderr,"arecord: read: %s\n",
					strerror(errno));
				return 1;
			}
			if(fwrite(buffer,1,(size_t)n,f)!=(size_t)n)return 1;
			total+=(size_t)n;
		}
	}
	ioctl(fd,SNDRV_PCM_IOCTL_DROP);
	close(fd);
	if(f!=stdout)fclose(f);
	printf("arecord: read %zu bytes\n",total);
	return 0;
}
