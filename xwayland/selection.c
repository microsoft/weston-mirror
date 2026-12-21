/*
 * Copyright © 2012 Intel Corporation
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
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <libweston/libweston.h>
#include "xwayland.h"
#include "shared/helpers.h"

#ifdef WM_DEBUG
#define wm_log(...) weston_log(__VA_ARGS__)
#else
#define wm_log(...) do {} while (0)
#endif

static void
weston_wm_selection_transfer_next(struct weston_wm *wm);

/* Stop writing the current reply to the reader. */
static void
weston_wm_selection_transfer_drop_reply(struct weston_wm *wm)
{
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;

	free(transfer->property_reply);
	transfer->property_reply = NULL;
	if (transfer->source)
		wl_event_source_remove(transfer->source);
	transfer->source = NULL;
}

/* Close the reader's fd, so it sees EOF. */
static void
weston_wm_selection_transfer_close_reader(struct weston_wm *wm)
{
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;

	if (transfer->fd >= 0)
		close(transfer->fd);
	transfer->fd = -1;
}

/* End the transfer to the Wayland reader: stop writing and close its fd,
 * so it sees EOF. Then start the next queued read. */
static void
weston_wm_selection_transfer_end(struct weston_wm *wm)
{
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;

	weston_wm_selection_transfer_drop_reply(wm);
	weston_wm_selection_transfer_close_reader(wm);
	transfer->state = XWM_SELECTION_TRANSFER_NONE;
	transfer->reply = XWM_SELECTION_REPLY_NONE;
	weston_wm_selection_transfer_next(wm);
}

/* Done with the current INCR chunk: delete the property to ask the owner
 * for the next one. */
static void
weston_wm_incr_chunk_done(struct weston_wm *wm)
{
	weston_wm_selection_transfer_drop_reply(wm);
	xcb_delete_property(wm->conn,
			    wm->selection_window,
			    wm->atom.wl_selection);
	xcb_flush(wm->conn);
}

static int
writable_callback(int fd, uint32_t mask, void *data)
{
	struct weston_wm *wm = data;
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;
	unsigned char *property;
	int len, remainder;

	property = xcb_get_property_value(transfer->property_reply);
	remainder = xcb_get_property_value_length(transfer->property_reply) -
		transfer->property_start;

	len = write(fd, property + transfer->property_start, remainder);
	if (len == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
		/* The pipe is full. Keep the reply and wait for the fd to
		 * become writable. */
		return 1;
	}
	if (len == -1) {
		weston_log("write error to target fd:%d start:%d reminder:%d %s\n",
			   fd, transfer->property_start, remainder, strerror(errno));
		if (transfer->reply == XWM_SELECTION_REPLY_INCR) {
			/* Let the owner finish, weston_wm_get_incr_chunk()
			 * drops the rest. */
			weston_wm_incr_chunk_done(wm);
			weston_wm_selection_transfer_close_reader(wm);
			transfer->state = XWM_SELECTION_TRANSFER_DRAIN;
		} else {
			weston_wm_selection_transfer_end(wm);
		}
		return 1;
	}

	weston_log("wrote fd:%d %d (chunk size %d) of %d bytes\n",
		fd, transfer->property_start + len,
		len, xcb_get_property_value_length(transfer->property_reply));

	transfer->property_start += len;
	if (len == remainder) {
		if (transfer->reply == XWM_SELECTION_REPLY_INCR) {
			weston_wm_incr_chunk_done(wm);
		} else {
			weston_log("transfer write complete\n");
			weston_wm_selection_transfer_end(wm);
		}
	}

	return 1;
}

static void
weston_wm_write_property(struct weston_wm *wm, xcb_get_property_reply_t *reply)
{
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;

	transfer->property_start = 0;
	transfer->property_reply = reply;
	writable_callback(transfer->fd, WL_EVENT_WRITABLE, wm);

	if (transfer->property_reply)
		transfer->source =
			wl_event_loop_add_fd(wm->server->loop,
					     transfer->fd,
					     WL_EVENT_WRITABLE,
					     writable_callback, wm);
}

static void
weston_wm_get_incr_chunk(struct weston_wm *wm)
{
	xcb_get_property_cookie_t cookie;
	xcb_get_property_reply_t *reply;
	FILE *fp;
	char *logstr;
	size_t logsize;

	cookie = xcb_get_property(wm->conn,
				  0, /* delete */
				  wm->selection_window,
				  wm->atom.wl_selection,
				  XCB_GET_PROPERTY_TYPE_ANY,
				  0, /* offset */
				  0x1fffffff /* length */);

	reply = xcb_get_property_reply(wm->conn, cookie, NULL);
	if (reply == NULL)
		return;

	fp = open_memstream(&logstr, &logsize);
	if (fp) {
		dump_property(fp, wm, wm->atom.wl_selection, reply);
		if (fclose(fp) == 0)
			wm_log("%s", logstr);
		free(logstr);
	}

	if (xcb_get_property_value_length(reply) == 0) {
		weston_log("transfer write complete (zero size reply)\n");
		weston_wm_selection_transfer_end(wm);
		free(reply);
	} else if (wm->selection_transfer.state == XWM_SELECTION_TRANSFER_DRAIN) {
		/* The reader is gone, drop the chunk. */
		free(reply);
		weston_wm_incr_chunk_done(wm);
	} else {
		/* reply's ownership is transferred to wm, which is responsible
		 * for freeing it */
		weston_wm_write_property(wm, reply);
	}
}

struct x11_data_source {
	struct weston_data_source base;
	struct weston_wm *wm;
};

static void
data_source_accept(struct weston_data_source *source,
		   uint32_t time, const char *mime_type)
{
}

/* Ask the owner of selection for its data and write the reply to fd. */
static void
weston_wm_selection_transfer_start(struct weston_wm *wm,
				   xcb_atom_t selection, int fd)
{
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;

	/* Get data for the utf8_string target */
	xcb_convert_selection(wm->conn,
			      wm->selection_window,
			      selection,
			      wm->atom.utf8_string,
			      wm->atom.wl_selection,
			      XCB_TIME_CURRENT_TIME);

	xcb_flush(wm->conn);

	fcntl(fd, F_SETFL, O_WRONLY | O_NONBLOCK);
	transfer->state = XWM_SELECTION_TRANSFER_ACTIVE;
	transfer->reply = XWM_SELECTION_REPLY_NONE;
	transfer->selection = selection;
	transfer->fd = fd;
}

/* A read that waits for the transfer in progress to end */
struct xwm_selection_read {
	struct wl_list link;
	xcb_atom_t selection;
	int fd;
};

/* Give a queued reader EOF and drop it from the queue. */
static void
weston_wm_selection_read_close(struct xwm_selection_read *queued)
{
	close(queued->fd);
	wl_list_remove(&queued->link);
	free(queued);
}

/* Give the queued readers of selection EOF. */
static void
weston_wm_selection_reads_close(struct weston_wm *wm, xcb_atom_t selection)
{
	struct xwm_selection_read *queued, *tmp;

	wl_list_for_each_safe(queued, tmp, &wm->selection_reads, link)
		if (queued->selection == selection)
			weston_wm_selection_read_close(queued);
}

/* Write selection to fd now, or once the transfer in progress ends. */
void
weston_wm_selection_read(struct weston_wm *wm, xcb_atom_t selection, int fd)
{
	struct xwm_selection_read *queued;

	if (wm->selection_transfer.state == XWM_SELECTION_TRANSFER_NONE) {
		weston_wm_selection_transfer_start(wm, selection, fd);
		return;
	}

	queued = zalloc(sizeof *queued);
	if (!queued) {
		close(fd);
		return;
	}
	queued->selection = selection;
	queued->fd = fd;
	wl_list_insert(wm->selection_reads.prev, &queued->link);
}

/* The owner of selection changed or went away. Its queued readers get
 * EOF, and a transfer that still needs the previous owner ends: that
 * owner may be gone, and the TARGETS conversion for a new owner uses the
 * same property. A whole reply that is already here is written out. */
void
weston_wm_selection_owner_changed(struct weston_wm *wm, xcb_atom_t selection)
{
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;

	weston_wm_selection_reads_close(wm, selection);
	if (transfer->state != XWM_SELECTION_TRANSFER_NONE &&
	    transfer->selection == selection &&
	    transfer->reply != XWM_SELECTION_REPLY_WHOLE)
		weston_wm_selection_transfer_end(wm);
}

static void
data_source_send(struct weston_data_source *base,
		 const char *mime_type, int32_t fd)
{
	struct x11_data_source *source = (struct x11_data_source *) base;
	struct weston_wm *wm = source->wm;

	if (strcmp(mime_type, "text/plain;charset=utf-8") == 0)
		weston_wm_selection_read(wm, wm->atom.clipboard, fd);
}

/* Whether a queued read of selection may still ask its owner. Once a
 * Wayland client has set the clipboard, the XWM owns it and must not
 * ask itself. The XWM never owns XdndSelection, and the drag source is
 * gone from the seat by the time the target reads, so a queued drag and
 * drop read relies on weston_wm_selection_owner_changed() instead. */
static bool
weston_wm_selection_read_may_start(struct weston_wm *wm, xcb_atom_t selection)
{
	struct weston_seat *seat;

	if (selection != wm->atom.clipboard)
		return true;

	seat = weston_wm_pick_seat(wm);
	return seat && seat->selection_data_source &&
	       seat->selection_data_source->send == data_source_send;
}

/* Start the oldest queued read whose selection still belongs to an X11
 * client. Readers skipped on the way get EOF. */
static void
weston_wm_selection_transfer_next(struct weston_wm *wm)
{
	struct xwm_selection_read *queued;
	xcb_atom_t selection;
	int fd;

	while (!wl_list_empty(&wm->selection_reads)) {
		queued = wl_container_of(wm->selection_reads.next,
					 queued, link);
		selection = queued->selection;
		fd = queued->fd;
		wl_list_remove(&queued->link);
		free(queued);

		if (weston_wm_selection_read_may_start(wm, selection)) {
			weston_wm_selection_transfer_start(wm, selection, fd);
			return;
		}
		close(fd);
	}
}

static void
data_source_cancel(struct weston_data_source *source)
{
}

static void
weston_wm_get_selection_targets(struct weston_wm *wm)
{
	struct x11_data_source *source;
	struct weston_compositor *compositor;
	struct weston_seat *seat = weston_wm_pick_seat(wm);
	xcb_get_property_cookie_t cookie;
	xcb_get_property_reply_t *reply;
	xcb_atom_t *value;
	char **p;
	uint32_t i;
	FILE *fp;
	char *logstr;
	size_t logsize;

	if (!seat)
		return;

	cookie = xcb_get_property(wm->conn,
				  1, /* delete */
				  wm->selection_window,
				  wm->atom.wl_selection,
				  XCB_GET_PROPERTY_TYPE_ANY,
				  0, /* offset */
				  4096 /* length */);

	reply = xcb_get_property_reply(wm->conn, cookie, NULL);
	if (reply == NULL)
		return;

	fp = open_memstream(&logstr, &logsize);
	if (fp) {
		dump_property(fp, wm, wm->atom.wl_selection, reply);
		if (fclose(fp) == 0)
			wm_log("%s", logstr);
		free(logstr);
	}

	if (reply->type != XCB_ATOM_ATOM) {
		free(reply);
		return;
	}

	source = zalloc(sizeof *source);
	if (source == NULL) {
		free(reply);
		return;
	}

	wl_signal_init(&source->base.destroy_signal);
	source->base.accept = data_source_accept;
	source->base.send = data_source_send;
	source->base.cancel = data_source_cancel;
	source->wm = wm;

	wl_array_init(&source->base.mime_types);
	value = xcb_get_property_value(reply);
	for (i = 0; i < reply->value_len; i++) {
		if (value[i] == wm->atom.utf8_string) {
			p = wl_array_add(&source->base.mime_types, sizeof *p);
			if (p)
				*p = strdup("text/plain;charset=utf-8");
		}
	}

	compositor = wm->server->compositor;
	weston_seat_set_selection(seat, &source->base,
				  wl_display_next_serial(compositor->wl_display));

	free(reply);
}

static void
weston_wm_get_selection_data(struct weston_wm *wm)
{
	xcb_get_property_cookie_t cookie;
	xcb_get_property_reply_t *reply;
	FILE *fp;
	char *logstr;
	size_t logsize;

	cookie = xcb_get_property(wm->conn,
				  1, /* delete */
				  wm->selection_window,
				  wm->atom.wl_selection,
				  XCB_GET_PROPERTY_TYPE_ANY,
				  0, /* offset */
				  0x1fffffff /* length */);

	reply = xcb_get_property_reply(wm->conn, cookie, NULL);

	fp = open_memstream(&logstr, &logsize);
	if (fp) {
		dump_property(fp, wm, wm->atom.wl_selection, reply);
		if (fclose(fp) == 0)
			wm_log("%s", logstr);
		free(logstr);
	}

	if (reply == NULL) {
		return;
	} else if (reply->type == wm->atom.incr) {
		wm->selection_transfer.reply = XWM_SELECTION_REPLY_INCR;
		free(reply);
	} else {
		wm->selection_transfer.reply = XWM_SELECTION_REPLY_WHOLE;
		/* reply's ownership is transferred to wm, which is responsible
		 * for freeing it */
		weston_wm_write_property(wm, reply);
	}
}

static void
weston_wm_handle_selection_notify(struct weston_wm *wm,
				xcb_generic_event_t *event)
{
	xcb_selection_notify_event_t *selection_notify =
		(xcb_selection_notify_event_t *) event;
	struct xwm_selection_transfer *transfer = &wm->selection_transfer;

	/* A data reply is for the transfer that waits for one, on the same
	 * selection. Others come late, for a transfer that has ended. */
	if (selection_notify->target != wm->atom.targets &&
	    (transfer->state != XWM_SELECTION_TRANSFER_ACTIVE ||
	     transfer->reply != XWM_SELECTION_REPLY_NONE ||
	     selection_notify->selection != transfer->selection))
		return;

	if (selection_notify->property == XCB_ATOM_NONE) {
		/* Conversion failed, give the waiting reader EOF. */
		if (selection_notify->target != wm->atom.targets)
			weston_wm_selection_transfer_end(wm);
	} else if (selection_notify->target == wm->atom.targets) {
		weston_wm_get_selection_targets(wm);
	} else {
		weston_wm_get_selection_data(wm);
	}
}

static const size_t incr_chunk_size = 64 * 1024;

static void
weston_wm_send_selection_notify(struct weston_wm *wm, xcb_atom_t property)
{
	xcb_selection_notify_event_t selection_notify;

	memset(&selection_notify, 0, sizeof selection_notify);
	selection_notify.response_type = XCB_SELECTION_NOTIFY;
	selection_notify.sequence = 0;
	selection_notify.time = wm->selection_request.time;
	selection_notify.requestor = wm->selection_request.requestor;
	selection_notify.selection = wm->selection_request.selection;
	selection_notify.target = wm->selection_request.target;
	selection_notify.property = property;

	xcb_send_event(wm->conn, 0, /* propagate */
		       wm->selection_request.requestor,
		       XCB_EVENT_MASK_NO_EVENT, (char *) &selection_notify);

	xcb_flush(wm->conn);
}

static void
weston_wm_send_targets(struct weston_wm *wm)
{
	xcb_atom_t targets[] = {
		wm->atom.timestamp,
		wm->atom.targets,
		wm->atom.utf8_string,
		/* wm->atom.compound_text, */
		wm->atom.text,
		/* wm->atom.string */
	};

	xcb_change_property(wm->conn,
			    XCB_PROP_MODE_REPLACE,
			    wm->selection_request.requestor,
			    wm->selection_request.property,
			    XCB_ATOM_ATOM,
			    32, /* format */
			    ARRAY_LENGTH(targets), targets);

	weston_wm_send_selection_notify(wm, wm->selection_request.property);
}

static void
weston_wm_send_timestamp(struct weston_wm *wm)
{
	xcb_change_property(wm->conn,
			    XCB_PROP_MODE_REPLACE,
			    wm->selection_request.requestor,
			    wm->selection_request.property,
			    XCB_ATOM_INTEGER,
			    32, /* format */
			    1, &wm->selection_timestamp);

	weston_wm_send_selection_notify(wm, wm->selection_request.property);
}

static int
weston_wm_flush_source_data(struct weston_wm *wm)
{
	int length;

	xcb_change_property(wm->conn,
			    XCB_PROP_MODE_REPLACE,
			    wm->selection_request.requestor,
			    wm->selection_request.property,
			    wm->selection_target,
			    8, /* format */
			    wm->source_data.size,
			    wm->source_data.data);
	wm->selection_property_set = 1;
	length = wm->source_data.size;
	wm->source_data.size = 0;

	return length;
}

static int
weston_wm_read_data_source(int fd, uint32_t mask, void *data)
{
	struct weston_wm *wm = data;
	int len, current, available;
	void *p;

	current = wm->source_data.size;
	if (wm->source_data.size < incr_chunk_size)
		p = wl_array_add(&wm->source_data, incr_chunk_size);
	else
		p = (char *) wm->source_data.data + wm->source_data.size;
	available = wm->source_data.alloc - current;

	len = read(fd, p, available);
	if (len == -1) {
		weston_log("read error from data source fd:%d %s\n",
			   fd, strerror(errno));
		weston_wm_send_selection_notify(wm, XCB_ATOM_NONE);
		if (wm->property_source)
			wl_event_source_remove(wm->property_source);
		wm->property_source = NULL;
		close(fd);
		wm->data_source_fd = -1;
		wl_array_release(&wm->source_data);
		return 1;
	}

	weston_log("read fd:%d %d (available %d, mask 0x%x)\n",
		fd, len, available, mask);
	/*remove actual data due to privacy*/
	/*weston_log("read %d (available %d, mask 0x%x) bytes: \"%.*s\"\n",
		len, available, mask, len, (char *) p);*/

	wm->source_data.size = current + len;
	if (wm->source_data.size >= incr_chunk_size) {
		if (!wm->incr) {
			weston_log("got %zu bytes, starting incr\n",
				wm->source_data.size);
			wm->incr = 1;
			xcb_change_property(wm->conn,
					    XCB_PROP_MODE_REPLACE,
					    wm->selection_request.requestor,
					    wm->selection_request.property,
					    wm->atom.incr,
					    32, /* format */
					    1, &incr_chunk_size);
			wm->selection_property_set = 1;
			wm->flush_property_on_delete = 1;
			if (wm->property_source)
				wl_event_source_remove(wm->property_source);
			wm->property_source = NULL;
			weston_wm_send_selection_notify(wm, wm->selection_request.property);
		} else if (wm->selection_property_set) {
			weston_log("got %zu bytes, waiting for "
				"property delete\n", wm->source_data.size);

			wm->flush_property_on_delete = 1;
			if (wm->property_source)
				wl_event_source_remove(wm->property_source);
			wm->property_source = NULL;
		} else {
			weston_log("got %zu bytes, "
				"property deleted, setting new property\n",
				wm->source_data.size);
			weston_wm_flush_source_data(wm);
		}
	} else if (len == 0 && !wm->incr) {
		weston_log("non-incr transfer read complete\n");
		/* Non-incr transfer all done. */
		weston_wm_flush_source_data(wm);
		weston_wm_send_selection_notify(wm, wm->selection_request.property);
		if (wm->property_source)
			wl_event_source_remove(wm->property_source);
		wm->property_source = NULL;
		close(fd);
		wm->data_source_fd = -1;
		wl_array_release(&wm->source_data);
		wm->selection_request.requestor = XCB_NONE;
	} else if (len == 0 && wm->incr) {
		weston_log("incr transfer read complete\n");

		wm->flush_property_on_delete = 1;
		if (wm->selection_property_set) {
			weston_log("got %zu bytes, waiting for "
				"property delete\n", wm->source_data.size);
		} else {
			weston_log("got %zu bytes, "
				"property deleted, setting new property\n",
				wm->source_data.size);
			weston_wm_flush_source_data(wm);
		}
		xcb_flush(wm->conn);
		if (wm->property_source)
			wl_event_source_remove(wm->property_source);
		wm->property_source = NULL;
		close(fd);
		wm->data_source_fd = -1;
	} else {
		weston_log("nothing happened, buffered the bytes\n");
	}

	return 1;
}

static void
weston_wm_send_data(struct weston_wm *wm, xcb_atom_t target, const char *mime_type)
{
	struct weston_data_source *source;
	struct weston_seat *seat = weston_wm_pick_seat(wm);
	int p[2];

	if (wm->property_source) {
		weston_log("outstanding selection exist\n");
		return;
	}

	if (pipe2(p, O_CLOEXEC | O_NONBLOCK) == -1) {
		weston_log("pipe2 failed: %s\n", strerror(errno));
		weston_wm_send_selection_notify(wm, XCB_ATOM_NONE);
		return;
	}

	wl_array_init(&wm->source_data);
	wm->selection_target = target;
	wm->data_source_fd = p[0];
	wm->property_source = wl_event_loop_add_fd(wm->server->loop,
						   wm->data_source_fd,
						   WL_EVENT_READABLE,
						   weston_wm_read_data_source,
						   wm);

	source = seat->selection_data_source;
	source->send(source, mime_type, p[1]);
	//shouldn't closing pipe by done inside send()? See client_source_send()
	//close(p[1]);
}

static void
weston_wm_send_incr_chunk(struct weston_wm *wm)
{
	int length;

	weston_log("property deleted\n");

	wm->selection_property_set = 0;
	if (wm->flush_property_on_delete) {
		weston_log("setting new property, %zu bytes\n",
			wm->source_data.size);
		wm->flush_property_on_delete = 0;
		length = weston_wm_flush_source_data(wm);

		if (wm->data_source_fd >= 0) {
			wm->property_source =
				wl_event_loop_add_fd(wm->server->loop,
						     wm->data_source_fd,
						     WL_EVENT_READABLE,
						     weston_wm_read_data_source,
						     wm);
		} else if (length > 0) {
			/* Transfer is all done, but queue a flush for
			 * the delete of the last chunk so we can set
			 * the 0 sized property to signal the end of
			 * the transfer. */
			wm->flush_property_on_delete = 1;
			wl_array_release(&wm->source_data);
		} else {
			wm->selection_request.requestor = XCB_NONE;
		}
	}
}

static int
weston_wm_handle_selection_property_notify(struct weston_wm *wm,
					   xcb_generic_event_t *event)
{
	xcb_property_notify_event_t *property_notify =
		(xcb_property_notify_event_t *) event;

	if (property_notify->window == wm->selection_window) {
		if (property_notify->state == XCB_PROPERTY_NEW_VALUE &&
		    property_notify->atom == wm->atom.wl_selection &&
		    wm->selection_transfer.reply == XWM_SELECTION_REPLY_INCR)
			weston_wm_get_incr_chunk(wm);
		return 1;
	} else if (property_notify->window == wm->selection_request.requestor) {
		if (property_notify->state == XCB_PROPERTY_DELETE &&
		    property_notify->atom == wm->selection_request.property &&
		    wm->incr)
			weston_wm_send_incr_chunk(wm);
		return 1;
	}

	return 0;
}

static void
weston_wm_handle_selection_request(struct weston_wm *wm,
				 xcb_generic_event_t *event)
{
	xcb_selection_request_event_t *selection_request =
		(xcb_selection_request_event_t *) event;

	weston_log("selection request, %s, ",
		get_atom_name(wm->conn, selection_request->selection));
	weston_log_continue("target %s, ",
		get_atom_name(wm->conn, selection_request->target));
	weston_log_continue("property %s\n",
		get_atom_name(wm->conn, selection_request->property));

	assert(selection_request->requestor != wm->selection_window);
	wm->selection_request = *selection_request;
	wm->incr = 0;
	wm->flush_property_on_delete = 0;

	if (selection_request->selection == wm->atom.clipboard_manager) {
		/* The weston clipboard should already have grabbed
		 * the first target, so just send selection notify
		 * now.  This isn't synchronized with the clipboard
		 * finishing getting the data, so there's a race here. */
		weston_wm_send_selection_notify(wm, wm->selection_request.property);
		return;
	}

	if (selection_request->target == wm->atom.targets) {
		weston_wm_send_targets(wm);
	} else if (selection_request->target == wm->atom.timestamp) {
		weston_wm_send_timestamp(wm);
	} else if (selection_request->target == wm->atom.utf8_string ||
		   selection_request->target == wm->atom.text) {
		weston_wm_send_data(wm, wm->atom.utf8_string,
				  "text/plain;charset=utf-8");
	} else {
		weston_log("can only handle UTF8_STRING targets...\n");
		weston_wm_send_selection_notify(wm, XCB_ATOM_NONE);
	}
}

static int
weston_wm_handle_xfixes_selection_notify(struct weston_wm *wm,
				       xcb_generic_event_t *event)
{
	xcb_xfixes_selection_notify_event_t *xfixes_selection_notify =
		(xcb_xfixes_selection_notify_event_t *) event;
	struct weston_compositor *compositor;
	struct weston_seat *seat = weston_wm_pick_seat(wm);
	uint32_t serial;

	if (xfixes_selection_notify->selection != wm->atom.clipboard)
		return 0;

	weston_log("xfixes selection notify event: owner %d\n",
	       xfixes_selection_notify->owner);

	/* Unless the XWM took it, the clipboard has a new owner or none. */
	if (xfixes_selection_notify->owner != wm->selection_window)
		weston_wm_selection_owner_changed(wm, wm->atom.clipboard);

	if (xfixes_selection_notify->owner == XCB_WINDOW_NONE) {
		if (!seat)
			return 1;

		if (wm->selection_owner != wm->selection_window) {
			/* A real X client selection went away, not our
			 * proxy selection.  Clear the wayland selection. */
			compositor = wm->server->compositor;
			serial = wl_display_next_serial(compositor->wl_display);
			weston_seat_set_selection(seat, NULL, serial);
		}

		wm->selection_owner = XCB_WINDOW_NONE;

		return 1;
	}

	wm->selection_owner = xfixes_selection_notify->owner;

	/* We have to use XCB_TIME_CURRENT_TIME when we claim the
	 * selection, so grab the actual timestamp here so we can
	 * answer TIMESTAMP conversion requests correctly. */
	if (xfixes_selection_notify->owner == wm->selection_window) {
		wm->selection_timestamp = xfixes_selection_notify->timestamp;
		weston_log("our window, skipping\n");
		return 1;
	}

	xcb_convert_selection(wm->conn, wm->selection_window,
			      wm->atom.clipboard,
			      wm->atom.targets,
			      wm->atom.wl_selection,
			      xfixes_selection_notify->timestamp);

	xcb_flush(wm->conn);

	return 1;
}

int
weston_wm_handle_selection_event(struct weston_wm *wm,
				 xcb_generic_event_t *event)
{
	switch (event->response_type & ~0x80) {
	case XCB_SELECTION_NOTIFY:
		weston_wm_handle_selection_notify(wm, event);
		return 1;
	case XCB_PROPERTY_NOTIFY:
		return weston_wm_handle_selection_property_notify(wm, event);
	case XCB_SELECTION_REQUEST:
		weston_wm_handle_selection_request(wm, event);
		return 1;
	}

	switch (event->response_type - wm->xfixes->first_event) {
	case XCB_XFIXES_SELECTION_NOTIFY:
		return weston_wm_handle_xfixes_selection_notify(wm, event);
	}

	return 0;
}

static void
weston_wm_set_selection(struct wl_listener *listener, void *data)
{
	struct weston_seat *seat = data;
	struct weston_wm *wm =
		container_of(listener, struct weston_wm, selection_listener);
	struct weston_data_source *source = seat->selection_data_source;

	if (source == NULL) {
		if (wm->selection_owner == wm->selection_window)
			xcb_set_selection_owner(wm->conn,
						XCB_ATOM_NONE,
						wm->atom.clipboard,
						wm->selection_timestamp);
		return;
	}

	if (source->send == data_source_send)
		return;

	xcb_set_selection_owner(wm->conn,
				wm->selection_window,
				wm->atom.clipboard,
				XCB_TIME_CURRENT_TIME);

	xcb_flush(wm->conn);
}

static void
maybe_reassign_selection_seat(struct weston_wm *wm)
{
	struct weston_seat *seat;

	/* If we already have a seat, keep it */
	if (!wl_list_empty(&wm->selection_listener.link))
		return;

	seat = weston_wm_pick_seat(wm);
	if (!seat)
		return;

	wl_list_remove(&wm->selection_listener.link);
	wl_list_remove(&wm->seat_destroy_listener.link);

	wl_signal_add(&seat->selection_signal, &wm->selection_listener);
	wl_signal_add(&seat->destroy_signal, &wm->seat_destroy_listener);

	weston_wm_set_selection(&wm->selection_listener, seat);
}

static void
weston_wm_seat_created(struct wl_listener *listener, void *data)
{
	struct weston_wm *wm =
		container_of(listener, struct weston_wm, seat_create_listener);

	maybe_reassign_selection_seat(wm);
}

static void
weston_wm_seat_destroyed(struct wl_listener *listener, void *data)
{
	struct weston_wm *wm =
		container_of(listener, struct weston_wm, seat_destroy_listener);

	wl_list_remove(&wm->selection_listener.link);
	wl_list_init(&wm->selection_listener.link);

	wl_list_remove(&wm->seat_destroy_listener.link);
	wl_list_init(&wm->seat_destroy_listener.link);

	/* Try to pick another available seat to fall back to */
	maybe_reassign_selection_seat(wm);
}

void
weston_wm_selection_init(struct weston_wm *wm)
{
	uint32_t values[1], mask;

	wl_list_init(&wm->selection_listener.link);
	wl_list_init(&wm->seat_create_listener.link);
	wl_list_init(&wm->seat_destroy_listener.link);

	wm->selection_request.requestor = XCB_NONE;
	wm->selection_transfer.fd = -1;
	wl_list_init(&wm->selection_reads);

	values[0] = XCB_EVENT_MASK_PROPERTY_CHANGE;
	wm->selection_window = xcb_generate_id(wm->conn);
	xcb_create_window(wm->conn,
			  XCB_COPY_FROM_PARENT,
			  wm->selection_window,
			  wm->screen->root,
			  0, 0,
			  10, 10,
			  0,
			  XCB_WINDOW_CLASS_INPUT_OUTPUT,
			  wm->screen->root_visual,
			  XCB_CW_EVENT_MASK, values);

	xcb_set_selection_owner(wm->conn,
				wm->selection_window,
				wm->atom.clipboard_manager,
				XCB_TIME_CURRENT_TIME);

	mask =
		XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER |
		XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_WINDOW_DESTROY |
		XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_CLIENT_CLOSE;
	xcb_xfixes_select_selection_input(wm->conn, wm->selection_window,
					  wm->atom.clipboard, mask);

	/* Try to set up a selection listener for any existing seat - we
	 * have a clipboard manager that can copy a subset of available
	 * selections so they don't disappear when the client owning
	 * them quits, but to make this work we need to have a seat
	 * to hang the selection off.
	 *
	 * If we have no seat or lose our seat we need to make sure we
	 * eventually assign a new one, so we listen for seat creation
	 * and destruction.
	 */
	wm->selection_listener.notify = weston_wm_set_selection;
	wm->seat_destroy_listener.notify = weston_wm_seat_destroyed;
	wm->seat_create_listener.notify = weston_wm_seat_created;
	wl_signal_add(&wm->server->compositor->seat_created_signal,
		      &wm->seat_create_listener);
	maybe_reassign_selection_seat(wm);
}

/* Readers waiting on the XWM get EOF when it goes away. */
void
weston_wm_selection_fini(struct weston_wm *wm)
{
	struct xwm_selection_read *queued, *tmp;

	wl_list_for_each_safe(queued, tmp, &wm->selection_reads, link)
		weston_wm_selection_read_close(queued);
	weston_wm_selection_transfer_end(wm);
}
