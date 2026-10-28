// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm RPMh shared command cache. */

#include"rpmh-rsc.h"

rpmh_cache_entry *rpmh_cache_find(rpmh_rsc *rsc, qcom_rpmh_state state,
				  uint32_t address)
{
	for (unsigned int i = 0; i < RPMH_CACHE_ENTRIES; i++)
		if (rsc->cache[i].valid &&
		    rsc->cache[i].state == (uint8_t)state &&
		    rsc->cache[i].address == address)
			return &rsc->cache[i];
	return NULL;
}

rpmh_cache_entry *rpmh_cache_alloc(rpmh_rsc *rsc)
{
	for (unsigned int i = 0; i < RPMH_CACHE_ENTRIES; i++)
		if (!rsc->cache[i].valid)
			return &rsc->cache[i];
	return NULL;
}

rpmh_batch_entry *rpmh_batch_alloc(rpmh_rsc *rsc)
{
	for (unsigned int i = 0; i < RPMH_BATCH_ENTRIES; i++)
		if (!rsc->batches[i].valid)
			return &rsc->batches[i];
	return NULL;
}
