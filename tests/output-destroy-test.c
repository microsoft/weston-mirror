/*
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
#include <string.h>

#include <libweston/libweston.h>
#include <libweston/windowed-output-api.h>
#include "compositor/weston.h"
#include "weston-test-runner.h"
#include "weston-test-fixture-compositor.h"

static enum test_result_code
fixture_setup(struct weston_test_harness *harness)
{
	struct compositor_setup setup;

	compositor_setup_defaults(&setup);

	return weston_test_harness_execute_as_plugin(harness, &setup);
}
DECLARE_FIXTURE_SETUP(fixture_setup);

static struct weston_output *
add_output(struct weston_compositor *compositor, const char *name)
{
	const struct weston_windowed_output_api *api;
	struct weston_output *output;

	api = weston_windowed_output_get_api(compositor);
	assert(api);
	assert(api->create_head(compositor, name) == 0);
	weston_compositor_flush_heads_changed(compositor);

	wl_list_for_each(output, &compositor->output_list, link)
		if (strcmp(output->name, name) == 0)
			return output;

	assert(!"output was not enabled");
	return NULL;
}

static struct weston_view *
add_view(struct weston_compositor *compositor, float x, float y)
{
	struct weston_surface *surface;
	struct weston_view *view;

	surface = weston_surface_create(compositor);
	assert(surface);
	view = weston_view_create(surface);
	assert(view);
	weston_surface_set_size(surface, 50, 50);
	weston_view_set_position(view, x, y);
	weston_view_update_transform(view);
	surface->is_mapped = true;
	view->is_mapped = true;

	return view;
}

/* A view outside of view_list, as a minimized window is, must not leave its
 * surface with a destroyed output or with the output's bit in the mask. */
PLUGIN_TEST(surface_drops_destroyed_output)
{
	struct weston_output *first, *second;
	struct weston_view *hidden, *offscreen;
	uint32_t id;

	first = container_of(compositor->output_list.next,
			     struct weston_output, link);
	second = add_output(compositor, "second");
	assert(second != first);

	hidden = add_view(compositor, second->x + 10, second->y + 10);
	assert(hidden->output == second);
	assert(hidden->surface->output == second);
	assert(hidden->surface->output_mask == 1u << second->id);

	/* touches no output, so it has an output but no bit in the mask */
	offscreen = add_view(compositor, -5000, -5000);
	assert(offscreen->surface->output == second);
	assert(offscreen->surface->output_mask == 0);

	id = second->id;
	weston_output_destroy(second);

	assert(hidden->output == first);
	assert(hidden->surface->output == first);
	assert(hidden->surface->output_mask == 0);
	assert(offscreen->output == first);
	assert(offscreen->surface->output == first);

	/* a new output takes over the free id */
	add_output(compositor, "next");
	assert(compositor->output_id_pool & (1u << id));
	assert(!(hidden->surface->output_mask & (1u << id)));

	weston_surface_destroy(hidden->surface);
	weston_surface_destroy(offscreen->surface);
}
