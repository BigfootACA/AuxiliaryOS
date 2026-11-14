/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm DPU binding and platform-driver lifecycle. */

#define TAG "qcom-dpu"
#include"internal.h"
#include"fetch.h"
#include<kernel/core/of.h>
#include"catalog/catalog.h"
#include<stdlib.h>
#include<kernel/core/cmdline.h>
#include <kernel/soc/iommu.h>

static uint32_t requested_layers;
uint32_t dpu_commit_timing;
REGISTER_CMDLINE(qcom_dpu_timing){
	.key="qcom_dpu_timing=",.type=cmd_cb_unsigned,
	.target.uint32=&dpu_commit_timing,.val_len=sizeof(dpu_commit_timing),
	.max.uint32=1,
};

REGISTER_CMDLINE(qcom_dpu_max_layers){
	.key="qcom_dpu_max_layers=",.type=cmd_cb_unsigned,
	.target.uint32=&requested_layers,.val_len=sizeof(requested_layers),
	.min.uint32=1,.max.uint32=DPU_MAX_SOURCES,
};

struct dpu_dma_context {
	qcom_dpu *owner;
};

static int dpu_context_probe(device *dev)
{
	if (!iommu_device_is_attached(dev))
		return ENODEV;
	return dma_set_mask_and_coherent(dev, UINT32_MAX);
}

/* The attach replaces the context's tables: not while a firmware scanout reads through them. */
static int dpu_context_probe_check(device *dev)
{
	return qcom_mdss_display_context_state(dev);
}

static int dpu_context_remove(device *dev)
{
	struct dpu_dma_context *context = dev->data;

	return context->owner ? EBUSY : 0;
}

static const of_match dpu_context_match[] = {
	OF_MATCH("qcom,smmu_sde_unsec", NULL),
	{},
};

static driver dpu_context_driver = {
	.id = "qcom-display-iommu", .name = "Qualcomm display DMA context",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct dpu_dma_context),
	.of = (of_match *)dpu_context_match,
	.probe_check = dpu_context_probe_check,
	.probe = dpu_context_probe, .remove = dpu_context_remove,
};

REGISTER_DRIVER(dpu_context_driver);

static int dpu_context_owner(qcom_dpu *dpu, device *mdss, device **owner)
{
	fdt tree;
	device *dev;
	struct dpu_dma_context *context;
	uintn_t flags;
	int node, selected = -1, r;

	if (!mdss || !of_is_compatible(&mdss->of, "qcom,sde-kms"))
		return 0;
	tree = of_node_get_fdt(&mdss->of);
	if (!tree)
		return 0;
	for (node = of_node_offset_by_compatible(tree, -1, "qcom,smmu_sde_unsec"); node >= 0;
	     node = of_node_offset_by_compatible(tree, node, "qcom,smmu_sde_unsec")) {
		if (!fdt_is_enabled(tree, node))
			continue;
		if (selected >= 0)
			return EINVAL;
		selected = node;
	}
	if (selected < 0)
		return 0;
	dev = device_find_by_node(tree, selected);
	if (!dev || dev->driver != &dpu_context_driver)
		return EPROBE_DEFER;
	r = driver_call_probe(dev);
	if (r == EALREADY)
		r = 0;
	if (r)
		return r;
	flags = spinlock_lock_irqsave(&dev->lock);
	context = dev->data;
	if (dev->status != DEVICE_STARTED || dev->unregistering ||
	    (context->owner && context->owner != dpu))
		r = EBUSY;
	else {
		context->owner = dpu;
		*owner = dev;
	}
	spinlock_unlock_irqrestore(&dev->lock, flags);
	return r;
}

int dpu_unconfigure_dma(qcom_dpu *dpu)
{
	device *owner;

	if (!dpu)
		return EINVAL;
	if (dpu->dma_handoff_registered)
		return EBUSY;
	for (unsigned int i = 0; i < ARRAY_SIZE(dpu->pipes); i++)
		if (dpu->pipes[i].mode_on || dpu->pipes[i].frame_pending ||
		    dpu->pipes[i].staged_valid || dpu->pipes[i].scanout_cleanup_pending ||
		    dpu_scanout_present(&dpu->pipes[i]))
			return EBUSY;
	owner = dpu->dma_dev;
	if (owner && owner->driver == &dpu_context_driver) {
		struct dpu_dma_context *context = owner->data;
		uintn_t flags = spinlock_lock_irqsave(&owner->lock);

		if (context->owner == dpu)
			context->owner = NULL;
		spinlock_unlock_irqrestore(&owner->lock, flags);
	}
	dpu->dma_dev = NULL;
	return 0;
}

int dpu_configure_dma(qcom_dpu *dpu, device *mdss_dev)
{
	device *owner;
	int r;

	if (!dpu || !dpu->dev)
		return EINVAL;
	if (dpu->dma_dev && (r = dpu_unconfigure_dma(dpu)))
		return r;
	owner = dpu->dev;
	if (!iommu_device_is_attached(owner) && iommu_device_is_attached(mdss_dev))
		owner = mdss_dev;
	if (!iommu_device_is_attached(owner)) {
		r = dpu_context_owner(dpu, mdss_dev, &owner);
		if (r)
			return r;
	}
	dpu->dma_dev = owner;
	r = dma_set_mask_and_coherent(owner, UINT32_MAX);
	if (r)
		(void)dpu_unconfigure_dma(dpu);
	else
		dev_dbg(dpu->dev, "DPU DMA owner %s (%s)", owner->id,
			 iommu_device_is_attached(owner) && !iommu_device_dma_direct(owner) ?
			 "translated" : "direct");
	return r;
}

device *qcom_dpu_dma_device(qcom_dpu *dpu)
{
	return dpu ? dpu_dma_device(dpu) : NULL;
}

device_dma_handoff *qcom_dpu_dma_handoff(qcom_dpu *dpu)
{
	return dpu && dpu->dma_handoff_registered ? &dpu->handoff : NULL;
}

/* Scanout memory belongs to the MDSS device, or to the DPU when only it is attached. */
static qcom_dpu *dpu_from_dma_owner(device *dev)
{
	qcom_dpu *dpu = dev->data;

	if (dev->driver && !strcmp(dev->driver->id, "qcom-mdss"))
		dpu = qcom_dpu_from_mdss(dev->data);
	else if (dev->driver == &dpu_context_driver)
		dpu = ((struct dpu_dma_context *)dev->data)->owner;
	return dpu && dpu->dma_handoff_registered && dpu->handoff.dev == dev ? dpu : NULL;
}

static int dpu_dma_handoff_stop(device *dev)
{
	qcom_dpu *dpu = dpu_from_dma_owner(dev);

	return dpu ? dpu_handoff_stop(dpu) : ENODEV;
}

int qcom_dpu_bind_output(
	qcom_dpu*dpu,device*dev,qcom_dpu_intf_type type,unsigned intf_id,display_encoder*encoder,display_plane**plane,display_crtc**crtc
){
	qcom_dpu_pipe*selected=NULL;
	display_pipeline*pipeline;
	uintn_t flags;
	bool invalid;
	if(plane)*plane=NULL;
	if(crtc)*crtc=NULL;
	invalid=!dpu||!dev||!encoder||!plane||!crtc||type==QCOM_DPU_INTF_NONE;
	if(!invalid)invalid=intf_id>=dpu->variant->intf_count||!dpu->variant->intf[intf_id];
	if(!invalid)invalid=dpu->variant->intf_type[intf_id]!=(uint8_t)type;
	if(unlikely(invalid))return EINVAL;
	if(unlikely(!(pipeline=qcom_mdss_pipeline(dpu->mdss))))return ENODEV;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(unsigned i=0;i<dpu->variant->pipe_count;i++){
		if(dpu->pipes[i].bound&&dpu->pipes[i].intf_id==intf_id){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			return EBUSY;
		}
		if(!selected&&!dpu->pipes[i].bound&&dpu_source_available(dpu,i))selected=&dpu->pipes[i];
	}
	if(!selected){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return ENOSPC;
	}
	selected->bound=true,selected->output_dev=dev,selected->encoder=encoder;
	selected->intf_type=type,selected->intf_id=intf_id;
	selected->video_mode=true;
	selected->pixels_per_clock = 1;
	selected->plane.possible_crtcs|=BIT(selected->crtc.index);
	selected->crtc.primary=&selected->plane;
	selected->crtc.possible_encoders|=BIT(encoder->index);
	encoder->possible_crtcs|=BIT(selected->crtc.index);
	*plane=&selected->plane,*crtc=&selected->crtc;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int qcom_dpu_bind_output_topology(
	qcom_dpu*dpu,device*dev,qcom_dpu_intf_type type,unsigned intf_id,unsigned mixers,display_encoder*encoder,display_plane**plane,
	display_crtc**crtc
){
	qcom_dpu_pipe*primary=NULL;
	qcom_dpu_pipe*secondary=NULL;
	display_pipeline*pipeline;
	uintn_t flags;
	bool invalid;
	if(mixers==1U)return qcom_dpu_bind_output(dpu,dev,type,intf_id,encoder,plane,crtc);
	if(plane)*plane=NULL;
	if(crtc)*crtc=NULL;
	invalid=mixers!=2U||!dpu||!dev||!encoder||!plane||!crtc||type==QCOM_DPU_INTF_NONE;
	if(!invalid)invalid=!dpu->variant->split_display||intf_id>=dpu->variant->intf_count||!dpu->variant->intf[intf_id];
	if(!invalid)invalid=dpu->variant->intf_type[intf_id]!=(uint8_t)type;
	if(unlikely(invalid))return EINVAL;
	if(unlikely(!(pipeline=qcom_mdss_pipeline(dpu->mdss))))return ENODEV;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(unsigned i=0;i<dpu->variant->pipe_count;i++){
		qcom_dpu_pipe*candidate=&dpu->pipes[i];
		if(candidate->bound&&candidate->intf_id==intf_id){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			return EBUSY;
		}
		if(candidate->bound||!dpu_source_available(dpu,i))continue;
		if(!primary)primary=candidate;
		else if(!secondary)secondary=candidate;
	}
	if(!primary||!secondary){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return ENOSPC;
	}
	primary->bound=true,primary->output_dev=dev,primary->encoder=encoder;
	primary->intf_type=type,primary->intf_id=intf_id,primary->single_intf_split=true;
	primary->video_mode=true;
	primary->pixels_per_clock = 1;
	primary->split_peer=secondary;
	secondary->bound=true,secondary->output_dev=dev,secondary->encoder=encoder;
	secondary->intf_type=type,secondary->intf_id=intf_id,secondary->single_intf_split=true;
	secondary->video_mode=true;
	secondary->pixels_per_clock = 1;
	secondary->split_owner=primary;
	primary->plane.possible_crtcs|=BIT(primary->crtc.index);
	primary->crtc.primary=&primary->plane;
	primary->crtc.possible_encoders|=BIT(encoder->index);
	encoder->possible_crtcs|=BIT(primary->crtc.index);
	*plane=&primary->plane,*crtc=&primary->crtc;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int qcom_dpu_bind_bonded_output(
	qcom_dpu*dpu,device*dev,qcom_dpu_intf_type type,unsigned primary_intf,unsigned secondary_intf,display_encoder*encoder,
	display_plane**plane,display_crtc**crtc
){
	qcom_dpu_pipe*primary=NULL,*secondary=NULL;
	display_pipeline*pipeline;
	uintn_t flags;
	bool invalid;
	if(plane)*plane=NULL;
	if(crtc)*crtc=NULL;
	invalid=!dpu||!dev||!encoder||!plane||!crtc;
	if(!invalid)invalid=!dpu->variant->split_display||type!=QCOM_DPU_INTF_DSI||primary_intf==secondary_intf;
	if(!invalid)invalid=primary_intf>=dpu->variant->intf_count||secondary_intf>=dpu->variant->intf_count;
	if(!invalid)invalid=!dpu->variant->intf[primary_intf]||!dpu->variant->intf[secondary_intf];
	if(!invalid)invalid=dpu->variant->intf_type[primary_intf]!=(uint8_t)type||dpu->variant->intf_type[secondary_intf]!=(uint8_t)type;
	if(unlikely(invalid))return EINVAL;
	if(unlikely(!(pipeline=qcom_mdss_pipeline(dpu->mdss))))return ENODEV;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(unsigned i=0;i<dpu->variant->pipe_count;i++){
		qcom_dpu_pipe*candidate=&dpu->pipes[i];
		if(candidate->bound&&(candidate->intf_id==primary_intf||candidate->intf_id==secondary_intf)){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			return EBUSY;
		}
		if(candidate->bound||!dpu_source_available(dpu,i))continue;
		if(!primary)primary=candidate;
		else if(!secondary)secondary=candidate;
	}
	if(!primary||!secondary){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return ENOSPC;
	}
	primary->bound=true,primary->output_dev=dev,primary->encoder=encoder;
	primary->intf_type=type,primary->intf_id=primary_intf;
	primary->video_mode=true;
	primary->pixels_per_clock = 1;
	primary->split_peer=secondary;
	secondary->bound=true,secondary->output_dev=dev,secondary->encoder=encoder;
	secondary->intf_type=type,secondary->intf_id=secondary_intf;
	secondary->video_mode=true;
	secondary->pixels_per_clock = 1;
	secondary->split_owner=primary;
	primary->plane.possible_crtcs|=BIT(primary->crtc.index);
	primary->crtc.primary=&primary->plane;
	primary->crtc.possible_encoders|=BIT(encoder->index);
	encoder->possible_crtcs|=BIT(primary->crtc.index);
	*plane=&primary->plane,*crtc=&primary->crtc;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

static int dpu_dsc_config_valid(const display_dsc_config*c){
	bool invalid;
	if(!c)return EINVAL;
	invalid=c->dsc_version_major!=1U||c->dsc_version_minor>2U||!c->slice_width||!c->slice_height||!c->pic_width||!c->pic_height;
	invalid|=!c->slice_chunk_size||!c->bits_per_pixel||c->bits_per_pixel>0x3ffU;
	invalid|=(c->bits_per_component!=8U&&c->bits_per_component!=10U&&c->bits_per_component!=12U)||c->line_buf_depth>15U;
	invalid|=(c->slice_count!=1U&&c->slice_count!=2U&&c->slice_count!=4U)||(c->native_422&&c->native_420);
	invalid|=((c->native_422||c->native_420)&&c->dsc_version_minor<2U)||c->first_line_bpg_offset>31U||c->second_line_bpg_offset>31U;
	invalid|=c->flatness_min_qp>31U||c->flatness_max_qp>31U||c->scale_decrement_interval>0x7ffU;
	if(unlikely(invalid))return EINVAL;
	for(unsigned i=0;i<DISPLAY_DSC_NUM_BUF_RANGES-1U;i++)
		if(c->rc_buf_thresh[i]>0xffU)return ERANGE;
	for(unsigned i=0;i<DISPLAY_DSC_NUM_BUF_RANGES;i++)
		if(c->rc_range_params[i].range_min_qp>31U||c->rc_range_params[i].range_max_qp>31U||c->rc_range_params[i].range_bpg_offset>63U)
			return ERANGE;
	return 0;
}

static uint64_t dpu_get_vsync_rate(qcom_dpu*dpu){
	static const char*const names[]={"vsync_clk","vsync"};
	uint64_t rate;
	clk*clock;
	if(unlikely(!dpu||!dpu->dev))return 0;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		errno=0;
		clock=clk_get(dpu->dev,names[i]);
		if(!clock)continue;
		rate=clk_get_rate(clock);
		clk_put(clock);
		if(rate)return rate;
	}
	return 0;
}

int qcom_dpu_configure_output_mode(qcom_dpu *dpu, device *dev, display_encoder *encoder,
				   bool video)
{
	display_pipeline *pipeline;
	qcom_dpu_pipe *pipe = NULL;
	uint64_t vsync_rate = 0;
	uint8_t source = 0;
	uintn_t flags;
	int r = 0;

	if (!dpu || !dev || !encoder)
		return EINVAL;
	if (!video) {
		r = dpu_parse_te_source(dpu, dev, &source);
		if (r)
			return r;
		vsync_rate = dpu->vsync_rate ?: dpu_get_vsync_rate(dpu);
		if (!vsync_rate)
			return errno ?: EPROBE_DEFER;
	}
	pipeline = qcom_mdss_pipeline(dpu->mdss);
	if (!pipeline)
		return EINVAL;
	flags = spinlock_lock_irqsave(&pipeline->lock);
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		if (!dpu->pipes[i].bound || dpu->pipes[i].split_owner ||
		    dpu->pipes[i].output_dev != dev || dpu->pipes[i].encoder != encoder)
			continue;
		pipe = &dpu->pipes[i];
		break;
	}
	if (!pipe) {
		r = ENOENT;
		goto out;
	}
	if ((pipe->video_mode != video || (!video && pipe->te_source != source)) &&
	    (pipe->mode_on || (pipe->split_peer && pipe->split_peer->mode_on))) {
		r = EBUSY;
		goto out;
	}
	if (!video) {
		r = dpu_command_supported(pipe, source);
		if (!r && pipe->split_peer && !pipe->single_intf_split)
			r = dpu_command_supported(pipe->split_peer, source);
		if (r)
			goto out;
	}
	pipe->video_mode = video;
	pipe->dsc_video = video;
	pipe->te_source = source;
	if (pipe->split_peer) {
		pipe->split_peer->video_mode = video;
		pipe->split_peer->dsc_video = video;
		pipe->split_peer->te_source = source;
	}
	if (!video)
		dpu->vsync_rate = vsync_rate;
out:
	spinlock_unlock_irqrestore(&pipeline->lock, flags);
	return r;
}

int qcom_dpu_configure_output_flip(qcom_dpu *dpu, device *dev, display_encoder *encoder,
				   bool horizontal, bool vertical)
{
	display_pipeline *pipeline;
	qcom_dpu_pipe *pipe = NULL;
	uintn_t flags;
	int r = 0;

	if (!dpu || !dev || !encoder)
		return EINVAL;
	pipeline = qcom_mdss_pipeline(dpu->mdss);
	if (!pipeline)
		return EINVAL;
	flags = spinlock_lock_irqsave(&pipeline->lock);
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		if (!dpu->pipes[i].bound || dpu->pipes[i].split_owner ||
		    dpu->pipes[i].output_dev != dev || dpu->pipes[i].encoder != encoder)
			continue;
		pipe = &dpu->pipes[i];
		break;
	}
	if (!pipe) {
		r = ENOENT;
		goto out;
	}
	if ((pipe->flip_h != horizontal || pipe->flip_v != vertical) &&
	    (pipe->mode_on || (pipe->split_peer && pipe->split_peer->mode_on))) {
		r = EBUSY;
		goto out;
	}
	pipe->flip_h = horizontal;
	pipe->flip_v = vertical;
	if (pipe->split_peer) {
		pipe->split_peer->flip_h = horizontal;
		pipe->split_peer->flip_v = vertical;
	}
out:
	spinlock_unlock_irqrestore(&pipeline->lock, flags);
	return r;
}

int qcom_dpu_configure_output_dsc(
	qcom_dpu*dpu,device*dev,display_encoder*encoder,const display_dsc_config*config,bool video
){
	display_pipeline*pipeline;
	qcom_dpu_pipe*pipe=NULL;
	uintn_t flags;
	unsigned interfaces;
	int r;
	if(unlikely(!dpu||!dev||!encoder))return EINVAL;
	if(unlikely(!(pipeline=qcom_mdss_pipeline(dpu->mdss))))return EINVAL;
	if(config&&(r=dpu_dsc_config_valid(config))!=0)return r;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(unsigned i=0;i<dpu->variant->pipe_count;i++)
		if(dpu->pipes[i].bound&&!dpu->pipes[i].split_owner&&dpu->pipes[i].output_dev==dev&&dpu->pipes[i].encoder==encoder){
			pipe=&dpu->pipes[i];
			break;
		}
	if(!pipe){
		r=ENOENT;
		goto out;
	}
	if(config&&video!=pipe->video_mode){
		r=EINVAL;
		goto out;
	}
	if(pipe->mode_on||pipe->dsc_hw_on||(pipe->split_peer&&(pipe->split_peer->mode_on||pipe->split_peer->dsc_hw_on))){
		r=EBUSY;
		goto out;
	}
	if(!config){
		memzero(&pipe->dsc,sizeof(pipe->dsc));
		pipe->dsc_configured=false,pipe->dsc_video=false;
		if(pipe->split_peer){
			memzero(&pipe->split_peer->dsc,sizeof(pipe->split_peer->dsc));
			pipe->split_peer->dsc_configured=false;
			pipe->split_peer->dsc_video=false;
		}
		r=0;
		goto out;
	}
	if(!dpu->variant->dsc_count||!dpu->variant->dsc_base||!dpu->variant->dsc_stride){
		r=ENOTSUP;
		goto out;
	}
	if ((config->native_422 || config->native_420) &&
	    !dpu->variant->dsc_native_42x) {
		r = ENOTSUP;
		goto out;
	}
	if (pipe->single_intf_split && config->slice_count < 2) {
		r = EINVAL;
		goto out;
	}
	interfaces=pipe->split_peer&&!pipe->single_intf_split?2U:1U;
	if((uint32_t)config->slice_width*config->slice_count*interfaces!=config->pic_width){
		r=EINVAL;
		goto out;
	}
	bool unavailable=dpu_dsc_id(pipe)>=dpu->variant->dsc_count||!dpu->variant->pingpong[(unsigned)(pipe-dpu->pipes)];
	if(!unavailable&&pipe->split_peer)
		unavailable=dpu_dsc_id(pipe->split_peer)>=dpu->variant->dsc_count||!dpu->variant->pingpong[(unsigned)(pipe->split_peer-dpu->pipes)];
	if(unavailable){
		r=ENOTSUP;
		goto out;
	}
	if(dpu_dsc_initial_lines(pipe,config)>0xffU){
		r=EINVAL;
		goto out;
	}
	memcpy(&pipe->dsc,config,sizeof(pipe->dsc));
	pipe->dsc_configured=true,pipe->dsc_video=video;
	if(pipe->split_peer){
		memcpy(&pipe->split_peer->dsc,config,sizeof(pipe->split_peer->dsc));
		pipe->split_peer->dsc_configured=true;
		pipe->split_peer->dsc_video=video;
	}
	r=0;
out:
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return r;
}

/* MST streams use the later interfaces wired to the same controller port. */
int dpu_intf_for_graph_port(
	const qcom_dpu_variant *variant, qcom_dpu_intf_type type,
	unsigned int port, unsigned int stream, uint32_t *intf_id
)
{
	if (!variant || !intf_id || type == QCOM_DPU_INTF_NONE)
		return EINVAL;
	for (unsigned int i = 0; i < variant->intf_count; i++) {
		unsigned int graph_port = variant->intf_ports ? variant->intf_ports[i] : i;

		if (graph_port != port || !variant->intf[i] ||
		    variant->intf_type[i] != (uint8_t)type)
			continue;
		if (stream--)
			continue;
		*intf_id = i;
		return 0;
	}
	return ENODEV;
}

static int dpu_graph_intf_id(
	qcom_dpu *dpu, of_node *output, unsigned int input_port,
	qcom_dpu_intf_type type, unsigned int stream, uint32_t *intf_id
){
	of_node endpoint,remote,parent;
	uint32_t graph_port;
	fdt tree;
	int port,r;
	if(unlikely(!dpu||!output||!intf_id))return EINVAL;
	if((r=of_graph_get_endpoint_by_id(output,input_port,0,&endpoint))!=0)return r;
	if((r=of_graph_get_remote_endpoint(&endpoint,&remote))!=0)return r;
	if((r=of_graph_get_remote_port_parent(&endpoint,&parent))!=0)return r;
	if(of_node_get_fdt(&parent)!=of_node_get_fdt(&dpu->dev->of)||parent.node!=dpu->dev->of.node)return ENODEV;
	tree=of_node_get_fdt(&remote);
	port=of_parent_offset(tree,remote.node);
	if (port < 0 || fdt_getprop_u32(tree, port, "reg", 0, &graph_port) < 0)
		return ENOENT;
	return dpu_intf_for_graph_port(dpu->variant, type, graph_port, stream, intf_id);
}

int qcom_dpu_bind_output_graph(
	qcom_dpu*dpu,device*dev,unsigned input_port,qcom_dpu_intf_type type,display_encoder*encoder,display_plane**plane,display_crtc**crtc
){
	uint32_t intf_id;
	int r;
	if(unlikely(!dpu||!dev))return EINVAL;
	r = dpu_graph_intf_id(dpu, &dev->of, input_port, type, 0, &intf_id);
	if (r)
		return r;
	return qcom_dpu_bind_output(dpu,dev,type,intf_id,encoder,plane,crtc);
}

int qcom_dpu_bind_output_graph_stream(qcom_dpu *dpu, device *dev, of_node *controller,
				      unsigned int input_port, qcom_dpu_intf_type type,
				      unsigned int stream, display_encoder *encoder,
				      display_plane **plane, display_crtc **crtc)
{
	uint32_t intf_id;
	int r;

	if (unlikely(!dpu || !dev || !controller))
		return EINVAL;
	r = dpu_graph_intf_id(dpu, controller, input_port, type, stream, &intf_id);
	if (r)
		return r;
	return qcom_dpu_bind_output(dpu, dev, type, intf_id, encoder, plane, crtc);
}

int qcom_dpu_bind_bonded_output_graph(
	qcom_dpu*dpu,device*dev,of_node*secondary,unsigned input_port,qcom_dpu_intf_type type,display_encoder*encoder,display_plane**plane,
	display_crtc**crtc
){
	uint32_t primary_intf,secondary_intf;
	int r;
	if(unlikely(!dpu||!dev||!secondary))return EINVAL;
	r = dpu_graph_intf_id(dpu, &dev->of, input_port, type, 0, &primary_intf);
	if (r)
		return r;
	r = dpu_graph_intf_id(dpu, secondary, input_port, type, 0, &secondary_intf);
	if (r)
		return r;
	return qcom_dpu_bind_bonded_output(
		dpu,dev,type,primary_intf,secondary_intf,encoder,plane,crtc
	);
}

int qcom_dpu_unbind_output(qcom_dpu*dpu,device*dev,display_encoder*encoder){
	display_pipeline*pipeline;
	qcom_dpu_pipe*pipe=NULL;
	uintn_t flags;
	if(unlikely(!dpu||!dev||!encoder))return EINVAL;
	if(unlikely(!(pipeline=qcom_mdss_pipeline(dpu->mdss))))return EINVAL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(unsigned i=0;i<dpu->variant->pipe_count;i++)
		if(dpu->pipes[i].bound&&!dpu->pipes[i].split_owner&&dpu->pipes[i].output_dev==dev&&dpu->pipes[i].encoder==encoder){
			pipe=&dpu->pipes[i];
			break;
		}
	if(!pipe){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return ENOENT;
	}
	if (pipe->mode_on || pipe->frame_pending || pipe->staged_valid || dpu_perf_busy(pipe) ||
	    pipe->scanout_cleanup_pending ||
	    dpu_scanout_present(pipe) ||
	    (pipe->split_peer && pipe->split_peer->mode_on)) {
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return EBUSY;
	}
	pipe->plane.possible_crtcs&=~BIT(pipe->crtc.index);
	if(pipe->crtc.primary==&pipe->plane)pipe->crtc.primary=NULL;
	pipe->crtc.possible_encoders&=~BIT(encoder->index);
	encoder->possible_crtcs&=~BIT(pipe->crtc.index);
	if(pipe->split_peer){
		qcom_dpu_pipe*peer=pipe->split_peer;
		memzero(&peer->dsc,sizeof(peer->dsc));
		peer->dsc_configured=false,peer->dsc_video=false;
		peer->bound=false,peer->output_dev=NULL,peer->encoder=NULL;
		peer->intf_type=QCOM_DPU_INTF_NONE,peer->intf_id=0;
		peer->video_mode=true;
		peer->pixels_per_clock = 1;
		peer->single_intf_split=false;
		peer->split_owner=NULL,pipe->split_peer=NULL;
	}
	memzero(&pipe->dsc,sizeof(pipe->dsc));
	pipe->dsc_configured=false,pipe->dsc_video=false;
	pipe->bound=false,pipe->output_dev=NULL,pipe->encoder=NULL;
	pipe->intf_type=QCOM_DPU_INTF_NONE,pipe->intf_id=0;
	pipe->video_mode=true;
	pipe->pixels_per_clock = 1;
	pipe->single_intf_split=false;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

static device_mem*dpu_named_resource(device*dev,const char*name,unsigned fallback){
	fdt tree=of_node_get_fdt(&dev->of);
	device_mem*resource=dev->res;
	int index=-1;
	if(tree)index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)index=(int)fallback;
	while(resource&&index-->0)resource=resource->next;
	return resource;
}

static int dpu_enable_clocks(qcom_dpu*dpu){
	int count=of_count_string(&dpu->dev->of,"clock-names"),r;
	unsigned done=0;
	if(count<0)return count==-FDT_ERR_NOTFOUND?0:EINVAL;
	if((unsigned)count>ARRAY_SIZE(dpu->clocks))return E2BIG;
	for(int i=0;i<count;i++){
		dpu->clocks[i]=clk_get_index(dpu->dev,(unsigned)i);
		if(!dpu->clocks[i])return errno?:EPROBE_DEFER;
		dpu->clock_count++;
	}
	r = dpu_perf_init(dpu, qcom_mdss_get_bus(dpu->mdss));
	if (r)
		return r;
	for (; done < dpu->clock_count; done++) {
		if (dpu_perf_manages_clock(dpu, dpu->clocks[done]))
			continue;
		if((r=clk_prepare_enable(dpu->clocks[done]))!=0)goto fail;
		dpu->clocks_enabled |= BIT(done);
	}
	dpu->clocks_on=true;
	return 0;
fail:
	while (done) {
		done--;
		if (!(dpu->clocks_enabled & BIT(done)))
			continue;
		clk_disable_unprepare(dpu->clocks[done]);
		dpu->clocks_enabled &= ~BIT(done);
	}
	return r;
}

static int dpu_release(qcom_dpu*dpu){
	int r;
	if(!dpu)return EINVAL;
	r = qcom_dpu_queue_firmware_fallback_retire(dpu);
	if (r)
		return r;
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		qcom_dpu_pipe *pipe = &dpu->pipes[i];

		if (pipe->mode_on || pipe->frame_pending)
			return EBUSY;
		if (!pipe->split_owner) {
			r = dpu_perf_stop(pipe);
			if (r)
				return r;
		}
		r = dpu_scanout_release(pipe);
		if (r)
			return r;
	}
	/* Scanout memory is gone, so the DMA owner needs no stop any more. */
	if (dpu->dma_handoff_registered) {
		r = device_dma_handoff_unregister(&dpu->handoff);
		if (r)
			return r;
		dpu->dma_handoff_registered = false;
	}
	r = dpu_fetch_release(dpu);
	if (r)
		return r;
	r = dpu_perf_release(dpu);
	if (r)
		return r;
	for(unsigned i=dpu->variant->pipe_count;i;i--){
		qcom_dpu_pipe*pipe=&dpu->pipes[i-1U];
		if(pipe->crtc_registered){
			if((r=display_crtc_unregister(&pipe->crtc))!=0)return r;
			pipe->crtc_registered=false;
		}
		if(pipe->plane_registered){
			if((r=display_plane_unregister(&pipe->plane))!=0)return r;
			pipe->plane_registered=false;
		}
	}
	if(dpu->irq_registered){
		if((r=irq_unregister_handler(dpu->irq,dpu_irq_handler,dpu))!=0)
			return r;
		dpu->irq_registered=false;
	}
	for (unsigned int i = dpu->clock_count; i; i--)
		if (dpu->clocks_enabled & BIT(i - 1)) {
			clk_disable_unprepare(dpu->clocks[i-1]);
			dpu->clocks_enabled &= ~BIT(i - 1);
		}
	dpu->clocks_on=false;
	for(unsigned i=0;i<dpu->clock_count;i++)clk_put(dpu->clocks[i]);
	dpu->clock_count=0;
	r = dpu_unconfigure_dma(dpu);
	if (r)
		return r;
	qcom_mdss_unregister_dpu(dpu->mdss,dpu);
	return 0;
}

static int dpu_start(
	qcom_dpu*dpu,device*dev,qcom_mdss*mdss,const qcom_dpu_variant*variant,
	uintptr_t base,size_t length,unsigned irq,irq_type type,bool acquire_clocks
){
	display_pipeline*pipeline;
	int r;
	if(unlikely(!dpu||!dev||!mdss||!variant||length<variant->maximum_offset||irq>=IRQ_COUNT))return EINVAL;
	dpu->dev=dev,dpu->mdss=mdss,dpu->variant=variant,dpu->base=(uint8_t*)base;
	dpu->length=length;
	dpu->perf_required = qcom_mdss_uses_dynamic_perf(mdss);
	for (unsigned int i = 0; i < variant->pipe_count; i++)
		dpu->pipes[i].dpu = dpu;
	spinlock_init(&dpu->irq_lock);
	r = dpu_configure_dma(dpu, qcom_mdss_device(mdss));
	if (r)
		return r;
	if(acquire_clocks&&(r=dpu_enable_clocks(dpu))!=0)goto fail;
	r = dpu_fetch_probe(dpu);
	if (r)
		goto fail;
	if((r=qcom_mdss_register_dpu(dpu->mdss,dpu))!=0)goto fail;
	pipeline=qcom_mdss_pipeline(dpu->mdss);
	for(unsigned i=0;i<dpu->variant->pipe_count;i++){
		qcom_dpu_pipe*pipe=&dpu->pipes[i];
		pipe->dpu=dpu,pipe->active_dma=UINT64_MAX;
		spinlock_init(&pipe->frame_lock);
		completion_init(&pipe->frame_done,dpu_crtc_names[i]);
		pipe->plane=(display_plane){
			.dev=dev,
			.name=dpu_plane_names[i],
			.ops=&dpu_plane_ops,
			.type=DISPLAY_PLANE_PRIMARY,
			.max_layers=variant->mixers?MIN(variant->mixers->source_count,variant->mixers->stages):1,
			.private=pipe,
		};
		if(requested_layers)pipe->plane.max_layers=MIN(pipe->plane.max_layers,requested_layers);
		pipe->crtc=(display_crtc){
			.dev=dev,
			.name=dpu_crtc_names[i],
			.ops=&dpu_crtc_ops,
			.channel=i,
			.private=pipe,
		};
		if((r=display_plane_register(pipeline,&pipe->plane))!=0)goto fail;
		pipe->plane_registered=true;
		if((r=display_crtc_register(pipeline,&pipe->crtc))!=0)goto fail;
		pipe->crtc_registered=true;
	}
	dpu_irq_handoff_from_firmware(dpu);
	if((r=irq_register(irq,dpu_irq_handler,dpu,"qcom-dpu"))!=0)goto fail;
	dpu->irq=irq,dpu->irq_registered=true;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	/* The DMA owner is attached to its IOMMU by now and has no other participant. */
	r = device_dma_handoff_register(&dpu->handoff, dpu_dma_device(dpu), dpu_dma_handoff_stop);
	if (r)
		goto fail;
	dpu->dma_handoff_registered = true;
	dev_info(
		dev,"%s DPU core v%u.%u with %u scanout pipes",dpu->variant->name,
		dpu->variant->core_major,dpu->variant->core_minor,dpu->variant->pipe_count
	);
	return 0;
fail:
	{
		int cleanup=dpu_release(dpu);
		if(cleanup){
			dev->remove_pending=true;
			return cleanup;
		}
	}
	return r;
}

/* As downstream SDE, the hardware version alone picks the catalog. */
static const qcom_dpu_variant *dpu_variant_by_version(uint32_t hw_version)
{
	const qcom_dpu_variant *found = NULL, *variant;
	unsigned int major = hw_version >> 28, minor = (hw_version >> 16) & 0xfffU;

	for (const of_match *match = qcom_dpu_of_match; match->compatible; match++) {
		variant = match->data;
		if (variant->core_major != major || variant->core_minor != minor || variant == found)
			continue;
		if (found)
			return NULL;
		found = variant;
	}
	return found;
}

int qcom_dpu_create_embedded(
	qcom_mdss*mdss,device*dev,uintptr_t base,size_t length,unsigned irq,uint32_t hw_version,qcom_dpu**result
){
	const qcom_dpu_variant *variant;
	qcom_dpu*dpu;
	int r;
	if(result)*result=NULL;
	if(unlikely(!mdss||!dev||!base||!result))return EINVAL;
	if (!(variant = dpu_variant_by_version(hw_version))) {
		dev_err(dev, "no DPU catalog for hardware version %#x", hw_version);
		return ENOTSUP;
	}
	if(unlikely(!(dpu=zalloc(sizeof(*dpu)))))return ENOMEM;
	r=dpu_start(dpu,dev,mdss,variant,base,length,irq,IRQ_TYPE_LEVEL_HIGH,false);
	if(r){
		free(dpu);
		return r;
	}
	*result=dpu;
	return 0;
}

int qcom_dpu_destroy_embedded(qcom_dpu*dpu){
	int r;
	if(unlikely(!dpu))return EINVAL;
	if((r=dpu_release(dpu))!=0)return r;
	free(dpu);
	return 0;
}

static driver qcom_dpu_driver;

uint32_t dpu_firmware_preserve_mask(const qcom_dpu_variant *variant, uint32_t running,
				    uint32_t panels)
{
	if (panels)
		return running | panels;
	if (!variant)
		return 0;
	/* DP can retrain after reset; live DSI panels need their firmware state. */
	for (unsigned int i = 0; i < variant->intf_count; i++)
		if ((running & BIT(i)) && variant->intf_type[i] == DPU_INTF_DSI)
			return running;
	return 0;
}

/*
 * Read the live interfaces before MDSS decides on its reset. Only panel
 * state requires preservation; DP starts with clean CTL/mixer ownership.
 * The caller holds the MDSS clocks.
 */
uint32_t qcom_dpu_firmware_scanout(device *mdss_dev)
{
	const qcom_dpu_variant *variant = NULL;
	const driver *drv;
	of_match *match;
	device_mem *mdp;
	device *dev;
	uint8_t *base;
	uint32_t running = 0;
	uint32_t panels = display_firmware_framebuffers_retired() ? 0 :
			  qcom_dsi_firmware_scanout(mdss_dev);
	fdt tree;
	int node;

	if (!mdss_dev || !(tree = of_node_get_fdt(&mdss_dev->of)))
		return panels;
	fdt_for_each_subnode(node, tree, mdss_dev->of.node) {
		match = NULL;
		drv = driver_find_by_node(tree, node, &match);
		if (drv != &qcom_dpu_driver || !match || !(variant = match->data))
			continue;
		if (!(dev = device_find_by_node(tree, node)))
			continue;
		mdp = dpu_named_resource(dev, "mdp", 0);
		if (!mdp || mdp->length < variant->maximum_offset)
			continue;
		/* Only the interfaces: the CTL blocks do not answer this early. */
		base = (uint8_t *)(uintptr_t)mdp->base;
		for (unsigned int i = 0; i < variant->intf_count; i++)
			if (variant->intf[i] && (mmio_read32(base + variant->intf[i] + INTF_TIMING_ENGINE_EN) & 1U))
				running |= BIT(i);
		break;
	}
	return dpu_firmware_preserve_mask(variant, running, panels);
}

/* The same for a DPU described by its MDSS node, as downstream SDE does. */
uint32_t qcom_dpu_embedded_firmware_scanout(device *dev, uintptr_t base, size_t length, uint32_t hw_version)
{
	const qcom_dpu_variant *variant = dpu_variant_by_version(hw_version);
	uint32_t running = 0, frames;
	uint32_t panels = display_firmware_framebuffers_retired() ? 0 :
			  qcom_dsi_firmware_scanout(dev);

	if (!variant || !base || length < variant->maximum_offset)
		return panels;
	for (unsigned int i = 0; i < variant->intf_count; i++) {
		if (!variant->intf[i] || !(mmio_read32((uint8_t *)base + variant->intf[i] + INTF_TIMING_ENGINE_EN) & 1U))
			continue;
		running |= BIT(i);
		frames = mmio_read32((uint8_t *)base + variant->intf[i] + INTF_FRAME_COUNT);
		dev_dbg(dev, "firmware left INTF_%u running, frame %u", i, frames);
	}
	return dpu_firmware_preserve_mask(variant, running, panels);
}

static uint8_t *dpu_fetch_window(const qcom_dpu_variant *variant, device_mem *vbif)
{
	if (!variant->fetch || !vbif || !vbif->base || vbif->length < variant->fetch->vbif_size)
		return NULL;
	return (uint8_t *)(uintptr_t)vbif->base;
}

int qcom_dpu_stop_firmware_fetch(device *mdss_dev, uint32_t running)
{
	const qcom_dpu_variant *variant;
	const driver *drv;
	of_match *match;
	device_mem *mdp, *vbif;
	device *dev;
	fdt tree;
	int node;

	if (!mdss_dev || !(tree = of_node_get_fdt(&mdss_dev->of)))
		return EINVAL;
	fdt_for_each_subnode(node, tree, mdss_dev->of.node) {
		match = NULL;
		drv = driver_find_by_node(tree, node, &match);
		if (drv != &qcom_dpu_driver || !match || !(variant = match->data))
			continue;
		if (!(dev = device_find_by_node(tree, node)))
			continue;
		mdp = dpu_named_resource(dev, "mdp", 0);
		if (!mdp || mdp->length < variant->maximum_offset)
			return ERANGE;
		vbif = dpu_vbif_resource(dev, true) ?: dpu_vbif_resource(mdss_dev, false);
		return dpu_stop_firmware_fetch(variant, (uint8_t *)(uintptr_t)mdp->base,
					       dpu_fetch_window(variant, vbif), running);
	}
	return ENODEV;
}

int qcom_dpu_embedded_stop_firmware_fetch(device *dev, uintptr_t base, size_t length,
					  uint32_t hw_version, uint32_t running)
{
	const qcom_dpu_variant *variant = dpu_variant_by_version(hw_version);

	if (!variant)
		return ENOTSUP;
	if (!base || length < variant->maximum_offset)
		return ERANGE;
	return dpu_stop_firmware_fetch(variant, (uint8_t *)base,
				       dpu_fetch_window(variant, dpu_vbif_resource(dev, false)), running);
}

static int qcom_dpu_probe(device*dev){
	qcom_dpu*dpu;
	device_mem*mdp;
	qcom_mdss*mdss;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!dev||!(dpu=dev->data)||!dev->of.match))return EINVAL;
	if(unlikely(!(mdss=qcom_mdss_from_child(dev))))return EPROBE_DEFER;
	mdp=dpu_named_resource(dev,"mdp",0);
	if(unlikely(!mdp||mdp->length>SIZE_MAX))return ERANGE;
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	return dpu_start(dpu,dev,mdss,dev->of.match->data,(uintptr_t)mdp->base,(size_t)mdp->length,irq,type,true);
}

static int qcom_dpu_remove(device*dev){
	qcom_dpu*dpu=dev?dev->data:NULL;
	if(!dpu)return EINVAL;
	for(unsigned i=0;i<dpu->variant->pipe_count;i++)
		if(dpu->pipes[i].bound)return EBUSY;
	return dpu_release(dpu);
}

static driver qcom_dpu_driver={
	.id="qcom-dpu",
	.name="Qualcomm Display Processing Unit",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_dpu),
	.probe=qcom_dpu_probe,
	.remove=qcom_dpu_remove,
	.of=(of_match*)qcom_dpu_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_dpu_driver);
