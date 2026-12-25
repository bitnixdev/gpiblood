#include <libusb-1.0/libusb.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_USB_HANDLES 8

typedef struct {
    libusb_device_handle *dev;
    uint8_t bulk_out_ep;
    uint8_t bulk_in_ep;
    uint8_t int_in_ep;
    uint16_t vid;
    uint16_t pid;
    uint8_t iface_num;
    int in_use;
} usb_slot_t;

static libusb_context *g_ctx = NULL;
static usb_slot_t g_slots[MAX_USB_HANDLES];

static int ensure_ctx(void) {
    if (g_ctx != NULL) {
        return 0;
    }
    return (libusb_init(&g_ctx) == 0) ? 0 : -1;
}

static usb_slot_t *get_slot(int32_t handle) {
    if (handle < 1 || handle > MAX_USB_HANDLES) {
        return NULL;
    }
    usb_slot_t *slot = &g_slots[handle - 1];
    if (!slot->in_use) {
        return NULL;
    }
    return slot;
}

static int32_t alloc_slot(void) {
    for (int i = 0; i < MAX_USB_HANDLES; i++) {
        if (!g_slots[i].in_use) {
            return i + 1;
        }
    }
    return -5;
}

static int32_t finish_open(
    libusb_device_handle *dev,
    uint8_t bulk_out_ep,
    uint8_t bulk_in_ep,
    uint16_t vid,
    uint16_t pid,
    uint8_t iface_num
) {
    int32_t handle = alloc_slot();
    if (handle < 1) {
        libusb_release_interface(dev, iface_num);
        libusb_close(dev);
        return handle;
    }

    usb_slot_t *slot = &g_slots[handle - 1];
    slot->dev = dev;
    slot->bulk_out_ep = bulk_out_ep;
    slot->bulk_in_ep = bulk_in_ep;
    slot->int_in_ep = 0;
    slot->vid = vid;
    slot->pid = pid;
    slot->iface_num = iface_num;
    slot->in_use = 1;
    return handle;
}

int32_t usb_open_vid_pid(uint16_t target_vid, uint16_t target_pid) {
    if (ensure_ctx() != 0) {
        return -1;
    }

    libusb_device **list = NULL;
    ssize_t count = libusb_get_device_list(g_ctx, &list);
    if (count < 0 || list == NULL) {
        return -1;
    }

    int32_t last_err = -1;
    for (ssize_t i = 0; i < count; i++) {
        struct libusb_device_descriptor desc;
        if (libusb_get_device_descriptor(list[i], &desc) != 0) {
            continue;
        }
        if (desc.idVendor != target_vid || desc.idProduct != target_pid) {
            continue;
        }

        uint8_t iface_num = 0;
        uint8_t bulk_out = 0;
        uint8_t bulk_in = 0;
        uint8_t int_in = 0;
        struct libusb_config_descriptor *cfg = NULL;
        if (libusb_get_active_config_descriptor(list[i], &cfg) == 0 && cfg != NULL) {
            if (cfg->bNumInterfaces > 0 && cfg->interface[0].num_altsetting > 0) {
                const struct libusb_interface_descriptor *alt = &cfg->interface[0].altsetting[0];
                iface_num = alt->bInterfaceNumber;
                for (uint8_t e = 0; e < alt->bNumEndpoints; e++) {
                    const struct libusb_endpoint_descriptor *ep = &alt->endpoint[e];
                    uint8_t tt = ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK;
                    uint8_t addr = ep->bEndpointAddress;
                    if (tt == LIBUSB_TRANSFER_TYPE_BULK) {
                        if ((addr & LIBUSB_ENDPOINT_DIR_MASK) == LIBUSB_ENDPOINT_OUT && bulk_out == 0) {
                            bulk_out = addr;
                        } else if ((addr & LIBUSB_ENDPOINT_DIR_MASK) == LIBUSB_ENDPOINT_IN && bulk_in == 0) {
                            bulk_in = addr;
                        }
                    } else if (tt == LIBUSB_TRANSFER_TYPE_INTERRUPT) {
                        if ((addr & LIBUSB_ENDPOINT_DIR_MASK) == LIBUSB_ENDPOINT_IN && int_in == 0) {
                            int_in = addr;
                        }
                    }
                }
            }
            libusb_free_config_descriptor(cfg);
        }

        libusb_device_handle *dev = NULL;
        if (libusb_open(list[i], &dev) != 0 || dev == NULL) {
            last_err = -2;
            continue;
        }
        (void)libusb_claim_interface(dev, iface_num);

        int32_t handle = finish_open(dev, bulk_out, bulk_in, desc.idVendor, desc.idProduct, iface_num);
        if (handle >= 1) {
            g_slots[handle - 1].int_in_ep = int_in;
            libusb_free_device_list(list, 1);
            return handle;
        }
        last_err = handle;
    }

    libusb_free_device_list(list, 1);
    return last_err;
}

int32_t usb_int_read(int32_t handle, uint8_t *out, size_t len, uint32_t timeout_ms) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->dev == NULL || slot->int_in_ep == 0) {
        return -1;
    }
    if ((out == NULL && len > 0) || len > (size_t)INT32_MAX) {
        return -2;
    }
    int transferred = 0;
    int rc = libusb_interrupt_transfer(slot->dev, slot->int_in_ep, out, (int)len, &transferred, timeout_ms);
    if (rc == LIBUSB_ERROR_PIPE) {
        libusb_clear_halt(slot->dev, slot->int_in_ep);
        transferred = 0;
        rc = libusb_interrupt_transfer(slot->dev, slot->int_in_ep, out, (int)len, &transferred, timeout_ms);
    }
    if (rc != 0) {
        return (rc == LIBUSB_ERROR_TIMEOUT) ? -3 : -4;
    }
    return (int32_t)transferred;
}

void usb_close(int32_t handle) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL) {
        return;
    }

    libusb_release_interface(slot->dev, slot->iface_num);
    libusb_close(slot->dev);

    slot->dev = NULL;
    slot->bulk_out_ep = 0;
    slot->bulk_in_ep = 0;
    slot->int_in_ep = 0;
    slot->vid = 0;
    slot->pid = 0;
    slot->iface_num = 0;
    slot->in_use = 0;
}

int32_t usb_bulk_write(int32_t handle, const uint8_t *data, size_t len, uint32_t timeout_ms) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->dev == NULL || slot->bulk_out_ep == 0) {
        return -1;
    }
    if ((data == NULL && len > 0) || len > (size_t)INT32_MAX) {
        return -2;
    }

    int transferred = 0;
    int rc = libusb_bulk_transfer(
        slot->dev,
        slot->bulk_out_ep,
        (unsigned char *)(uintptr_t)data,
        (int)len,
        &transferred,
        timeout_ms
    );

    if (rc == LIBUSB_ERROR_PIPE) {
        libusb_clear_halt(slot->dev, slot->bulk_out_ep);
        transferred = 0;
        rc = libusb_bulk_transfer(
            slot->dev,
            slot->bulk_out_ep,
            (unsigned char *)(uintptr_t)data,
            (int)len,
            &transferred,
            timeout_ms
        );
    }

    if (rc != 0) {
        return (rc == LIBUSB_ERROR_TIMEOUT) ? -3 : -4;
    }
    return (int32_t)transferred;
}

int32_t usb_bulk_read(int32_t handle, uint8_t *out, size_t len, uint32_t timeout_ms) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->dev == NULL || slot->bulk_in_ep == 0) {
        return -1;
    }
    if ((out == NULL && len > 0) || len > (size_t)INT32_MAX) {
        return -2;
    }

    int transferred = 0;
    int rc = libusb_bulk_transfer(
        slot->dev,
        slot->bulk_in_ep,
        out,
        (int)len,
        &transferred,
        timeout_ms
    );
    if (rc == LIBUSB_ERROR_PIPE) {
        libusb_clear_halt(slot->dev, slot->bulk_in_ep);
        transferred = 0;
        rc = libusb_bulk_transfer(
            slot->dev,
            slot->bulk_in_ep,
            out,
            (int)len,
            &transferred,
            timeout_ms
        );
    }
    if (rc != 0) {
        return (rc == LIBUSB_ERROR_TIMEOUT) ? -3 : -4;
    }
    return (int32_t)transferred;
}

int32_t usb_ctrl_out(
    int32_t handle,
    uint8_t req_type,
    uint8_t req,
    uint16_t value,
    uint16_t index,
    const uint8_t *data,
    size_t len,
    uint32_t timeout_ms
) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->dev == NULL) {
        return -1;
    }
    if ((data == NULL && len > 0) || len > (size_t)UINT16_MAX) {
        return -2;
    }

    int rc = libusb_control_transfer(
        slot->dev,
        req_type,
        req,
        value,
        index,
        (unsigned char *)(uintptr_t)data,
        (uint16_t)len,
        timeout_ms
    );
    if (rc < 0) {
        return (rc == LIBUSB_ERROR_TIMEOUT) ? -3 : -4;
    }
    return (int32_t)rc;
}

int32_t usb_ctrl_in(
    int32_t handle,
    uint8_t req_type,
    uint8_t req,
    uint16_t value,
    uint16_t index,
    uint8_t *out,
    size_t len,
    uint32_t timeout_ms
) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->dev == NULL) {
        return -1;
    }
    if ((out == NULL && len > 0) || len > (size_t)UINT16_MAX) {
        return -2;
    }

    int rc = libusb_control_transfer(
        slot->dev,
        req_type,
        req,
        value,
        index,
        out,
        (uint16_t)len,
        timeout_ms
    );
    if (rc < 0) {
        return (rc == LIBUSB_ERROR_TIMEOUT) ? -3 : -4;
    }
    return (int32_t)rc;
}
