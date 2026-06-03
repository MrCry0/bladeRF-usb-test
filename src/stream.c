#include "stream.h"

#include <stdio.h>

bladerf_channel_layout stream_layout(bool tx, bool channels_2x)
{
    if (tx) {
        return channels_2x ? BLADERF_TX_X2 : BLADERF_TX_X1;
    }
    return channels_2x ? BLADERF_RX_X2 : BLADERF_RX_X1;
}

int stream_set_loopback_firmware(struct bladerf *dev)
{
    int status = bladerf_set_loopback(dev, BLADERF_LB_FIRMWARE);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_set_loopback(FIRMWARE): %s\n",
                bladerf_strerror(status));
    }
    return status;
}

int stream_clear_loopback(struct bladerf *dev)
{
    int status = bladerf_set_loopback(dev, BLADERF_LB_NONE);
    if (status != 0) {
        fprintf(stderr, "[WARN] bladerf_set_loopback(NONE): %s\n",
                bladerf_strerror(status));
    }
    return status;
}

int stream_set_sample_rate(struct bladerf *dev, bool tx, bool channels_2x,
                           bladerf_sample_rate rate)
{
    bladerf_channel ch0 = tx ? BLADERF_CHANNEL_TX(0) : BLADERF_CHANNEL_RX(0);
    int status;

    status = bladerf_set_sample_rate(dev, ch0, rate, NULL);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_set_sample_rate: %s\n", bladerf_strerror(status));
        return status;
    }

    if (channels_2x) {
        bladerf_channel ch1 = tx ? BLADERF_CHANNEL_TX(1) : BLADERF_CHANNEL_RX(1);
        status = bladerf_set_sample_rate(dev, ch1, rate, NULL);
        if (status != 0) {
            fprintf(stderr, "[ERROR] bladerf_set_sample_rate(ch1): %s\n",
                    bladerf_strerror(status));
            return status;
        }
    }

    return 0;
}

int stream_config(struct bladerf *dev, bladerf_channel_layout layout,
                  bladerf_format fmt, unsigned int buffer_size,
                  unsigned int num_transfers)
{
    /* Give the worker generous headroom over the in-flight transfer count so a
     * brief consumer stall does not immediately overrun. */
    unsigned int num_buffers = num_transfers * 4;
    int status;

    if (num_buffers < 16) {
        num_buffers = 16;
    }

    status = bladerf_sync_config(dev, layout, fmt, num_buffers, buffer_size,
                                 num_transfers, STREAM_TIMEOUT_MS);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_sync_config: %s\n", bladerf_strerror(status));
    }
    return status;
}

int stream_enable(struct bladerf *dev, bool tx, bool channels_2x, bool enable)
{
    bladerf_channel ch0 = tx ? BLADERF_CHANNEL_TX(0) : BLADERF_CHANNEL_RX(0);
    int status;

    status = bladerf_enable_module(dev, ch0, enable);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_enable_module: %s\n", bladerf_strerror(status));
        return status;
    }

    if (channels_2x) {
        bladerf_channel ch1 = tx ? BLADERF_CHANNEL_TX(1) : BLADERF_CHANNEL_RX(1);
        status = bladerf_enable_module(dev, ch1, enable);
        if (status != 0) {
            fprintf(stderr, "[ERROR] bladerf_enable_module(ch1): %s\n",
                    bladerf_strerror(status));
            return status;
        }
    }

    return 0;
}
