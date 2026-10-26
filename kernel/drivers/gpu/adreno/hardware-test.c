/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"platform.h"
#include<kernel/video/color.h>
#if !__has_include(<kernel/interaction/display/gfx2d.h>)
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/blit2d.h>

int adreno_hardware_blit2d(adreno_platform*gpu){
	blit2d_engine*engine=blit2d_engine_get("adreno-2d");
	uint8_t*src=malloc(4096U),*dest=malloc(4096U),*expected=malloc(4096U);
	screen output;
	area to={.s={1U,2U},.d={5U,5U}},from={.s={2U,3U},.d={6U,6U}};
	area dirty;
	color value={.alpha=0x78U,.red=0x12U,.green=0x34U,.blue=0x56U};
	int error=ENOMEM;
	if(!src||!dest||!expected)goto out;
	if(!engine||!engine->ops->fill||!engine->ops->copy){error=ENODEV;goto out;}
	if((error=screen_init(&output,dest,4096U,16U,16U,128U,FORMAT_RGBA8888)))goto out;
	if((error=screen_flush(&output)))goto out;
	memset(dest,0xa5,4096U);memcpy(expected,dest,4096U);
	for(unsigned i=0;i<4096U;i++)src[i]=(uint8_t)(i*37U+i/128U);
	for(unsigned y=2U;y<5U;y++)for(unsigned x=1U;x<5U;x++){
		uint8_t*p=expected+y*128U+x*4U;
		p[0]=value.red,p[1]=value.green,p[2]=value.blue,p[3]=value.alpha;
	}
	uint32_t before=gpu->exec.submitted;
	if((error=engine->ops->fill(engine,&output,&to,value)))goto out;
	if(memcmp(dest,expected,4096U)||gpu->exec.submitted!=before+1U){error=EIO;goto out;}
	if(!screen_get_dirty(&output,&dirty)||memcmp(&dirty,&to,sizeof(to))){error=EIO;goto out;}
	if((error=screen_flush(&output)))goto out;
	for(unsigned y=0;y<3U;y++)memcpy(expected+(2U+y)*128U+4U,src+(3U+y)*128U+8U,16U);
	if((error=engine->ops->copy(engine,&output,&to,src,128U,FORMAT_RGBA8888,&from)))goto out;
	if(memcmp(dest,expected,4096U)||gpu->exec.submitted!=before+2U){error=EIO;goto out;}
	if(!screen_get_dirty(&output,&dirty)||memcmp(&dirty,&to,sizeof(to))){error=EIO;goto out;}
	if((error=screen_flush(&output)))goto out;
	if(output.frame!=3U||output.dirty_valid){error=EIO;goto out;}
	dev_info(gpu->dev,"Adreno blit2d registry fill/copy passed");
out:
	free(src);free(dest);free(expected);
	return error;
}
#endif

int adreno_hardware_pixels(adreno_platform*gpu){
	adreno_mem source={0},dest={0};
	uint8_t*expected=NULL;
	int error=ENOMEM;
	bool safe=true;
	source.size=dest.size=4096U;
	source.cpu=dma_alloc_coherent(gpu->dev,source.size,&source.iova);
	dest.cpu=dma_alloc_coherent(gpu->dev,dest.size,&dest.iova);
	expected=malloc(dest.size);
	if(!source.cpu||!dest.cpu||!expected)goto out;
	for(unsigned mode=0;mode<7U;mode++){
		color_format sf=mode==5U?FORMAT_RGB565:FORMAT_RGBA8888;
		color_format df=mode==1U||mode==4U||mode==6U?FORMAT_RGB565:FORMAT_RGBA8888;
		adreno_2d_op op={.opcode=mode<2U?ADRENO_2D_FILL:mode==2U?ADRENO_2D_COPY:
			mode==3U?ADRENO_2D_SCALE:ADRENO_2D_CONVERT,
			.src={.iova=source.iova,.size=source.size,.width=16U,.height=16U,.stride=128U,
				.format=sf==FORMAT_RGB565?ADRENO_2D_RGB565:ADRENO_2D_RGBA8888},
			.dst={.iova=dest.iova,.size=dest.size,.width=16U,.height=16U,.stride=128U,
				.format=df==FORMAT_RGB565?ADRENO_2D_RGB565:ADRENO_2D_RGBA8888},
			.sx=2U,.sy=3U,.sw=4U,.sh=3U,.dx=1U,.dy=2U,.dw=4U,.dh=3U,.argb=0xffff00ffU};
		if(mode==3U)op.dw=8U,op.dh=6U;
		memset(dest.cpu,0xa5U,dest.size);
		memcpy(expected,dest.cpu,dest.size);
		memset(source.cpu,0,source.size);
		for(unsigned y=0;y<16U;y++)for(unsigned x=0;x<16U;x++){
			uint8_t rgba[]={x&1U?255U:0U,y&1U?255U:0U,(x^y)&1U?255U:0U,255U};
			uint8_t*p=(uint8_t*)source.cpu+y*128U+x*(sf==FORMAT_RGB565?2U:4U);
			if((error=color_convert(1U,1U,FORMAT_RGBA8888,rgba,sf,p,NULL)))goto out;
		}
		for(unsigned y=0;y<op.dh;y++)for(unsigned x=0;x<op.dw;x++){
			color_convertor_arg convert={.add_alpha=sf==FORMAT_RGB565,.alpha=255U};
			uint8_t solid[]={255U,0U,255U,255U};
			uint8_t*p=expected+(op.dy+y)*128U+(op.dx+x)*(df==FORMAT_RGB565?2U:4U);
			const void*s=mode<2U?(const void*)solid:(uint8_t*)source.cpu+
				(op.sy+y*op.sh/op.dh)*128U+(op.sx+x*op.sw/op.dw)*(sf==FORMAT_RGB565?2U:4U);
			if((error=color_convert(1U,1U,mode<2U?FORMAT_RGBA8888:sf,s,df,p,&convert)))goto out;
		}
		adreno_barrier();
		error=adreno_exec_blit_wait(&gpu->exec,&op,1000U);
		if(error){safe=!gpu->exec.power_on;goto out;}
		adreno_barrier();
		if(memcmp(dest.cpu,expected,dest.size)){
			dev_err(gpu->dev,"Adreno pixel comparison failed at case %u",mode);
			for(size_t i=0;i<dest.size;i++)if(((uint8_t*)dest.cpu)[i]!=expected[i]){
				dev_err(gpu->dev,"pixel byte %zu read %#x expected %#x",i,
					((uint8_t*)dest.cpu)[i],expected[i]);
				break;
			}
			error=EIO;goto out;
		}
		dev_info(gpu->dev,"Adreno pixel case %u passed",mode);
	}
	error=0;
out:
	if(error&&gpu->exec.power_on){
		(void)adreno_exec_abort(&gpu->exec);
		safe=!gpu->exec.power_on;
	}
	if(safe){
		int cleanup=0;
		if(dest.cpu)cleanup=dma_free_coherent_checked(gpu->dev,dest.size,dest.cpu,dest.iova);
		if(source.cpu){
			int r=dma_free_coherent_checked(gpu->dev,source.size,source.cpu,source.iova);
			if(!cleanup)cleanup=r;
		}
		if(!error)error=cleanup;
	}else dev_err(gpu->dev,"Adreno pixel buffers retained after failed DMA stop");
	free(expected);
	return error;
}
