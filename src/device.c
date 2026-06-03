#include "device.h"

#include <stdio.h>
#include <string.h>

const char *device_speed_str(bladerf_dev_speed speed)
{
    switch (speed) {
        case BLADERF_DEVICE_SPEED_SUPER:
            return "SuperSpeed";
        case BLADERF_DEVICE_SPEED_HIGH:
            return "HighSpeed";
        case BLADERF_DEVICE_SPEED_UNKNOWN:
        default:
            return "Unknown";
    }
}

int device_open_selected(const struct device_selector *sel, struct bladerf **dev)
{
    struct bladerf_devinfo info;
    int status;

    bladerf_init_devinfo(&info);

    switch (sel->mode) {
        case DEVICE_SELECT_SERIAL:
            /* serial is BLADERF_SERIAL_LENGTH; copy defensively. */
            strncpy(info.serial, sel->serial, sizeof(info.serial) - 1);
            info.serial[sizeof(info.serial) - 1] = '\0';
            break;
        case DEVICE_SELECT_INSTANCE:
            info.instance = sel->instance;
            break;
        case DEVICE_SELECT_FIRST:
        default:
            break;
    }

    status = bladerf_open_with_devinfo(dev, &info);
    if (status != 0) {
        if (status == BLADERF_ERR_NODEV) {
            fprintf(stderr, "[ERROR] No device found");
            switch (sel->mode) {
                case DEVICE_SELECT_SERIAL:
                    fprintf(stderr, " matching serial '%s'", sel->serial);
                    break;
                case DEVICE_SELECT_INSTANCE:
                    fprintf(stderr, " at instance %u", sel->instance);
                    break;
                default:
                    break;
            }
            fprintf(stderr, "\n");
        } else {
            fprintf(stderr, "[ERROR] bladerf_open_with_devinfo: %s\n",
                    bladerf_strerror(status));
        }
        return status;
    }

    return 0;
}

int device_validate(struct bladerf *dev)
{
    int status;

    status = bladerf_is_fpga_configured(dev);
    if (status < 0) {
        fprintf(stderr, "[ERROR] bladerf_is_fpga_configured: %s\n",
                bladerf_strerror(status));
        return status;
    }
    if (status == 0) {
        fprintf(stderr,
                "[ERROR] FPGA not loaded — run: "
                "bladerf-cli -l hostedxA4-latest.rbf\n");
        return BLADERF_ERR_UNSUPPORTED;
    }

    if (!bladerf_is_loopback_mode_supported(dev, BLADERF_LB_FIRMWARE)) {
        fprintf(stderr,
                "[ERROR] BLADERF_LB_FIRMWARE loopback is not supported on this "
                "device.\n");
        return BLADERF_ERR_UNSUPPORTED;
    }

    return 0;
}

static void copy_version(char *dst, size_t dstlen, const struct bladerf_version *v)
{
    if (v->describe != NULL && v->describe[0] != '\0') {
        snprintf(dst, dstlen, "%s", v->describe);
    } else {
        snprintf(dst, dstlen, "%u.%u.%u", v->major, v->minor, v->patch);
    }
}

int device_query_info(struct bladerf *dev, struct device_info *info)
{
    struct bladerf_devinfo devinfo;
    struct bladerf_version ver;
    bladerf_dev_speed speed;
    const char *board;
    int status;

    memset(info, 0, sizeof(*info));
    snprintf(info->serial, sizeof(info->serial), "%s", "unknown");
    snprintf(info->fpga_version, sizeof(info->fpga_version), "%s", "unknown");
    snprintf(info->fw_version, sizeof(info->fw_version), "%s", "unknown");
    snprintf(info->board, sizeof(info->board), "%s", "unknown");

    status = bladerf_get_devinfo(dev, &devinfo);
    if (status == 0) {
        snprintf(info->backend, sizeof(info->backend), "%s",
                 bladerf_backend_str(devinfo.backend));
        snprintf(info->serial, sizeof(info->serial), "%s", devinfo.serial);
        info->usb_bus = devinfo.usb_bus;
        info->usb_addr = devinfo.usb_addr;
    }

    speed = bladerf_device_speed(dev);
    info->usb_speed = device_speed_str(speed);
    info->usb_speed_raw = (int)speed;

    status = bladerf_is_fpga_configured(dev);
    info->fpga_loaded = (status > 0);

    board = bladerf_get_board_name(dev);
    if (board != NULL) {
        snprintf(info->board, sizeof(info->board), "%s", board);
    }

    if (bladerf_fpga_version(dev, &ver) == 0) {
        copy_version(info->fpga_version, sizeof(info->fpga_version), &ver);
    }
    if (bladerf_fw_version(dev, &ver) == 0) {
        copy_version(info->fw_version, sizeof(info->fw_version), &ver);
    }

    return 0;
}
