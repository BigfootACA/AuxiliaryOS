// SPDX-License-Identifier: LGPL-3.0-or-later
/* Display outputs for MST streams after the controller's primary stream. */
#define TAG "qcom-dp"
#include "qcom-dp.h"
#include <platform.h>
#include <stdio.h>

static int stream_bridge_mode_valid(display_bridge *bridge, const display_timing *mode)
{
	qcom_dp_stream *stream = bridge ? bridge->private : NULL;

	return stream ? qcom_dp_mode_valid(stream->dp, mode) : EINVAL;
}

static void stream_stop(qcom_dp_stream *stream)
{
	int r = qcom_dp_mst_stream_stop(stream->dp, stream->index);

	if (r)
		dev_warn(stream->dev, "MST stream %u shutdown failed: %s", stream->index,
			 strerror(r));
}

static int stream_bridge_pre_enable(display_bridge *bridge, const display_timing *mode)
{
	qcom_dp_stream *stream = bridge ? bridge->private : NULL;
	int r;

	if (!stream || !mode)
		return EINVAL;
	r = qcom_dp_mst_stream_prepare(stream->dp, stream->index, mode);
	if (r)
		stream_stop(stream);
	return r;
}

static int stream_bridge_enable(display_bridge *bridge, const display_timing *mode)
{
	qcom_dp_stream *stream = bridge ? bridge->private : NULL;
	int r;

	if (!stream || !mode)
		return EINVAL;
	r = qcom_dp_mst_stream_enable(stream->dp, stream->index, mode);
	if (r)
		stream_stop(stream);
	return r;
}

static void stream_bridge_disable(display_bridge *bridge)
{
	qcom_dp_stream *stream = bridge ? bridge->private : NULL;
	int r;

	if (!stream)
		return;
	r = qcom_dp_mst_stream_retire(stream->dp, stream->index);
	if (r)
		dev_warn(stream->dev, "MST stream %u retirement failed: %s", stream->index,
			 strerror(r));
}

static void stream_bridge_post_disable(display_bridge *bridge)
{
	qcom_dp_stream *stream = bridge ? bridge->private : NULL;

	if (stream)
		stream_stop(stream);
}

static const display_bridge_ops stream_bridge_ops = {
	.mode_valid = stream_bridge_mode_valid,
	.atomic_pre_enable = stream_bridge_pre_enable,
	.atomic_enable = stream_bridge_enable,
	.atomic_disable = stream_bridge_disable,
	.atomic_post_disable = stream_bridge_post_disable,
};

static display_connector_status stream_connector_detect(display_connector *connector)
{
	qcom_dp_stream *stream = connector ? connector->private : NULL;
	qcom_dp *dp;

	if (!stream)
		return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	dp = stream->dp;
	if (!dp->connected || !dp->link_probed || !stream->mst_port ||
	    !qcom_dp_mst_port_plugged(dp, stream->mst_port))
		return DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	return DISPLAY_CONNECTOR_STATUS_CONNECTED;
}

static int stream_connector_get_modes(display_connector *connector, display_timing *modes,
				      size_t capacity)
{
	qcom_dp_stream *stream = connector ? connector->private : NULL;
	qcom_dp *dp;
	int r;

	if (!stream || !modes || !capacity)
		return -EINVAL;
	dp = stream->dp;
	if (!dp->link_probed || !dp->mst.enabled || !stream->mst_port)
		return -ENODEV;
	/* Remote EDID reads need the branch port powered. */
	if (!stream->port_powered) {
		r = display_dp_mst_port_power(&dp->mst, stream->mst_port, true);
		if (r)
			return -r;
		stream->port_powered = true;
	}
	return qcom_dp_read_modes(dp, stream->mst_port, modes, capacity);
}

static int stream_connector_mode_valid(display_connector *connector,
				       const display_timing *mode)
{
	qcom_dp_stream *stream = connector ? connector->private : NULL;

	return stream ? qcom_dp_mode_valid(stream->dp, mode) : EINVAL;
}

static const display_connector_ops stream_connector_ops = {
	.detect = stream_connector_detect,
	.get_modes = stream_connector_get_modes,
	.mode_valid = stream_connector_mode_valid,
};

static int stream_set_identity(qcom_dp_stream *stream,display_device *display){
	static const char digits[]="0123456789abcdef";
	const struct display_dp_mst_port *port=NULL;
	char connector_key[DISPLAY_RECORD_CONNECTOR_KEY_MAX];
	int written;
	if(!stream||!display||!stream->dp||!stream->dp->dev)return EINVAL;
	for(unsigned index=0;index<stream->dp->mst.root.port_count;index++)
		if(stream->dp->mst.root.ports[index].number==stream->mst_port){
			port=&stream->dp->mst.root.ports[index];
			break;
		}
	written=snprintf(connector_key,sizeof(connector_key),"mst:%s#port=%u",
		stream->dp->dev->id,stream->mst_port);
	if(written<0||(size_t)written>=sizeof(connector_key))return ENAMETOOLONG;
	if(port){
		if((size_t)written+6U+sizeof(port->guid)*2U>=sizeof(connector_key))return ENAMETOOLONG;
		memcpy(connector_key+written,"#guid=",6U);
		for(size_t index=0;index<sizeof(port->guid);index++){
			connector_key[written+6U+index*2U]=digits[port->guid[index]>>4];
			connector_key[written+7U+index*2U]=digits[port->guid[index]&0xfU];
		}
		connector_key[written+6U+sizeof(port->guid)*2U]=0;
	}
	return display_device_set_identity(display,connector_key,
		DISPLAY_ENDPOINT_ROLE_EXTERNAL,DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT);
}

static int stream_release(qcom_dp_stream *stream, qcom_dp_stream_output *data)
{
	qcom_dp *dp = stream->dp;
	int r;

	if (stream->dma_handoff_registered) {
		r = device_dma_handoff_unregister(&stream->handoff);
		if (r)
			return r;
		stream->dma_handoff_registered = false;
	}
	if (stream->output_initialized) {
		r = display_output_deinit(&data->output);
		if (r)
			return r;
		stream->output_initialized = false;
	}
	if (stream->dpu_bound) {
		r = qcom_dpu_unbind_output(dp->dpu, stream->dev, &stream->encoder);
		if (r)
			return r;
		stream->dpu_bound = false;
	}
	r = qcom_dp_mst_stream_stop(dp, stream->index);
	if (r)
		return r;
	if (stream->connector_registered) {
		r = display_connector_unregister(&stream->connector);
		if (r)
			return r;
		stream->connector_registered = false;
	}
	if (stream->bridge_registered) {
		r = display_bridge_unregister(&stream->bridge);
		if (r)
			return r;
		stream->bridge_registered = false;
	}
	if (stream->encoder_registered) {
		r = display_encoder_unregister(&stream->encoder);
		if (r)
			return r;
		stream->encoder_registered = false;
	}
	return 0;
}

static int stream_probe(device *dev)
{
	qcom_dp_stream_output *data = dev ? dev->data : NULL;
	display_pipeline *pipeline;
	qcom_dp_stream *stream;
	const char *stage;
	qcom_dp *dp;
	int r, cleanup;

	if (!data || !data->stream)
		return EINVAL;
	stream = data->stream;
	dp = stream->dp;
	pipeline = qcom_mdss_pipeline(dp->mdss);
	if (!pipeline)
		return EPROBE_DEFER;
	stream->encoder = (display_encoder) {
		.dev = dev,
		.name = stream->name,
		.ops = &qcom_dp_encoder_ops,
		.type = DISPLAY_ENCODER_DP,
		.private = dp,
	};
	stage = "encoder registration";
	r = display_encoder_register(pipeline, &stream->encoder);
	if (r)
		goto fail;
	stream->encoder_registered = true;
	stage = "DPU route";
	r = qcom_dpu_bind_output_graph_stream(dp->dpu, dev, &dp->dev->of, 0, QCOM_DPU_INTF_DP,
					      stream->index, &stream->encoder,
					      &stream->plane, &stream->crtc);
	if (r)
		goto fail;
	stream->dpu_bound = true;
	stage = "DPU bus width";
	r = qcom_dpu_configure_output_bus(dp->dpu, dev, &stream->encoder,
					  qcom_dp_pixels_per_clock(dp));
	if (r)
		goto fail;
	stream->bridge = (display_bridge) {
		.dev = dev,
		.name = "qcom-dp-mst",
		.ops = &stream_bridge_ops,
		.private = stream,
	};
	stage = "bridge registration";
	r = display_bridge_register(pipeline, &stream->bridge);
	if (r)
		goto fail;
	stream->bridge_registered = true;
	stream->connector = (display_connector) {
		.dev = dev,
		.name = stream->name,
		.ops = &stream_connector_ops,
		.type = DISPLAY_CONNECTOR_DISPLAYPORT,
		.require_modes = true,
		.bridge = &stream->bridge,
		.private = stream,
	};
	stage = "connector registration";
	r = display_connector_register(pipeline, &stream->connector);
	if (r)
		goto fail;
	stream->connector_registered = true;
	stage = "output initialization";
	if((r=stream_set_identity(stream,&data->output.display))!=0)
		goto fail;
	r = display_output_init(&data->output, dev, pipeline, stream->plane, stream->crtc,
				&stream->encoder, &stream->connector, NULL, 0);
	if (r)
		goto fail;
	stream->output_initialized = true;
	stage = "DMA handoff";
	r = device_dma_handoff_register(&stream->handoff, dev, NULL);
	if (r)
		goto fail;
	stream->dma_handoff_registered = true;
	dev_info(dev, "%s: MST stream %u output", stream->name, stream->index);
	return 0;
fail:
	dev_error(dev, "MST stream %s failed: %s", stage, strerror(r));
	cleanup = stream_release(stream, data);
	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
	return r;
}

static int stream_remove(device *dev)
{
	qcom_dp_stream_output *data = dev ? dev->data : NULL;

	if (!data || !data->stream)
		return EINVAL;
	return stream_release(data->stream, data);
}

static display_driver qcom_dp_stream_driver = {
	.driver = {
		.id = "qcom-dp-mst-stream",
		.name = "Qualcomm DisplayPort MST stream",
		.type = DRIVER_DISPLAY,
		.data_size = sizeof(qcom_dp_stream_output),
		.probe = stream_probe,
		.remove = stream_remove,
	},
	.ops = &display_pipeline_ops,
};

REGISTER_DRIVER(qcom_dp_stream_driver);

static void stream_free_device(device *dev)
{
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

int qcom_dp_streams_register(qcom_dp *dp)
{
	int r;

	if (!dp->mst_only || !dp->variant->mst)
		return 0;
	for (unsigned int i = 0; i < QCOM_DP_MAX_STREAMS - 1; i++) {
		qcom_dp_stream *stream = &dp->streams[i];
		qcom_dp_stream_output *data;
		device *dev;

		stream->dp = dp;
		stream->index = i + 1;
		snprintf(stream->name, sizeof(stream->name), "DP-%u", i + 2);
		if (!stream->regs.base || !stream->pixel_clock)
			continue;
		dev = device_create_by_driver(&qcom_dp_stream_driver.driver);
		if (!dev)
			return errno ?: ENOMEM;
		snprintf(dev->id, sizeof(dev->id), "%s-mst%u", dp->dev->id, stream->index);
		dev->dma_mask = dp->dev->dma_mask;
		dev->coherent_dma_mask = dp->dev->coherent_dma_mask;
		data = dev->data;
		data->stream = stream;
		stream->dev = dev;
		/* The controller probe holds its own device lock. */
		r = device_register(drv_system, dev);
		if (r) {
			stream->dev = NULL;
			stream_free_device(dev);
			return r;
		}
	}
	return 0;
}

int qcom_dp_streams_unregister(qcom_dp *dp)
{
	int r;

	for (unsigned int i = QCOM_DP_MAX_STREAMS - 1; i > 0; i--) {
		qcom_dp_stream *stream = &dp->streams[i - 1];

		if (!stream->dev)
			continue;
		r = device_unregister(stream->dev);
		if (r)
			return r;
		stream_free_device(stream->dev);
		stream->dev = NULL;
	}
	return 0;
}

static display_output *stream_output(qcom_dp_stream *stream)
{
	qcom_dp_stream_output *data;

	if (!stream->dev || !stream->output_initialized)
		return NULL;
	data = stream->dev->data;
	return &data->output;
}

/* Later streams ride on the primary link and must stop before it changes. */
void qcom_dp_streams_quiesce(qcom_dp *dp)
{
	for (unsigned int i = QCOM_DP_MAX_STREAMS - 1; i > 0; i--) {
		qcom_dp_stream *stream = &dp->streams[i - 1];
		display_output *output = stream_output(stream);
		int r;

		if (!output)
			continue;
		r = display_output_quiesce_checked(output);
		if (r && r != ENODEV)
			dev_warn(stream->dev, "MST stream %u quiesce failed: %s", stream->index,
				 strerror(r));
	}
}

static int stream_update(void *private)
{
	(void)private;
	return 0;
}

void qcom_dp_streams_refresh(qcom_dp *dp)
{
	for (unsigned int i = 1; i < QCOM_DP_MAX_STREAMS; i++) {
		qcom_dp_stream *stream = &dp->streams[i - 1];
		display_output *output = stream_output(stream);
		display_mode mode;
		size_t index;
		int r;

		if (!output)
			continue;
		r = display_output_refresh_link(output, stream_update, stream);
		if (!r && output->mode_count && !display_mode_current(stream->dev, &index, &mode)) {
			area full = { { 0, 0 }, { mode.width, mode.height } };

			r = display_refresh_area(stream->dev, &full);
			if (r == EBUSY)
				r = 0;
		}
		if (r)
			dev_warn(stream->dev, "MST stream %u refresh failed: %s", stream->index,
				 strerror(r));
	}
}
