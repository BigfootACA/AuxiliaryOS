/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm DPU scanout engine, adapted from Linux dpu1.
 */

#include"internal.h"

static bool (*dpu_dsc_test_add_overflow)(uint64_t, uint64_t, uint64_t *);
static bool (*dpu_dsc_test_mul_overflow)(uint64_t, uint64_t, uint64_t *);

void dpu_dsc_test_set_overflow_hooks(
	bool (*add_overflow)(uint64_t, uint64_t, uint64_t *),
	bool (*mul_overflow)(uint64_t, uint64_t, uint64_t *))
{
	dpu_dsc_test_add_overflow = add_overflow;
	dpu_dsc_test_mul_overflow = mul_overflow;
}

static bool dpu_dsc_add_overflow(uint64_t left, uint64_t right,
				 uint64_t *result)
{
	if (dpu_dsc_test_add_overflow &&
	    dpu_dsc_test_add_overflow(left, right, result))
		return true;
	return __builtin_add_overflow(left, right, result);
}

static bool dpu_dsc_mul_overflow(uint64_t left, uint64_t right,
				 uint64_t *result)
{
	if (dpu_dsc_test_mul_overflow &&
	    dpu_dsc_test_mul_overflow(left, right, result))
		return true;
	return __builtin_mul_overflow(left, right, result);
}

#define DSC_LEGACY_COMMON_MODE            0x000U
#define DSC_LEGACY_ENC                    0x004U
#define DSC_LEGACY_PICTURE                0x008U
#define DSC_LEGACY_SLICE                  0x00cU
#define DSC_LEGACY_CHUNK_SIZE             0x010U
#define DSC_LEGACY_DELAY                  0x014U
#define DSC_LEGACY_SCALE_INITIAL          0x018U
#define DSC_LEGACY_SCALE_DEC_INTERVAL     0x01cU
#define DSC_LEGACY_SCALE_INC_INTERVAL     0x020U
#define DSC_LEGACY_FIRST_LINE_BPG_OFFSET  0x024U
#define DSC_LEGACY_BPG_OFFSET             0x028U
#define DSC_LEGACY_DSC_OFFSET             0x02cU
#define DSC_LEGACY_FLATNESS               0x030U
#define DSC_LEGACY_RC_MODEL_SIZE          0x034U
#define DSC_LEGACY_RC                     0x038U
#define DSC_LEGACY_RC_BUF_THRESH          0x03cU
#define DSC_LEGACY_RANGE_MIN_QP           0x074U
#define DSC_LEGACY_RANGE_MAX_QP           0x0b0U
#define DSC_LEGACY_RANGE_BPG_OFFSET       0x0ecU

const char*const dpu_plane_names[QCOM_DPU_MAX_PIPES]={
	"qcom-dpu-dma0","qcom-dpu-dma1","qcom-dpu-dma2","qcom-dpu-dma3",
	"qcom-dpu-dma4","qcom-dpu-dma5","qcom-dpu-dma6","qcom-dpu-dma7",
};

const char*const dpu_crtc_names[QCOM_DPU_MAX_PIPES]={
	"qcom-dpu-crtc0","qcom-dpu-crtc1","qcom-dpu-crtc2","qcom-dpu-crtc3",
	"qcom-dpu-crtc4","qcom-dpu-crtc5","qcom-dpu-crtc6","qcom-dpu-crtc7",
};

uint32_t dpu_read(qcom_dpu*dpu,unsigned reg){
	return mmio_read32(dpu->base+reg);
}

void dpu_write(qcom_dpu*dpu,unsigned reg,uint32_t value){
	mmio_write32(dpu->base+reg,value);
}

void dpu_block_write(qcom_dpu*dpu,uint32_t base,unsigned reg,uint32_t value){
	dpu_write(dpu,base+reg,value);
}

uint32_t dpu_size(uint32_t width,uint32_t height){
	return (height<<16)|width;
}

unsigned dpu_dsc_id(qcom_dpu_pipe*pipe){
	unsigned index=(unsigned)(pipe-pipe->dpu->pipes);
	if(pipe->dpu->variant->core_major<5U)return index;
	return pipe->dpu->variant->lm_id[index];
}

static uint32_t dpu_dsc_legacy_base(qcom_dpu_pipe*pipe){
	return pipe->dpu->variant->dsc_base+dpu_dsc_id(pipe)*pipe->dpu->variant->dsc_stride;
}

static uint32_t dpu_dsc_bank(qcom_dpu_pipe*pipe){
	const qcom_dpu_variant*v=pipe->dpu->variant;
	return v->dsc_base+(dpu_dsc_id(pipe)/2U)*v->dsc_stride;
}

static uint32_t dpu_dsc_encoder(qcom_dpu_pipe*pipe){
	return dpu_dsc_bank(pipe)+(dpu_dsc_id(pipe)&1U?
		DSC_ENC_BASE_ODD:DSC_ENC_BASE_EVEN);
}

static uint32_t dpu_dsc_control(qcom_dpu_pipe*pipe){
	return dpu_dsc_bank(pipe)+(dpu_dsc_id(pipe)&1U?
		DSC_CTL_BASE_ODD:DSC_CTL_BASE_EVEN);
}

/* The ping-pong feeding a DSC 1.2 encoder, as Linux dsc_bind_pingpong_blk. */
static uint32_t dpu_dsc_input(qcom_dpu_pipe*pipe){
	return pipe->dpu->variant->lm_id[(unsigned)(pipe-pipe->dpu->pipes)]&7U;
}

static bool dpu_dsc_has_encoder(qcom_dpu_pipe*pipe){
	const qcom_dpu_variant*v=pipe->dpu->variant;
	return v->core_major>=5U&&dpu_dsc_id(pipe)<v->dsc_count;
}

uint32_t dpu_dsc_route_state(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	const qcom_dpu_variant*v=dpu->variant;
	if(v->pingpong_dsc)
		return dpu_read(dpu,v->pingpong[(unsigned)(pipe-dpu->pipes)]+PP_DSC_MODE);
	if(!dpu_dsc_has_encoder(pipe))return 0;
	return dpu_read(dpu,dpu_dsc_control(pipe)+DSC_CFG)&BIT(0);
}

/*
 * Whether DSC feeds this pipe: PP_DSC_MODE where the ping-pong has it, else
 * the DSC 1.2 encoder's own enable and input mux (Linux dpu_hw_dsc_1_2).
 */
static bool dpu_dsc_route_firmware_valid(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	const qcom_dpu_variant*v=dpu->variant;
	uint32_t control;
	if(v->pingpong_dsc)
		return dpu_firmware_value_valid(pipe,"PP DSC mode",
			v->pingpong[(unsigned)(pipe-dpu->pipes)]+PP_DSC_MODE,
			1,pipe->dsc_configured?1:0);
	if(!dpu_dsc_has_encoder(pipe))return !pipe->dsc_configured;
	control=dpu_dsc_control(pipe);
	if(!dpu_firmware_value_valid(pipe,"DSC enable",control+DSC_CFG,BIT(0),
		pipe->dsc_configured?BIT(0):0))
		return false;
	return !pipe->dsc_configured||
		dpu_firmware_value_valid(pipe,"DSC input",control+DSC_CTL,0xfU,dpu_dsc_input(pipe));
}

bool dpu_dsc_firmware_valid(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	const display_dsc_config*c=&pipe->dsc;
	uint32_t base,format,config,config_mask=BIT(0)|BIT(12)|BIT(13)|BIT(17),
		mode=pipe->dsc_video?DSC_MODE_VIDEO:0;
	if(!dpu_dsc_route_firmware_valid(pipe))
		return false;
	if(!pipe->dsc_configured)return true;
	if(pipe->split_peer||pipe->split_owner)mode|=DSC_MODE_SPLIT_PANEL;
	if(pipe->single_intf_split)mode|=DSC_MODE_MULTIPLEX;
	if(dpu->variant->core_major<5U){
		base=dpu_dsc_legacy_base(pipe);
		format=((uint32_t)c->bits_per_pixel<<8)|((uint32_t)c->block_pred_enable<<7)|
			((uint32_t)c->line_buf_depth<<3)|((uint32_t)c->simple_422<<2)|
			((uint32_t)c->convert_rgb<<1)|(c->bits_per_component==10U);
		return dpu_firmware_value_valid(pipe,"DSC common mode",base+DSC_LEGACY_COMMON_MODE,7,mode)&&
			dpu_firmware_value_valid(pipe,"DSC format",base+DSC_LEGACY_ENC,0x3ffff,format)&&
			dpu_firmware_value_valid(pipe,"DSC picture",base+DSC_LEGACY_PICTURE,UINT32_MAX,((uint32_t)c->pic_width<<16)|c->pic_height)&&
			dpu_firmware_value_valid(pipe,"DSC slice",base+DSC_LEGACY_SLICE,UINT32_MAX,((uint32_t)c->slice_width<<16)|c->slice_height)&&
			dpu_firmware_value_valid(pipe,"DSC chunk",base+DSC_LEGACY_CHUNK_SIZE,UINT32_MAX,(uint32_t)c->slice_chunk_size<<16);
	}
	base=dpu_dsc_encoder(pipe);
	format=((uint32_t)c->dsc_version_minor&0xfU)<<28;
	if(c->dsc_version_minor==2U){
		if(c->native_422)format|=BIT(22);
		if(c->native_420)format|=BIT(21);
	}
	format|=(uint32_t)c->bits_per_pixel*(c->native_422||c->native_420?2U:1U)<<10;
	if(c->block_pred_enable)format|=BIT(20);
	if(c->convert_rgb)format|=BIT(4);
	format|=((uint32_t)c->line_buf_depth&0xfU)<<6;
	format|=c->bits_per_component&0xfU;
	config=BIT(0);
	if(dpu->variant->core_major<9U&&!pipe->dsc_video)config|=BIT(17);
	if(mode&DSC_MODE_SPLIT_PANEL)config|=BIT(12);
	if(mode&DSC_MODE_MULTIPLEX)config|=BIT(13);
	/*
	 * Mainline dpu_hw_dsc_1_2.c sets command-mode DSC_CFG bit 17. Accept
	 * either command-mode value on DPU v7 and newer.
	 */
	if(dpu->variant->core_major>=7U&&!pipe->dsc_video)config_mask&=~BIT(17);
	return dpu_firmware_value_valid(pipe,"DSC format",base+DSC_MAIN_CONF,UINT32_MAX,format)&&
		dpu_firmware_value_valid(pipe,"DSC control",dpu_dsc_control(pipe)+DSC_CFG,config_mask,config)&&
		dpu_firmware_value_valid(pipe,"DSC picture",base+DSC_PICTURE_SIZE,UINT32_MAX,((uint32_t)c->pic_height<<16)|c->pic_width)&&
		dpu_firmware_value_valid(pipe,"DSC slice",base+DSC_SLICE_SIZE,UINT32_MAX,((uint32_t)c->slice_height<<16)|c->slice_width)&&
		dpu_firmware_value_valid(pipe,"DSC chunk",base+DSC_MISC_SIZE,UINT32_MAX,c->slice_chunk_size)&&
		/* v9+ also requires the encoder video bit to match the mode */
		(dpu->variant->core_major<9U||
			dpu_firmware_value_valid(pipe,"DSC video",base+DSC_ENC_DF_CTRL,BIT(9),pipe->dsc_video?BIT(9):0));
}

static uint32_t dpu_dsc_pack_ranges(const display_dsc_config*c,unsigned first,unsigned member){
	uint32_t value=0;
	unsigned width=member==2U?6U:5U;
	for(unsigned i=0;i<5U;i++){
		const display_dsc_rc_range*r=&c->rc_range_params[first+i];
		uint32_t field=member==0U?r->range_min_qp:
			member==1U?r->range_max_qp:r->range_bpg_offset;
		value|=(field&((1U<<width)-1U))<<(i*width);
	}
	return value;
}

unsigned dpu_dsc_initial_lines(const qcom_dpu_pipe*pipe,const display_dsc_config*c){
	const struct dpu_dsc_latency*latency;
	unsigned int input_width;
	uint64_t active,mux,max_mux,max_se,input,output,obuf,bpp,base,chunk,extra,width;
	uint64_t output_bits;
	uint64_t value;
	bool split,multiplex;
	if (!pipe || !pipe->dpu || !c || !c->slice_width)
		return UINT_MAX;
	input_width=c->pic_width;
	if(pipe->split_peer||pipe->split_owner)input_width/=2U;
	latency = &pipe->dpu->variant->dsc_latency;
	if (!latency->output_width && !latency->max_bpc) {
		unsigned int ssm = c->bits_per_component < 10U ? 84U : 92U;
		unsigned int soft_slices = c->slice_count;
		uint64_t pixels;

		if (dpu_dsc_mul_overflow((uint64_t)ssm, 3U, &value))
			return UINT_MAX;
		if (dpu_dsc_add_overflow(value, c->initial_xmit_delay,
					 &pixels) ||
		    dpu_dsc_add_overflow(pixels, 47U, &pixels))
			return UINT_MAX;
		if (input_width && c->slice_width &&
		    input_width%c->slice_width == 0)
			soft_slices = input_width/c->slice_width;
		if (soft_slices > 1U) {
			if (dpu_dsc_add_overflow(pixels, value, &pixels))
				return UINT_MAX;
		}
		if (dpu_dsc_add_overflow(pixels, c->slice_width-1U,
					 &value))
			return UINT_MAX;
		value /= c->slice_width;
		return value > UINT_MAX ? UINT_MAX : (unsigned int)value;
	}
	split=pipe->split_peer||pipe->split_owner;
	multiplex=pipe->single_intf_split;
	active = c->slice_count/(multiplex ? 2U : 1U);
	width = c->slice_width/(c->native_422 ? 2U : 1U);
	if (!active || !width)
		return UINT_MAX;
	max_mux = latency->max_bpc >= 12U ? 64U : 48U;
	if (dpu_dsc_add_overflow((uint64_t)latency->max_bpc, 1U,
				 &value) ||
	    dpu_dsc_mul_overflow(value, 4U, &max_se))
		return UINT_MAX;
	mux = c->bits_per_component >= 12U ? 64U : 48U;
	if (dpu_dsc_add_overflow(max_se, max_mux, &value) ||
	    dpu_dsc_add_overflow(value, 1U, &value) ||
	    dpu_dsc_mul_overflow(value, 3U, &value) ||
	    dpu_dsc_mul_overflow(value, active, &value) ||
	    dpu_dsc_add_overflow(value, latency->pipeline, &input))
		return UINT_MAX;
	output = latency->output_width;
	if (dpu_dsc_mul_overflow(max_mux,
				 (uint64_t)(c->native_420 ||
					    c->native_422 ? 2U : 1U),
				 &value))
		return UINT_MAX;
	if (output < value && dpu_dsc_mul_overflow(output, 2U, &output))
		return UINT_MAX;
	if (dpu_dsc_mul_overflow((uint64_t)c->bits_per_pixel,
				 (uint64_t)(c->native_422 ? 2U : 1U), &bpp))
		return UINT_MAX;
	if (dpu_dsc_mul_overflow(output, 16U, &output_bits))
		return UINT_MAX;
	if (!bpp || !output_bits || bpp >= output_bits)
		return UINT_MAX;
	if (dpu_dsc_mul_overflow(output, 9U, &value) ||
	    dpu_dsc_add_overflow(value, mux, &value) ||
	    dpu_dsc_mul_overflow(value, 16U, &value) ||
	    dpu_dsc_add_overflow(value, bpp-1U, &value) ||
	    dpu_dsc_add_overflow(value/bpp, 1U, &obuf))
		return UINT_MAX;
	if (dpu_dsc_add_overflow((uint64_t)c->initial_xmit_delay, input,
				 &value) ||
	    dpu_dsc_add_overflow(value, obuf, &base))
		return UINT_MAX;
	if (dpu_dsc_mul_overflow((uint64_t)c->slice_chunk_size, 8U,
				 &chunk))
		return UINT_MAX;
	if ((split && multiplex) || active > 1U)
		extra = chunk;
	else {
		if (dpu_dsc_mul_overflow(output_bits-bpp, chunk, &value))
			return UINT_MAX;
		extra = value/output_bits;
	}
	if (dpu_dsc_mul_overflow(extra, 16U, &value) ||
	    dpu_dsc_add_overflow(value, bpp-1U, &value))
		return UINT_MAX;
	extra = value/bpp;
	if (dpu_dsc_add_overflow(base, extra, &value) ||
	    dpu_dsc_add_overflow(value, width-1U, &value))
		return UINT_MAX;
	value /= width;
	return value > UINT_MAX ? UINT_MAX : (unsigned int)value;
}

static void dpu_dsc_enable_legacy(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	const qcom_dpu_variant*v=dpu->variant;
	const display_dsc_config*c=&pipe->dsc;
	unsigned index=(unsigned)(pipe-dpu->pipes);
	uint32_t base=dpu_dsc_legacy_base(pipe);
	uint32_t pp=v->pingpong[index];
	uint32_t mode=pipe->dsc_video?DSC_MODE_VIDEO:0;
	uint32_t initial_lines=dpu_dsc_initial_lines(pipe,c);
	uint32_t last_group=3U-(c->slice_width%3U);
	uint32_t value;
	if(pipe->split_peer||pipe->split_owner)mode|=DSC_MODE_SPLIT_PANEL;
	if(pipe->single_intf_split)mode|=DSC_MODE_MULTIPLEX;
	dpu_block_write(dpu,base,DSC_LEGACY_COMMON_MODE,mode);
	if(!pipe->dsc_video)initial_lines++;
	value=(initial_lines<<20)|((last_group-1U)<<18)|((uint32_t)c->bits_per_pixel<<8);
	value|=((uint32_t)c->block_pred_enable<<7)|((uint32_t)c->line_buf_depth<<3);
	value|=((uint32_t)c->simple_422<<2)|((uint32_t)c->convert_rgb<<1)|(c->bits_per_component==10U);
	dpu_block_write(dpu,base,DSC_LEGACY_ENC,value);
	dpu_block_write(dpu,base,DSC_LEGACY_PICTURE,((uint32_t)c->pic_width<<16)|c->pic_height);
	dpu_block_write(dpu,base,DSC_LEGACY_SLICE,((uint32_t)c->slice_width<<16)|c->slice_height);
	dpu_block_write(dpu,base,DSC_LEGACY_CHUNK_SIZE,(uint32_t)c->slice_chunk_size<<16);
	dpu_block_write(dpu,base,DSC_LEGACY_DELAY,((uint32_t)c->initial_dec_delay<<16)|c->initial_xmit_delay);
	dpu_block_write(dpu,base,DSC_LEGACY_SCALE_INITIAL,c->initial_scale_value);
	dpu_block_write(dpu,base,DSC_LEGACY_SCALE_DEC_INTERVAL,c->scale_decrement_interval);
	dpu_block_write(dpu,base,DSC_LEGACY_SCALE_INC_INTERVAL,c->scale_increment_interval);
	dpu_block_write(dpu,base,DSC_LEGACY_FIRST_LINE_BPG_OFFSET,c->first_line_bpg_offset);
	dpu_block_write(dpu,base,DSC_LEGACY_BPG_OFFSET,((uint32_t)c->nfl_bpg_offset<<16)|c->slice_bpg_offset);
	dpu_block_write(dpu,base,DSC_LEGACY_DSC_OFFSET,((uint32_t)c->initial_offset<<16)|c->final_offset);
	value=((2U<<(c->bits_per_component-8U))<<10)|((uint32_t)c->flatness_max_qp<<5)|c->flatness_min_qp;
	dpu_block_write(dpu,base,DSC_LEGACY_FLATNESS,value);
	dpu_block_write(dpu,base,DSC_LEGACY_RC_MODEL_SIZE,c->rc_model_size);
	value=((uint32_t)c->rc_tgt_offset_low<<18)|((uint32_t)c->rc_tgt_offset_high<<14);
	value|=((uint32_t)c->rc_quant_incr_limit1<<9)|((uint32_t)c->rc_quant_incr_limit0<<4)|c->rc_edge_factor;
	dpu_block_write(dpu,base,DSC_LEGACY_RC,value);
	for(unsigned i=0;i<DISPLAY_DSC_NUM_BUF_RANGES-1U;i++)
		dpu_block_write(dpu,base,DSC_LEGACY_RC_BUF_THRESH+i*4U,c->rc_buf_thresh[i]);
	for(unsigned i=0;i<DISPLAY_DSC_NUM_BUF_RANGES;i++){
		dpu_block_write(dpu,base,DSC_LEGACY_RANGE_MIN_QP+i*4U,c->rc_range_params[i].range_min_qp);
		dpu_block_write(dpu,base,DSC_LEGACY_RANGE_MAX_QP+i*4U,c->rc_range_params[i].range_max_qp);
		dpu_block_write(dpu,base,DSC_LEGACY_RANGE_BPG_OFFSET+i*4U,c->rc_range_params[i].range_bpg_offset);
	}
	if(v->pingpong_dsc){
		dpu_block_write(dpu,pp,PP_DCE_DATA_OUT_SWAP,dpu_read(dpu,pp+PP_DCE_DATA_OUT_SWAP)|BIT(18));
		dpu_block_write(dpu,pp,PP_DSC_MODE,1);
	}
	pipe->dsc_hw_on=true;
}

static void dpu_dsc_program_thresholds(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	const display_dsc_config*c=&pipe->dsc;
	uint32_t enc=dpu_dsc_encoder(pipe),value;
	for(unsigned group=0;group<4U;group++){
		value=0;
		for(unsigned i=0;i<4U;i++){
			unsigned index=group*4U+i;
			if(index<DISPLAY_DSC_NUM_BUF_RANGES-1U)
				value|=(uint32_t)c->rc_buf_thresh[index]<<(i*8U);
		}
		dpu_block_write(dpu,enc,DSC_RC_BUF_THRESH_0+group*4U,value);
	}
	for(unsigned group=0;group<3U;group++){
		unsigned first=group*5U;
		dpu_block_write(dpu,enc,DSC_RC_MIN_QP_0+group*4U,dpu_dsc_pack_ranges(c,first,0));
		dpu_block_write(dpu,enc,DSC_RC_MAX_QP_0+group*4U,dpu_dsc_pack_ranges(c,first,1));
		dpu_block_write(dpu,enc,DSC_RC_RANGE_BPG_OFFSETS_0+group*4U,dpu_dsc_pack_ranges(c,first,2));
	}
}

void dpu_dsc_enable(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	const display_dsc_config*c=&pipe->dsc;
	const qcom_dpu_variant*v=dpu->variant;
	unsigned index=(unsigned)(pipe-dpu->pipes),id=dpu_dsc_id(pipe);
	unsigned ctl_index=dpu_pipe_ctl_index(pipe);
	unsigned int active_slices = c->slice_count, initial_lines;
	uint32_t bpp = c->bits_per_pixel;
	uint32_t bank=dpu_dsc_bank(pipe),enc=dpu_dsc_encoder(pipe);
	uint32_t control=dpu_dsc_control(pipe),pp=v->pingpong[index];
	uint32_t mode=pipe->dsc_video?DSC_MODE_VIDEO:0,data,maximum;
	if(dpu->variant->core_major<5U){
		dpu_dsc_enable_legacy(pipe);
		return;
	}
	if(pipe->split_peer||pipe->split_owner)mode|=DSC_MODE_SPLIT_PANEL;
	if (pipe->single_intf_split) {
		mode |= DSC_MODE_MULTIPLEX;
		active_slices /= 2;
	}
	initial_lines=dpu_dsc_initial_lines(pipe,c);
	maximum = 2400U / active_slices;
	if (v->dsc_native_42x)
		maximum /= 2;
	maximum--;
	data=(mode&DSC_MODE_SPLIT_PANEL?BIT(0):0)|
		(mode&DSC_MODE_MULTIPLEX?BIT(1):0)|
		((active_slices&3U)<<7);
	dpu_block_write(dpu,bank,DSC_CMN_MAIN_CNF,data);
	data=(initial_lines&0xffU)|(pipe->dsc_video?BIT(9):0)|
		(maximum<<18);
	/*
	 * As downstream sde_hw_dsc_config (SDE v10+ feature): a >8 bpc input
	 * sets ENC_DF_CTRL bit 12, the encoder side of the DSI RGB101010
	 * interface format.  Mainline only knows 8 bpc DSC panels here.
	 */
	if(v->core_major>=10U&&c->bits_per_component>8U)data|=BIT(12);
	dpu_block_write(dpu,enc,DSC_ENC_DF_CTRL,data);
	data=((uint32_t)c->dsc_version_minor&0xfU)<<28;
	if(c->dsc_version_minor==2U){
		if(c->native_422)data|=BIT(22);
		if(c->native_420)data|=BIT(21);
	}
	if (c->native_422 || c->native_420)
		bpp *= 2;
	data |= bpp << 10;
	if(c->block_pred_enable)data|=BIT(20);
	if(c->convert_rgb)data|=BIT(4);
	data|=((uint32_t)c->line_buf_depth&0xfU)<<6;
	data|=(uint32_t)c->bits_per_component&0xfU;
	dpu_block_write(dpu,enc,DSC_MAIN_CONF,data);
	dpu_block_write(dpu,enc,DSC_PICTURE_SIZE,((uint32_t)c->pic_height<<16)|c->pic_width);
	dpu_block_write(dpu,enc,DSC_SLICE_SIZE,((uint32_t)c->slice_height<<16)|c->slice_width);
	dpu_block_write(dpu,enc,DSC_MISC_SIZE,c->slice_chunk_size);
	dpu_block_write(dpu,enc,DSC_HRD_DELAYS,((uint32_t)c->initial_dec_delay<<16)|c->initial_xmit_delay);
	dpu_block_write(dpu,enc,DSC_RC_SCALE,c->initial_scale_value&0x3fU);
	data=((uint32_t)(c->scale_decrement_interval&0x7ffU)<<16)|c->scale_increment_interval;
	dpu_block_write(dpu,enc,DSC_RC_SCALE_INC_DEC,data);
	data=((uint32_t)(c->second_line_bpg_offset&0x1fU)<<5)|(c->first_line_bpg_offset&0x1fU);
	dpu_block_write(dpu,enc,DSC_RC_OFFSETS_1,data);
	dpu_block_write(dpu,enc,DSC_RC_OFFSETS_2,((uint32_t)c->slice_bpg_offset<<16)|c->nfl_bpg_offset);
	dpu_block_write(dpu,enc,DSC_RC_OFFSETS_3,((uint32_t)c->final_offset<<16)|c->initial_offset);
	dpu_block_write(dpu,enc,DSC_RC_OFFSETS_4,((uint32_t)c->second_line_offset_adj<<16)|c->nsl_bpg_offset);
	data=((2U<<(c->bits_per_component-8U))<<10)|((uint32_t)(c->flatness_max_qp&0x1fU)<<5)|(c->flatness_min_qp&0x1fU);
	dpu_block_write(dpu,enc,DSC_FLATNESS_QP,data);
	dpu_block_write(dpu,enc,DSC_RC_MODEL_SIZE,c->rc_model_size);
	data=((uint32_t)(c->rc_tgt_offset_low&0xfU)<<24)|((uint32_t)(c->rc_tgt_offset_high&0xfU)<<20);
	data|=((uint32_t)(c->rc_quant_incr_limit1&0x1fU)<<13)|((uint32_t)(c->rc_quant_incr_limit0&0x1fU)<<8);
	data|=c->rc_edge_factor&0xfU;
	dpu_block_write(dpu,enc,DSC_RC_CONFIG,data);
	dpu_dsc_program_thresholds(pipe);
	data=BIT(0);
	if(c->native_422)data|=BIT(8);
	else if(c->native_420)data|=BIT(9);
	if(!c->convert_rgb)data|=BIT(10);
	if(c->bits_per_component==8U)data|=BIT(11);
	if(mode&DSC_MODE_SPLIT_PANEL)data|=BIT(12);
	if(mode&DSC_MODE_MULTIPLEX)data|=BIT(13);
	/*
	 * Mainline dpu_hw_dsc_1_2.c sets command-mode DSC_CFG bit 17; keep that
	 * for v9. v10+ keeps downstream's bit 17 clear and programs the 4HS
	 * merge pair instead (both 0 without 4 hard slices).
	 */
	if(v->core_major<=9U&&!pipe->dsc_video)data|=BIT(17);
	dpu_block_write(dpu,control,DSC_CFG,data);
	if(v->core_major>=10U){
		dpu_block_write(dpu,control,DSC_4HS_MERGE_CFG,0);
		dpu_block_write(dpu,control,DSC_4HS_MERGE_EN,0);
	}
	dpu_block_write(dpu,control,DSC_CTL,dpu_dsc_input(pipe));
	if(v->pingpong_dsc){
		dpu_block_write(dpu,pp,PP_DCE_DATA_OUT_SWAP,dpu_read(dpu,pp+PP_DCE_DATA_OUT_SWAP)|BIT(18));
		dpu_block_write(dpu,pp,PP_DSC_MODE,1);
	}
	dpu_block_write(dpu,v->ctl[ctl_index],CTL_DSC_ACTIVE,dpu_read(dpu,v->ctl[ctl_index]+CTL_DSC_ACTIVE)|BIT(id));
	pipe->dsc_hw_on=true;
}

void dpu_dsc_disable(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	const qcom_dpu_variant*v=dpu->variant;
	unsigned index=(unsigned)(pipe-dpu->pipes),id=dpu_dsc_id(pipe);
	unsigned ctl_index=dpu_pipe_ctl_index(pipe);
	uint32_t enc=dpu_dsc_encoder(pipe),control=dpu_dsc_control(pipe);
	if(!pipe->dsc_hw_on)return;
	if(v->pingpong_dsc){
		uint32_t pp=v->pingpong[index];
		dpu_block_write(dpu,pp,PP_DCE_DATA_OUT_SWAP,dpu_read(dpu,pp+PP_DCE_DATA_OUT_SWAP)&~BIT(18));
		dpu_block_write(dpu,pp,PP_DSC_MODE,0);
	}
	if(dpu->variant->core_major<5U){
		dpu_block_write(dpu,dpu_dsc_legacy_base(pipe),DSC_LEGACY_COMMON_MODE,0);
		pipe->dsc_hw_on=false;
		return;
	}
	dpu_block_write(dpu,control,DSC_CFG,0);
	dpu_block_write(dpu,enc,DSC_ENC_DF_CTRL,0);
	dpu_block_write(dpu,enc,DSC_MAIN_CONF,0);
	dpu_block_write(dpu,control,DSC_CTL,0xfU);
	dpu_block_write(dpu,v->ctl[ctl_index],CTL_DSC_ACTIVE,dpu_read(dpu,v->ctl[ctl_index]+CTL_DSC_ACTIVE)&~BIT(id));
	dpu_block_write(dpu,v->ctl[ctl_index],CTL_DSC_FLUSH,BIT(id));
	dpu_block_write(dpu,v->ctl[ctl_index],CTL_FLUSH,CTL_FLUSH_DSC_GROUP|CTL_FLUSH_MASK_CTL);
	pipe->dsc_hw_on=false;
}

unsigned dpu_ctl_layer_offset(unsigned lm_id){
	return lm_id==5?0x024U:lm_id*4U;
}

static uint32_t dpu_lm_v12_source(unsigned sspp){
	if(sspp>=DPU_SSPP_DMA0&&sspp<=DPU_SSPP_DMA3)
		return sspp-DPU_SSPP_DMA0;
	if(sspp>=DPU_SSPP_VIG0&&sspp<=DPU_SSPP_VIG3)
		return BIT(6)|(sspp-DPU_SSPP_VIG0);
	return LM_SRC_SEL_RESET_V12&0xffU;
}

/*
 * Each mixer blends only its own pipe, as the legacy CTL_LAYER route does. Both
 * pipes in one stage would be a source split, which needs the right mixer flag
 * (LM_OP_MODE bit 31) and pair-wide SSPP_OUT_XY; with both pipes at x=0 the
 * mixers underran on every frame.
 */
static uint32_t dpu_lm_v12_source_select(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	unsigned index=(unsigned)(pipe-dpu->pipes);
	return dpu_lm_v12_source(dpu->variant->sspp_id[index])|(LM_SRC_SEL_RESET_V12<<8);
}

void dpu_lm_v12_route(qcom_dpu_pipe*pipe,bool enable){
	qcom_dpu*dpu=pipe->dpu;
	const qcom_dpu_variant*v=dpu->variant;
	unsigned index=(unsigned)(pipe-dpu->pipes);
	uint32_t lm=v->lm[index];
	dpu_block_write(dpu,lm,LM_BG_SRC_SEL_V12,LM_SRC_SEL_RESET_V12);
	for(unsigned stage=0;stage<LM_BLEND_STAGE_COUNT_V12;stage++)
		dpu_block_write(dpu,lm,LM_BLEND0_BASE_V12+stage*LM_BLEND0_STRIDE_V12+LM_BLEND_FG_SRC_SEL_V12,LM_SRC_SEL_RESET_V12);
	if(!enable)return;
	dpu_block_write(dpu,lm,LM_BLEND0_BASE_V12+LM_BLEND_FG_SRC_SEL_V12,dpu_lm_v12_source_select(pipe));
	dpu_block_write(dpu,lm,LM_BLEND0_BASE_V12+LM_BLEND_CONST_ALPHA_V12,0x03ff0000U);
	dpu_block_write(dpu,lm,LM_BLEND0_BASE_V12+LM_BLEND_OP,BIT(30)|0x100U);
}

uint32_t dpu_sspp_flush_bit(unsigned id){
	switch(id){
		case DPU_SSPP_VIG0:return BIT(0);
		case DPU_SSPP_VIG1:return BIT(1);
		case DPU_SSPP_VIG2:return BIT(2);
		case DPU_SSPP_VIG3:return BIT(18);
		case DPU_SSPP_DMA0:return BIT(11);
		case DPU_SSPP_DMA1:return BIT(12);
		case DPU_SSPP_DMA2:return BIT(24);
		case DPU_SSPP_DMA3:return BIT(25);
		case DPU_SSPP_DMA4:return BIT(13);
		case DPU_SSPP_DMA5:return BIT(14);
		default:return 0;
	}
}
