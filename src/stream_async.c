/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#include "stream_async.h"

#include <stdio.h>
#include <string.h>

unsigned int async_num_buffers(unsigned int num_transfers) {
    unsigned int n = num_transfers * 2u;
    if (n < 16u) {
        n = 16u;
    }
    return n;
}

bool async_status_ok(int status) { return status == 0 || status == BLADERF_ERR_TIMEOUT; }

unsigned int async_round_buffer_size(unsigned int n) {
    return async_round_buffer_size_to(n, 2048u);
}

unsigned int async_round_buffer_size_to(unsigned int n, unsigned int mult) {
    if (n < mult) {
        return mult;
    }
    return ((n + mult - 1u) / mult) * mult;
}

static void *streamer_thread(void *arg) {
    struct async_stream *as = arg;
    int status = bladerf_stream(as->stream, as->layout);
    if (status < 0) {
        as->status = status;
        /* TIMEOUT at shutdown is expected for loopback (see async_status_ok);
         * don't treat it as a loud error. */
        if (status != BLADERF_ERR_TIMEOUT) {
            fprintf(stderr, "[ERROR] bladerf_stream: %s\n", bladerf_strerror(status));
        }
    }
    return NULL;
}

int async_stream_init(struct async_stream *as, struct bladerf *dev, bladerf_channel_layout layout,
                      bladerf_format fmt, unsigned int buffer_size, unsigned int num_buffers,
                      unsigned int num_transfers, bladerf_stream_cb cb, void *user_data) {
    int status;

    memset(as, 0, sizeof(*as));
    as->dev = dev;
    as->layout = layout;

    status = bladerf_init_stream(&as->stream, dev, cb, &as->buffers, num_buffers, fmt, buffer_size,
                                 num_transfers, user_data);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_init_stream: %s\n", bladerf_strerror(status));
        as->stream = NULL;
        return status;
    }
    as->inited = true;
    return 0;
}

int async_stream_start(struct async_stream *as) {
    if (pthread_create(&as->thread, NULL, streamer_thread, as) != 0) {
        fprintf(stderr, "[ERROR] pthread_create(streamer) failed\n");
        return -1;
    }
    as->thread_started = true;
    return 0;
}

void async_stream_join(struct async_stream *as) {
    if (as->thread_started) {
        pthread_join(as->thread, NULL);
        as->thread_started = false;
    }
}

void async_stream_deinit(struct async_stream *as) {
    if (as->inited && as->stream != NULL) {
        bladerf_deinit_stream(as->stream);
        as->stream = NULL;
        as->inited = false;
    }
}
