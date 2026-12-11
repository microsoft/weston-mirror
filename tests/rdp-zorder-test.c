/*
 * Copyright © 2026 Microsoft Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial
 * portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT.  IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS
 * BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
 * ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "config.h"

#include <assert.h>

#include "../libweston/backend-rdp/rdp.h"

extern struct weston_rdprail_api rdprail_api;

int
main(void)
{
	struct weston_compositor compositor = { 0 };
	struct rdp_backend backend = { 0 };
	freerdp_peer peer = { 0 };
	RdpPeerContext context = { 0 };

	compositor.backend = &backend.base;
	backend.compositor = &compositor;
	backend.compositor_tid = rdp_get_tid();
	peer.context = (rdpContext *)&context;

	rdprail_api.notify_window_zorder_change(&compositor);
	assert(!context.is_window_zorder_dirty);

	backend.rdp_peer = &peer;
	rdprail_api.notify_window_zorder_change(&compositor);
	assert(context.is_window_zorder_dirty);

	backend.rdp_peer = NULL;
	context.is_window_zorder_dirty = false;
	rdprail_api.notify_window_zorder_change(&compositor);
	assert(!context.is_window_zorder_dirty);

	backend.rdp_peer = &peer;
	rdprail_api.notify_window_zorder_change(&compositor);
	assert(context.is_window_zorder_dirty);

	return 0;
}
