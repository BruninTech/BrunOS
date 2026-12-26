#ifndef BRUNOS_DRIVERS_USB_USB_H
#define BRUNOS_DRIVERS_USB_USB_H

#include <stdbool.h>
#include <stdint.h>
#include "drivers/usb/xhci.h"

#define USB_MAX_DEVICES 32

/* Standard USB request codes */
#define USB_REQ_GET_STATUS        0x00u
#define USB_REQ_CLEAR_FEATURE     0x01u
#define USB_REQ_SET_FEATURE       0x03u
#define USB_REQ_GET_DESCRIPTOR    0x06u
#define USB_REQ_SET_CONFIGURATION 0x09u

/* Descriptor types */
#define USB_DESC_DEVICE    0x01u
#define USB_DESC_CONFIG    0x02u
#define USB_DESC_INTERFACE 0x04u
#define USB_DESC_ENDPOINT  0x05u
#define USB_DESC_HUB       0x29u
#define USB_DESC_SS_HUB    0x2Au

/* USB Device Classes */
#define USB_CLASS_HID      0x03u
#define USB_CLASS_MSC      0x08u
#define USB_CLASS_HUB      0x09u

struct usb_device_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t bcdUSB;
    uint8_t  bDeviceClass;
    uint8_t  bDeviceSubClass;
    uint8_t  bDeviceProtocol;
    uint8_t  bMaxPacketSize0;
    uint16_t idVendor;
    uint16_t idProduct;
    uint16_t bcdDevice;
    uint8_t  iManufacturer;
    uint8_t  iProduct;
    uint8_t  iSerialNumber;
    uint8_t  bNumConfigurations;
} __attribute__((packed));

struct usb_config_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t wTotalLength;
    uint8_t  bNumInterfaces;
    uint8_t  bConfigurationValue;
    uint8_t  iConfiguration;
    uint8_t  bmAttributes;
    uint8_t  bMaxPower;
} __attribute__((packed));

struct usb_iface_desc {
    uint8_t bLength;
    uint8_t bDescriptorType;
    uint8_t bInterfaceNumber;
    uint8_t bAlternateSetting;
    uint8_t bNumEndpoints;
    uint8_t bInterfaceClass;
    uint8_t bInterfaceSubClass;
    uint8_t bInterfaceProtocol;
    uint8_t iInterface;
} __attribute__((packed));

struct usb_ep_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bEndpointAddress;
    uint8_t  bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t  bInterval;
} __attribute__((packed));

struct usb_ep_info {
    uint8_t  addr;
    uint8_t  attrs;
    uint16_t max_pkt;
    uint8_t  interval;
    uint8_t  dci;
};

struct usb_iface_info {
    uint8_t number;
    uint8_t cls;
    uint8_t sub;
    uint8_t proto;
    uint8_t ep_count;
    struct usb_ep_info eps[4];
};

struct usb_device {
    bool                    active;
    struct xhci_controller *hc;
    uint8_t                 slot_id;
    uint8_t                 root_port;
    uint8_t                 parent_hub_slot;
    uint8_t                 parent_port;
    uint8_t                 depth;
    uint8_t                 speed;
    uint32_t                route_string;
    uint8_t                 tt_hub_slot;
    uint8_t                 tt_port;
    uint16_t                vendor_id;
    uint16_t                product_id;
    uint8_t                 dev_class;
    uint8_t                 dev_subclass;
    uint8_t                 dev_proto;
    uint8_t                 config_val;
    bool                    is_hub;
};

/* Core USB lifecycle & enumeration */
void usb_enumerate_initial(void);
void usb_start_poll_thread(void);
bool usb_enumerate_device(struct xhci_controller *hc,
                          uint8_t root_port, uint32_t route_string,
                          uint8_t speed, uint8_t parent_hub_slot,
                          uint8_t parent_port, uint8_t depth,
                          uint8_t tt_hub_slot, uint8_t tt_port,
                          struct usb_device **out_dev);
void usb_detach_device(struct usb_device *dev);
void usb_get_counts(uint32_t *xhci_cnt, uint32_t *kbd_cnt,
                    uint32_t *mouse_cnt, uint32_t *msc_cnt);

/* Class drivers */
bool usb_hub_attach(struct usb_device *dev, const struct usb_iface_info *iface);
void usb_hub_detach(struct usb_device *dev);
void usb_hub_poll_all(void);

bool usb_hid_attach(struct usb_device *dev, const struct usb_iface_info *iface);
void usb_hid_detach(struct usb_device *dev);
void usb_hid_counts(uint32_t *kbd_cnt, uint32_t *mouse_cnt);

bool usb_msc_attach(struct usb_device *dev, const struct usb_iface_info *iface);
void usb_msc_detach(struct usb_device *dev);
uint32_t usb_msc_count(void);

#endif
