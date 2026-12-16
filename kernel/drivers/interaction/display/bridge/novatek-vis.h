/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _DISPLAY_BRIDGE_NOVATEK_VIS_H
#define _DISPLAY_BRIDGE_NOVATEK_VIS_H

#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/of.h>

#ifdef CONFIG_DISPLAY_BRIDGE_NOVATEK_VIS
/*
 * Whether the Novatek VIS co-processors in front of a DSI host's panel are in
 * Analog Bypass: 0 when they are or none is, EPROBE_DEFER while one has not
 * probed yet, else the error one failed with. panel is the host's panel node,
 * or NULL to take the host's panel child.
 */
extern int novatek_vis_dsi_gate(of_node *host, of_node *panel);
#else
static inline int novatek_vis_dsi_gate(of_node *host, of_node *panel)
{
	(void)host;
	(void)panel;
	return 0;
}
#endif

#endif
