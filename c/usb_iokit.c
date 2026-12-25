#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_USB_HANDLES 8

#if defined(MAC_OS_X_VERSION_12_0) && (MAC_OS_X_VERSION_MAX_ALLOWED >= MAC_OS_X_VERSION_12_0)
static mach_port_t gpib_main_port(void) {
    return kIOMainPortDefault;
}
#else
static mach_port_t gpib_main_port(void) {
    return MACH_PORT_NULL;
}
#endif

typedef struct {
    IOUSBDeviceInterface300 **dev;
    IOUSBInterfaceInterface300 **iface;
    CFRunLoopSourceRef async_src;
    CFRunLoopRef async_rl;
    uint8_t bulk_out_pipe;
    uint8_t bulk_in_pipe;
    uint8_t int_in_pipe;
    uint16_t vid;
    uint16_t pid;
    uint8_t iface_num;
    int in_use;
} usb_slot_t;

static usb_slot_t g_slots[MAX_USB_HANDLES];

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

static void release_device(IOUSBDeviceInterface300 **dev) {
    if (dev != NULL) {
        (*dev)->USBDeviceClose(dev);
        (*dev)->Release(dev);
    }
}

static void release_interface(IOUSBInterfaceInterface300 **iface) {
    if (iface != NULL) {
        (*iface)->USBInterfaceClose(iface);
        (*iface)->Release(iface);
    }
}

static IOUSBDeviceInterface300 **query_device_interface(io_service_t service) {
    IOCFPlugInInterface **plugin = NULL;
    SInt32 score = 0;
    IOReturn kr = IOCreatePlugInInterfaceForService(
        service,
        kIOUSBDeviceUserClientTypeID,
        kIOCFPlugInInterfaceID,
        &plugin,
        &score
    );
    if (kr != kIOReturnSuccess || plugin == NULL) {
        return NULL;
    }

    IOUSBDeviceInterface300 **dev = NULL;
    HRESULT hr = (*plugin)->QueryInterface(
        plugin,
        CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID300),
        (LPVOID *)&dev
    );
    IODestroyPlugInInterface(plugin);
    if (hr != S_OK || dev == NULL) {
        return NULL;
    }
    return dev;
}

static IOUSBInterfaceInterface300 **query_usb_interface(io_service_t service) {
    IOCFPlugInInterface **plugin = NULL;
    SInt32 score = 0;
    IOReturn kr = IOCreatePlugInInterfaceForService(
        service,
        kIOUSBInterfaceUserClientTypeID,
        kIOCFPlugInInterfaceID,
        &plugin,
        &score
    );
    if (kr != kIOReturnSuccess || plugin == NULL) {
        return NULL;
    }

    IOUSBInterfaceInterface300 **iface = NULL;
    HRESULT hr = (*plugin)->QueryInterface(
        plugin,
        CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID300),
        (LPVOID *)&iface
    );
    IODestroyPlugInInterface(plugin);
    if (hr != S_OK || iface == NULL) {
        return NULL;
    }
    return iface;
}

static IOReturn open_device_seize(IOUSBDeviceInterface300 **dev) {
    IOReturn kr = (*dev)->USBDeviceOpen(dev);
    if (kr == kIOReturnExclusiveAccess) {
        kr = (*dev)->USBDeviceOpenSeize(dev);
    }
    return kr;
}

static IOReturn open_interface_seize(IOUSBInterfaceInterface300 **iface) {
    IOReturn kr = (*iface)->USBInterfaceOpen(iface);
    if (kr == kIOReturnExclusiveAccess) {
        kr = (*iface)->USBInterfaceOpenSeize(iface);
    }
    return kr;
}

static int32_t finish_open(
    IOUSBDeviceInterface300 **dev,
    IOUSBInterfaceInterface300 **iface,
    uint8_t bulk_out_pipe,
    uint8_t bulk_in_pipe,
    uint16_t vid,
    uint16_t pid,
    uint8_t iface_num
) {
    int32_t handle = alloc_slot();
    if (handle < 1) {
        release_interface(iface);
        release_device(dev);
        return handle;
    }

    usb_slot_t *slot = &g_slots[handle - 1];
    slot->dev = dev;
    slot->iface = iface;
    slot->async_src = NULL;
    slot->async_rl = NULL;
    slot->bulk_out_pipe = bulk_out_pipe;
    slot->bulk_in_pipe = bulk_in_pipe;
    slot->int_in_pipe = 0;
    slot->vid = vid;
    slot->pid = pid;
    slot->iface_num = iface_num;
    slot->in_use = 1;
    return handle;
}

static void scan_generic_pipes(
    IOUSBInterfaceInterface300 **iface,
    uint8_t *bulk_out,
    uint8_t *bulk_in,
    uint8_t *int_in
) {
    UInt8 num_endpoints = 0;
    if ((*iface)->GetNumEndpoints(iface, &num_endpoints) != kIOReturnSuccess) {
        return;
    }
    for (UInt8 pipe = 1; pipe <= num_endpoints; pipe++) {
        UInt8 direction = 0;
        UInt8 number = 0;
        UInt8 transfer_type = 0;
        UInt16 max_packet = 0;
        UInt8 interval = 0;
        if ((*iface)->GetPipeProperties(
                iface, pipe, &direction, &number, &transfer_type, &max_packet, &interval
            ) != kIOReturnSuccess) {
            continue;
        }
        if (transfer_type == kUSBBulk) {
            if (direction == kUSBOut && *bulk_out == 0) {
                *bulk_out = pipe;
            } else if (direction == kUSBIn && *bulk_in == 0) {
                *bulk_in = pipe;
            }
        } else if (transfer_type == kUSBInterrupt) {
            if (direction == kUSBIn && *int_in == 0) {
                *int_in = pipe;
            }
        }
    }
}

static io_iterator_t matching_usb_devices(void);

int32_t usb_open_vid_pid(uint16_t target_vid, uint16_t target_pid) {
    io_iterator_t iter = matching_usb_devices();
    if (iter == IO_OBJECT_NULL) {
        return -1;
    }

    int32_t last_err = -1;
    io_service_t service = IO_OBJECT_NULL;

    while ((service = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        IOUSBDeviceInterface300 **dev = query_device_interface(service);
        IOObjectRelease(service);
        if (dev == NULL) {
            continue;
        }

        UInt16 vid = 0;
        UInt16 pid = 0;
        if ((*dev)->GetDeviceVendor(dev, &vid) != kIOReturnSuccess ||
            (*dev)->GetDeviceProduct(dev, &pid) != kIOReturnSuccess ||
            vid != target_vid || pid != target_pid) {
            (*dev)->Release(dev);
            continue;
        }

        if (open_device_seize(dev) != kIOReturnSuccess) {
            (*dev)->Release(dev);
            last_err = -2;
            continue;
        }

        UInt8 cur_cfg = 0;
        if ((*dev)->GetConfiguration(dev, &cur_cfg) == kIOReturnSuccess && cur_cfg == 0) {
            IOUSBConfigurationDescriptorPtr cfg_desc = NULL;
            if ((*dev)->GetConfigurationDescriptorPtr(dev, 0, &cfg_desc) == kIOReturnSuccess &&
                cfg_desc != NULL) {
                (*dev)->SetConfiguration(dev, cfg_desc->bConfigurationValue);
            }
        }

        IOUSBFindInterfaceRequest req;
        req.bInterfaceClass = kIOUSBFindInterfaceDontCare;
        req.bInterfaceSubClass = kIOUSBFindInterfaceDontCare;
        req.bInterfaceProtocol = kIOUSBFindInterfaceDontCare;
        req.bAlternateSetting = kIOUSBFindInterfaceDontCare;

        io_iterator_t if_iter = IO_OBJECT_NULL;
        IOUSBInterfaceInterface300 **iface = NULL;
        uint8_t iface_num = 0;
        uint8_t bulk_out = 0;
        uint8_t bulk_in = 0;
        uint8_t int_in = 0;

        if ((*dev)->CreateInterfaceIterator(dev, &req, &if_iter) == kIOReturnSuccess &&
            if_iter != IO_OBJECT_NULL) {
            io_service_t if_svc = IOIteratorNext(if_iter);
            if (if_svc != IO_OBJECT_NULL) {
                iface = query_usb_interface(if_svc);
                IOObjectRelease(if_svc);
                if (iface != NULL) {
                    (*iface)->GetInterfaceNumber(iface, &iface_num);
                    if (open_interface_seize(iface) == kIOReturnSuccess) {
                        scan_generic_pipes(iface, &bulk_out, &bulk_in, &int_in);
                    } else {
                        (*iface)->Release(iface);
                        iface = NULL;
                    }
                }
            }
            IOObjectRelease(if_iter);
        }

        int32_t handle = finish_open(dev, iface, bulk_out, bulk_in, vid, pid, iface_num);
        if (handle >= 1) {
            g_slots[handle - 1].int_in_pipe = int_in;
            IOObjectRelease(iter);
            return handle;
        }
        last_err = handle;
    }

    IOObjectRelease(iter);
    return last_err;
}

typedef struct {
    int done;
    IOReturn result;
    UInt32 transferred;
} iokit_async_ctx_t;

static void iokit_int_read_cb(void *refcon, IOReturn result, void *arg0) {
    iokit_async_ctx_t *ctx = (iokit_async_ctx_t *)refcon;
    ctx->result = result;
    ctx->transferred = (UInt32)(uintptr_t)arg0;
    ctx->done = 1;
    CFRunLoopStop(CFRunLoopGetCurrent());
}

int32_t usb_int_read(int32_t handle, uint8_t *out, size_t len, uint32_t timeout_ms) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->iface == NULL || slot->int_in_pipe == 0) {
        return -1;
    }
    if ((out == NULL && len > 0) || len > (size_t)INT32_MAX) {
        return -2;
    }

    CFRunLoopRef cur_rl = CFRunLoopGetCurrent();
    if (slot->async_src == NULL) {
        CFRunLoopSourceRef src = NULL;
        IOReturn kr = (*slot->iface)->CreateInterfaceAsyncEventSource(slot->iface, &src);
        if (kr != kIOReturnSuccess || src == NULL) {
            return -4;
        }
        CFRunLoopAddSource(cur_rl, src, kCFRunLoopDefaultMode);
        slot->async_src = src;
        slot->async_rl = cur_rl;
    } else if (slot->async_rl != cur_rl) {
        if (slot->async_rl != NULL) {
            CFRunLoopRemoveSource(slot->async_rl, slot->async_src, kCFRunLoopDefaultMode);
        }
        CFRunLoopAddSource(cur_rl, slot->async_src, kCFRunLoopDefaultMode);
        slot->async_rl = cur_rl;
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        iokit_async_ctx_t ctx;
        ctx.done = 0;
        ctx.result = kIOReturnAborted;
        ctx.transferred = 0;

        IOReturn kr = (*slot->iface)->ReadPipeAsync(
            slot->iface,
            slot->int_in_pipe,
            out,
            (UInt32)len,
            iokit_int_read_cb,
            &ctx
        );
        if (kr == kIOUSBPipeStalled && attempt == 0) {
            (*slot->iface)->ClearPipeStallBothEnds(slot->iface, slot->int_in_pipe);
            continue;
        }
        if (kr != kIOReturnSuccess) {
            return -4;
        }

        double secs = (timeout_ms == 0) ? 0.05 : ((double)timeout_ms / 1000.0);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, secs, false);

        if (!ctx.done) {
            (*slot->iface)->AbortPipe(slot->iface, slot->int_in_pipe);
            for (int drain = 0; drain < 10 && !ctx.done; drain++) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
            }
            return -3;
        }
        if (ctx.result == kIOUSBPipeStalled && attempt == 0) {
            (*slot->iface)->ClearPipeStallBothEnds(slot->iface, slot->int_in_pipe);
            continue;
        }
        if (ctx.result != kIOReturnSuccess) {
            return (ctx.result == kIOUSBTransactionTimeout) ? -3 : -4;
        }
        return (int32_t)ctx.transferred;
    }
    return -4;
}

static io_iterator_t matching_usb_devices(void) {
    CFMutableDictionaryRef matching = IOServiceMatching(kIOUSBDeviceClassName);
    if (matching == NULL) {
        return IO_OBJECT_NULL;
    }

    io_iterator_t iter = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceGetMatchingServices(gpib_main_port(), matching, &iter);
    if (kr != KERN_SUCCESS) {
        return IO_OBJECT_NULL;
    }
    return iter;
}

void usb_close(int32_t handle) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL) {
        return;
    }

    if (slot->async_src != NULL) {
        CFRunLoopRef rl = (slot->async_rl != NULL) ? slot->async_rl : CFRunLoopGetCurrent();
        CFRunLoopRemoveSource(rl, slot->async_src, kCFRunLoopDefaultMode);
        CFRelease(slot->async_src);
        slot->async_src = NULL;
        slot->async_rl = NULL;
    }

    release_interface(slot->iface);
    release_device(slot->dev);

    slot->dev = NULL;
    slot->iface = NULL;
    slot->bulk_out_pipe = 0;
    slot->bulk_in_pipe = 0;
    slot->int_in_pipe = 0;
    slot->vid = 0;
    slot->pid = 0;
    slot->iface_num = 0;
    slot->in_use = 0;
}

int32_t usb_bulk_write(int32_t handle, const uint8_t *data, size_t len, uint32_t timeout_ms) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->iface == NULL || slot->bulk_out_pipe == 0) {
        return -1;
    }
    if ((data == NULL && len > 0) || len > (size_t)INT32_MAX) {
        return -2;
    }

    IOReturn kr = (*slot->iface)->WritePipeTO(
        slot->iface,
        slot->bulk_out_pipe,
        (void *)(uintptr_t)data,
        (UInt32)len,
        timeout_ms,
        timeout_ms
    );

    if (kr == kIOUSBPipeStalled) {
        (*slot->iface)->ClearPipeStallBothEnds(slot->iface, slot->bulk_out_pipe);
        kr = (*slot->iface)->WritePipeTO(
            slot->iface,
            slot->bulk_out_pipe,
            (void *)(uintptr_t)data,
            (UInt32)len,
            timeout_ms,
            timeout_ms
        );
    }

    if (kr != kIOReturnSuccess) {
        return (kr == kIOUSBTransactionTimeout) ? -3 : -4;
    }
    return (int32_t)len;
}

int32_t usb_bulk_read(int32_t handle, uint8_t *out, size_t len, uint32_t timeout_ms) {
    usb_slot_t *slot = get_slot(handle);
    if (slot == NULL || slot->iface == NULL || slot->bulk_in_pipe == 0) {
        return -1;
    }
    if ((out == NULL && len > 0) || len > (size_t)INT32_MAX) {
        return -2;
    }

    UInt32 size = (UInt32)len;
    IOReturn kr = (*slot->iface)->ReadPipeTO(
        slot->iface,
        slot->bulk_in_pipe,
        out,
        &size,
        timeout_ms,
        timeout_ms
    );
    if (kr == kIOUSBPipeStalled) {
        (*slot->iface)->ClearPipeStallBothEnds(slot->iface, slot->bulk_in_pipe);
        size = (UInt32)len;
        kr = (*slot->iface)->ReadPipeTO(
            slot->iface,
            slot->bulk_in_pipe,
            out,
            &size,
            timeout_ms,
            timeout_ms
        );
    }
    if (kr != kIOReturnSuccess) {
        if (kr == kIOUSBTransactionTimeout &&
            (*slot->iface)->GetPipeStatus(slot->iface, slot->bulk_in_pipe) == kIOUSBPipeStalled) {
            (*slot->iface)->ClearPipeStallBothEnds(slot->iface, slot->bulk_in_pipe);
        }
        return (kr == kIOUSBTransactionTimeout) ? -3 : -4;
    }
    return (int32_t)size;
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
    if (slot == NULL) {
        return -1;
    }
    if ((data == NULL && len > 0) || len > (size_t)UINT16_MAX) {
        return -2;
    }

    IOUSBDevRequestTO ctrl;
    ctrl.bmRequestType = req_type;
    ctrl.bRequest = req;
    ctrl.wValue = value;
    ctrl.wIndex = index;
    ctrl.wLength = (UInt16)len;
    ctrl.pData = (void *)(uintptr_t)data;
    ctrl.wLenDone = 0;
    ctrl.noDataTimeout = timeout_ms;
    ctrl.completionTimeout = timeout_ms;

    IOReturn kr;
    if (slot->iface != NULL) {
        kr = (*slot->iface)->ControlRequestTO(slot->iface, 0, &ctrl);
    } else if (slot->dev != NULL) {
        kr = (*slot->dev)->DeviceRequestTO(slot->dev, &ctrl);
    } else {
        return -1;
    }

    if (kr != kIOReturnSuccess) {
        return (kr == kIOUSBTransactionTimeout) ? -3 : -4;
    }
    return (int32_t)ctrl.wLenDone;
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
    if (slot == NULL) {
        return -1;
    }
    if ((out == NULL && len > 0) || len > (size_t)UINT16_MAX) {
        return -2;
    }

    IOUSBDevRequestTO ctrl;
    ctrl.bmRequestType = req_type;
    ctrl.bRequest = req;
    ctrl.wValue = value;
    ctrl.wIndex = index;
    ctrl.wLength = (UInt16)len;
    ctrl.pData = out;
    ctrl.wLenDone = 0;
    ctrl.noDataTimeout = timeout_ms;
    ctrl.completionTimeout = timeout_ms;

    IOReturn kr;
    if (slot->iface != NULL) {
        kr = (*slot->iface)->ControlRequestTO(slot->iface, 0, &ctrl);
    } else if (slot->dev != NULL) {
        kr = (*slot->dev)->DeviceRequestTO(slot->dev, &ctrl);
    } else {
        return -1;
    }

    if (kr != kIOReturnSuccess) {
        return (kr == kIOUSBTransactionTimeout) ? -3 : -4;
    }
    return (int32_t)ctrl.wLenDone;
}
