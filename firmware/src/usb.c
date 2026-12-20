/*
 * usb.c - Full-speed USB device on the AT89C5131A USB controller, written
 * from the datasheet (doc 4338F, "USB Controller"). Polled from the main
 * loop; no USB interrupts.
 *
 * Endpoints: 0 control (32-byte FIFO), 1 interrupt IN, 2 interrupt OUT
 * (32-byte FIFOs, 16-byte packets). One configuration with one HID interface
 * and a vendor-defined report descriptor: input report ID 0xAA and output
 * report ID 0xBB, 15 bytes each, so every interrupt packet is the 16 bytes of
 * the panel protocol (the report ID is the protocol's first byte).
 *
 * Control transfers are handled synchronously: each stage waits for the
 * controller, giving up after CTRL_TIMEOUT_MS, on a USB reset or when the host
 * starts a new SETUP. Three stages at most take 600 ms, well inside the
 * watchdog's 1 s.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "usb.h"

#include "config.h"
#include "hw.h"
#include "log.h"
#include "reports.h"
#include "tick.h"

#define EP0_SIZE 32u
#define EP_IN 1u
#define EP_OUT 2u
#define CTRL_TIMEOUT_MS 200u
/* Detached at start-up, so the host enumerates us fresh (USB 2.0: > 2.5 us;
 * hosts debounce for 100 ms, 50 ms is plenty to be seen). */
#define START_DETACH_MS 50u
#define ALL_ENDPOINTS 0x7Fu
#define STRING_COUNT 3u

/* bmRequestType fields */
#define TYPE_MASK 0x60u
#define TYPE_STANDARD 0x00u
#define TYPE_CLASS 0x20u
#define RECIPIENT_MASK 0x1Fu
#define RECIPIENT_IFACE 0x01u
#define RECIPIENT_EP 0x02u

/* Standard requests (USB 2.0 table 9-4) */
#define REQ_GET_STATUS 0x00u
#define REQ_CLEAR_FEATURE 0x01u
#define REQ_SET_FEATURE 0x03u
#define REQ_SET_ADDRESS 0x05u
#define REQ_GET_DESCRIPTOR 0x06u
#define REQ_GET_CONFIGURATION 0x08u
#define REQ_SET_CONFIGURATION 0x09u
#define REQ_GET_INTERFACE 0x0Au
#define REQ_SET_INTERFACE 0x0Bu

/* HID class requests (HID 1.11, 7.2) */
#define HID_GET_REPORT 0x01u
#define HID_GET_IDLE 0x02u
#define HID_GET_PROTOCOL 0x03u
#define HID_SET_REPORT 0x09u
#define HID_SET_IDLE 0x0Au
#define HID_SET_PROTOCOL 0x0Bu

/* Descriptor types */
#define DESC_DEVICE 0x01u
#define DESC_CONFIG 0x02u
#define DESC_STRING 0x03u
#define DESC_HID 0x21u
#define DESC_HID_REPORT 0x22u

#define LO(value) ((uint8_t)((value) & 0xFFu))
/* Division, not a shift: some of these values are 8-bit constants (MISRA 12.2).
 */
#define HI(value) ((uint8_t)(((value) / 256u) & 0xFFu))

/* Lengths of descriptors built in other descriptors */
#define REPORT_DESC_LEN 38u
#define CONFIG_LEN (9u + 9u + 9u + 7u + 7u)
#define HID_DESC_OFS (9u + 9u)

/* ---- state ---- */

static FW_XDATA uint8_t g_setup[8]; /* the current SETUP packet */
static FW_XDATA uint8_t
    g_rx_buf[USB_PACKET]; /* a SET_REPORT waiting for usb_receive() */
static FW_XDATA uint8_t g_scratch[USB_PACKET]; /* control-transfer data */
static bool g_configured;
static bool g_in_busy;
static bool g_halt_in;
static bool g_halt_out;
static bool g_rx_full;
/* What ep0_send() is sending: raw bytes, or an ASCII string as a string
 * descriptor. */
static const uint8_t *g_source;
static bool g_source_is_string;
static uint8_t g_source_length;

#define REQUEST_TYPE (g_setup[0])
#define REQUEST (g_setup[1])
#define VALUE_LOW (g_setup[2])
#define VALUE_HIGH (g_setup[3])
#define INDEX_LOW (g_setup[4])
#define LENGTH_LOW (g_setup[6])
#define LENGTH_HIGH (g_setup[7])

static void bus_reset(void);
static void ep_reset(uint8_t mask);
static void handle_bus_events(void);
static void handle_ep0(void);
static void handle_setup(void);
static void standard_request(void);
static void feature_request(bool set);
static void set_address(void);
static void get_descriptor(void);
static const uint8_t *device_descriptor(uint8_t *length);
static const uint8_t *config_descriptor(uint8_t *length);
static const uint8_t *report_descriptor(uint8_t *length);
static void send_string(uint8_t index);
static void set_configuration(uint8_t value);
static void set_interface(uint8_t alternate);
static void endpoint_halt(bool set);
static void get_status(void);
static void class_request(void);
static void hid_get_report(void);
static void hid_set_report(void);
static bool read_out_packet(uint8_t *packet);
static void ep0_send(const uint8_t *source, uint8_t length, bool is_string);
static uint8_t ep0_write_packet(uint8_t start, uint8_t length);
static uint8_t descriptor_byte(uint8_t index);
static bool ep0_in_packet(void);
static void ep0_status_out(void);
static bool ep0_ack(void);
static void ep0_stall(void);
static bool ep0_wait(uint8_t mask);
static uint8_t request_length(void);
static uint8_t string_length(const char *text);

/* ---- public ---- */

/**
 * usb_init() - Start the 48 MHz USB clock and the USB controller.
 *
 * Starts with a short simulated unplug, so the host enumerates this firmware
 * afresh after any restart: after a watchdog reset the host would otherwise
 * keep addressing a device that has lost its address and configuration.
 *
 * Side effects: programs and enables the PLL (waits for lock); detaches from
 * the bus for START_DETACH_MS (tick_init() must have run, interrupts on);
 * enables the controller; resets the device state to "address 0,
 * unconfigured".
 */
void usb_init(void)
{
    PLLDIV = PLLDIV_24MHZ;
    PLLCON |= PLLEN;
    while ((PLLCON & PLOCK) == 0u)
    {
        /* wait for the PLL to lock */
    }
    USBCON = DETACH;
    tick_wait_ms(START_DETACH_MS);
    USBCON = USBE;
    bus_reset();
}

/**
 * usb_poll() - Handle whatever the USB controller has for us; call often.
 *
 * Side effects: bus reset/suspend handling, control transfers on endpoint 0
 * (which may wait up to CTRL_TIMEOUT_MS per stage), IN endpoint completion.
 */
void usb_poll(void)
{
    handle_bus_events();
    handle_ep0();
    if (!g_configured)
    {
        return;
    }
    UEPNUM = EP_IN;
    if ((UEPSTAX & TXCMP) != 0u)
    {
        UEPSTAX &= (uint8_t)~TXCMP;
        g_in_busy = false;
    }
}

/**
 * usb_configured() - Whether the host has selected configuration 1.
 *
 * Side effects: none.
 *
 * Return: true when configured.
 */
bool usb_configured(void)
{
    return g_configured;
}

/**
 * usb_receive() - Take the next 16-byte packet from the host: a HID
 * SET_REPORT received on endpoint 0, else one from the OUT endpoint.
 * @packet: buffer of USB_PACKET bytes.
 *
 * Side effects: releases the OUT endpoint's FIFO for the next packet.
 *
 * Return: true if a full 16-byte packet was copied to @packet.
 */
bool usb_receive(uint8_t *packet)
{
    if (g_rx_full)
    {
        for (uint8_t index = 0u; index < USB_PACKET; index++)
        {
            packet[index] = g_rx_buf[index];
        }
        g_rx_full = false;
        return true;
    }
    if (!g_configured || g_halt_out)
    {
        return false;
    }
    return read_out_packet(packet);
}

/**
 * usb_can_send() - Whether the IN endpoint can take a packet now.
 *
 * Side effects: none.
 *
 * Return: true if configured, not halted and the previous packet was sent.
 */
bool usb_can_send(void)
{
    return g_configured && !g_in_busy && !g_halt_in;
}

/**
 * usb_send() - Hand a 16-byte packet to the IN endpoint (check usb_can_send()).
 * @packet: USB_PACKET bytes.
 *
 * Side effects: fills the endpoint FIFO and marks it ready.
 */
void usb_send(const uint8_t *packet)
{
    uint8_t index;

    UEPNUM = EP_IN;
    for (index = 0u; index < USB_PACKET; index++)
    {
        UEPDATX = packet[index];
    }
    UEPSTAX |= TXRDY;
    g_in_busy = true;
}

/**
 * usb_detach() - Simulate an unplug: the host sees the device go away.
 *
 * Side effects: sets USBCON.DETACH (D+ pull-up off).
 */
void usb_detach(void)
{
    USBCON |= DETACH;
}

/**
 * usb_off() - Switch the controller and the PLL off, as after a reset.
 *
 * Side effects: clears USBCON (which also attaches again) and PLLCON.
 */
void usb_off(void)
{
    USBCON = 0u;
    PLLCON = 0u;
}

/* ---- bus and endpoint 0 ---- */

/**
 * bus_reset() - After a reset (power-up or USB bus reset): address 0,
 * unconfigured, only endpoint 0.
 *
 * Side effects: writes the USB address and endpoint registers; clears the
 * module state.
 */
static void bus_reset(void)
{
    g_configured = false;
    g_in_busy = false;
    g_halt_in = false;
    g_halt_out = false;
    g_rx_full = false;
    USBCON &= (uint8_t) ~(CONFG | FADDEN);
    UEPNUM = EP_IN;
    UEPCONX = 0u;
    UEPNUM = EP_OUT;
    UEPCONX = 0u;
    UEPNUM = 0u;
    UEPCONX = EPCON_CONTROL;
    ep_reset(ALL_ENDPOINTS);
    USBADDR = FEN;
}

/**
 * ep_reset() - Reset endpoint FIFOs and data toggles.
 * @mask: bit n for endpoint n.
 *
 * Side effects: pulses UEPRST.
 */
static void ep_reset(uint8_t mask)
{
    UEPRST = mask;
    UEPRST = 0u;
}

/**
 * handle_bus_events() - USB bus reset, suspend and resume.
 *
 * Suspend is only acknowledged: the panel stays powered (the LCD needs it).
 *
 * Side effects: may reset the device state; clears the interrupt flags.
 */
static void handle_bus_events(void)
{
    if ((USBINT & EORINT) != 0u)
    {
        USBINT &= (uint8_t)~EORINT;
        LOG_EVENT(LOG_USB_RESET, 0u, 0u);
        bus_reset();
    }
    if ((USBINT & (SPINT | WUPCPU)) != 0u)
    {
        USBINT &= (uint8_t) ~(SPINT | WUPCPU);
    }
}

/**
 * handle_ep0() - Endpoint 0: a sent STALL, a new SETUP, or a stray OUT.
 *
 * Side effects: may run a whole control transfer.
 */
static void handle_ep0(void)
{
    uint8_t status;

    UEPNUM = 0u;
    status = UEPSTAX;
    if ((status & STLCRC) != 0u)
    {
        UEPSTAX &= (uint8_t) ~(STALLRQ | STLCRC); /* a STALL was sent */
    }
    if ((status & RXSETUP) != 0u)
    {
        handle_setup();
    }
    else if ((status & RXOUTB0) != 0u)
    {
        UEPSTAX &= (uint8_t)~RXOUTB0; /* e.g. a late status stage */
    }
    else
    {
        /* nothing to do */
    }
}

/**
 * handle_setup() - Read a SETUP packet and route it by request type.
 *
 * Side effects: frees the endpoint 0 FIFO; runs the request.
 */
static void handle_setup(void)
{
    uint8_t index;

    UEPNUM = 0u;
    for (index = 0u; index < 8u; index++)
    {
        g_setup[index] = UEPDATX;
    }
    UEPSTAX &= (uint8_t)~RXSETUP;

    if ((REQUEST_TYPE & TYPE_MASK) == TYPE_CLASS)
    {
        class_request();
    }
    else if ((REQUEST_TYPE & TYPE_MASK) == TYPE_STANDARD)
    {
        standard_request();
    }
    else
    {
        ep0_stall(); /* vendor requests: none */
    }
}

/**
 * standard_request() - The USB standard requests this device supports.
 *
 * Side effects: see the request handlers; anything else is stalled.
 */
static void standard_request(void)
{
    static uint8_t one_byte;

    switch (REQUEST)
    {
    case REQ_GET_STATUS:
        get_status();
        break;
    case REQ_CLEAR_FEATURE:
    case REQ_SET_FEATURE:
        feature_request(REQUEST == REQ_SET_FEATURE);
        break;
    case REQ_SET_ADDRESS:
        set_address();
        break;
    case REQ_GET_DESCRIPTOR:
        get_descriptor();
        break;
    case REQ_GET_CONFIGURATION:
    case REQ_GET_INTERFACE:
        one_byte =
            ((REQUEST == REQ_GET_CONFIGURATION) && g_configured) ? 1u : 0u;
        ep0_send(&one_byte, 1u, false);
        break;
    case REQ_SET_CONFIGURATION:
        set_configuration(VALUE_LOW);
        break;
    case REQ_SET_INTERFACE:
        set_interface(VALUE_LOW);
        break;
    default:
        ep0_stall();
        break;
    }
}

/**
 * feature_request() - SET_FEATURE / CLEAR_FEATURE.
 * @set: true for SET_FEATURE.
 *
 * Endpoint halt is supported; device remote wakeup is accepted and ignored.
 *
 * Side effects: see endpoint_halt(); otherwise one status stage.
 */
static void feature_request(bool set)
{
    if ((REQUEST_TYPE & RECIPIENT_MASK) == RECIPIENT_EP)
    {
        endpoint_halt(set);
        return;
    }
    (void)ep0_ack();
}

/**
 * set_address() - SET_ADDRESS, taking effect after the status stage.
 *
 * Side effects: writes USBADDR and USBCON.FADDEN.
 */
static void set_address(void)
{
    uint8_t address = (uint8_t)(VALUE_LOW & 0x7Fu);

    if (!ep0_ack())
    {
        return;
    }
    USBADDR = (uint8_t)(FEN | address);
    if (address != 0u)
    {
        USBCON |= FADDEN;
    }
    else
    {
        USBCON &= (uint8_t)~FADDEN;
    }
}

/**
 * get_descriptor() - GET_DESCRIPTOR: device, configuration, strings, HID and
 * HID report descriptors. Anything else (e.g. the device qualifier of a
 * high-speed device) is stalled: this is a full-speed-only device.
 *
 * Side effects: one control read.
 */
static void get_descriptor(void)
{
    const uint8_t *descriptor;
    uint8_t length;

    switch (VALUE_HIGH)
    {
    case DESC_DEVICE:
        descriptor = device_descriptor(&length);
        ep0_send(descriptor, length, false);
        break;
    case DESC_CONFIG:
        descriptor = config_descriptor(&length);
        ep0_send(descriptor, length, false);
        break;
    case DESC_STRING:
        send_string(VALUE_LOW);
        break;
    case DESC_HID:
        descriptor = config_descriptor(&length);
        ep0_send(&descriptor[HID_DESC_OFS], 9u, false);
        break;
    case DESC_HID_REPORT:
        descriptor = report_descriptor(&length);
        ep0_send(descriptor, length, false);
        break;
    default:
        ep0_stall();
        break;
    }
}

/**
 * device_descriptor() - The device descriptor.
 * @length: set to its length.
 *
 * Side effects: none.
 *
 * Return: the descriptor (in flash).
 */
static const uint8_t *device_descriptor(uint8_t *length)
{
    static FW_CODE const uint8_t descriptor[] = {
        18u,
        DESC_DEVICE,
        0x10u,
        0x01u, /* bcdUSB 1.10 */
        0u,
        0u,
        0u, /* class in the interface */
        EP0_SIZE,
        LO(USB_VID),
        HI(USB_VID),
        LO(USB_PID),
        HI(USB_PID),
        LO(USB_BCD_DEVICE),
        HI(USB_BCD_DEVICE),
        1u,
        2u,
        3u, /* manufacturer, product, serial strings */
        1u  /* configurations */
    };

    *length = (uint8_t)sizeof(descriptor);
    return descriptor;
}

/**
 * config_descriptor() - The configuration descriptor with its interface,
 * HID and endpoint descriptors.
 * @length: set to its total length.
 *
 * Side effects: none.
 *
 * Return: the descriptor (in flash).
 */
static const uint8_t *config_descriptor(uint8_t *length)
{
    static FW_CODE const uint8_t descriptor[CONFIG_LEN] = {
        9u, DESC_CONFIG, LO(CONFIG_LEN), HI(CONFIG_LEN), 1u, /* interfaces */
        1u,    /* bConfigurationValue */
        0u,    /* no string */
        0x80u, /* bus powered */
        50u,   /* 100 mA */
        /* interface 0: HID, no boot protocol */
        9u, 0x04u, 0u, 0u, 2u, 0x03u, 0u, 0u, 0u,
        /* HID 1.11, one report descriptor */
        9u, DESC_HID, 0x11u, 0x01u, 0u, 1u, DESC_HID_REPORT, REPORT_DESC_LEN,
        0u,
        /* endpoint 0x81: interrupt IN, 16 bytes, 1 ms */
        7u, 0x05u, 0x80u | EP_IN, 0x03u, USB_PACKET, 0u, 1u,
        /* endpoint 0x02: interrupt OUT, 16 bytes, 1 ms */
        7u, 0x05u, EP_OUT, 0x03u, USB_PACKET, 0u, 1u};

    *length = (uint8_t)sizeof(descriptor);
    return descriptor;
}

/**
 * report_descriptor() - The HID report descriptor: vendor-defined input
 * report 0xAA and output report 0xBB, 15 bytes each.
 * @length: set to its length (REPORT_DESC_LEN).
 *
 * Side effects: none.
 *
 * Return: the descriptor (in flash).
 */
static const uint8_t *report_descriptor(uint8_t *length)
{
    static FW_CODE const uint8_t descriptor[REPORT_DESC_LEN] = {
        0x06u, 0x00u, 0xFFu, /* Usage Page (vendor 0xFF00) */
        0x09u, 0x01u,        /* Usage (1) */
        0xA1u, 0x01u,        /* Collection (Application) */
        0x85u, 0xAAu,        /*   Report ID 0xAA: panel -> host */
        0x09u, 0x01u,        /*   Usage (1) */
        0x15u, 0x00u,        /*   Logical Minimum (0) */
        0x26u, 0xFFu, 0x00u, /*   Logical Maximum (255) */
        0x75u, 0x08u,        /*   Report Size (8) */
        0x95u, 0x0Fu,        /*   Report Count (15) */
        0x81u, 0x02u,        /*   Input (Data, Variable, Absolute) */
        0x85u, 0xBBu,        /*   Report ID 0xBB: host -> panel */
        0x09u, 0x01u,        /*   Usage (1) */
        0x15u, 0x00u,        /*   Logical Minimum (0) */
        0x26u, 0xFFu, 0x00u, /*   Logical Maximum (255) */
        0x75u, 0x08u,        /*   Report Size (8) */
        0x95u, 0x0Fu,        /*   Report Count (15) */
        0x91u, 0x02u,        /*   Output (Data, Variable, Absolute) */
        0xC0u                /* End Collection */
    };

    *length = (uint8_t)sizeof(descriptor);
    return descriptor;
}

/**
 * send_string() - A string descriptor: 0 is the language list, 1-3 the
 * manufacturer, product and serial.
 * @index: the descriptor index.
 *
 * Side effects: one control read, or a stall for an unknown index.
 */
static void send_string(uint8_t index)
{
    static FW_CODE const uint8_t languages[] = {4u, DESC_STRING, 0x09u, 0x04u};
    static FW_CODE const char *FW_CODE const strings[STRING_COUNT] = {
        USB_MANUFACTURER, USB_PRODUCT, USB_SERIAL};
    const char *text;

    if (index == 0u)
    {
        ep0_send(languages, (uint8_t)sizeof(languages),
                 false); /* English (US) */
        return;
    }
    if (index > STRING_COUNT)
    {
        ep0_stall();
        return;
    }
    text = strings[index - 1u];
    ep0_send((const uint8_t *)text, (uint8_t)(2u + (2u * string_length(text))),
             true);
}

/**
 * set_configuration() - SET_CONFIGURATION 0 or 1.
 * @value: the configuration; other values are stalled.
 *
 * Side effects: enables (1) or disables (0) endpoints 1 and 2 and resets
 * them; sets or clears USBCON.CONFG.
 */
static void set_configuration(uint8_t value)
{
    if (value > 1u)
    {
        ep0_stall();
        return;
    }
    g_configured = false;
    USBCON &= (uint8_t)~CONFG;
    UEPNUM = EP_IN;
    UEPCONX = (value != 0u) ? EPCON_INT_IN : 0u;
    UEPNUM = EP_OUT;
    UEPCONX = (value != 0u) ? EPCON_INT_OUT : 0u;
    ep_reset((uint8_t)((1u << EP_IN) | (1u << EP_OUT)));
    g_in_busy = false;
    g_halt_in = false;
    g_halt_out = false;
    if (value != 0u)
    {
        USBCON |= CONFG;
        g_configured = true;
    }
    LOG_EVENT(LOG_CONFIGURED, value, 0u);
    (void)ep0_ack();
}

/**
 * set_interface() - SET_INTERFACE: only alternate setting 0 exists.
 * @alternate: the requested alternate setting.
 *
 * Side effects: one status stage, or a stall for any other setting.
 */
static void set_interface(uint8_t alternate)
{
    if (alternate != 0u)
    {
        ep0_stall();
        return;
    }
    (void)ep0_ack();
}

/**
 * endpoint_halt() - SET_FEATURE / CLEAR_FEATURE (ENDPOINT_HALT) on 0x81 or
 * 0x02.
 * @set: true to halt, false to clear the halt.
 *
 * Side effects: stalls or un-stalls the endpoint; clearing resets its data
 * toggle (datasheet: required after a clear halt).
 */
static void endpoint_halt(bool set)
{
    uint8_t endpoint = (uint8_t)(INDEX_LOW & 0x7Fu);

    if ((VALUE_LOW != 0u) || !g_configured ||
        ((endpoint != EP_IN) && (endpoint != EP_OUT)))
    {
        ep0_stall();
        return;
    }
    UEPNUM = endpoint;
    if (set)
    {
        UEPSTAX |= STALLRQ;
    }
    else
    {
        UEPSTAX &= (uint8_t) ~(STALLRQ | STLCRC);
        ep_reset((uint8_t)(1u << endpoint));
        g_in_busy = false;
    }
    if (endpoint == EP_IN)
    {
        g_halt_in = set;
    }
    else
    {
        g_halt_out = set;
    }
    (void)ep0_ack();
}

/**
 * get_status() - GET_STATUS: device and interface 0, endpoint its halt state.
 *
 * Side effects: one control read.
 */
static void get_status(void)
{
    uint8_t endpoint = (uint8_t)(INDEX_LOW & 0x7Fu);
    bool halted = ((endpoint == EP_IN) && g_halt_in) ||
                  ((endpoint == EP_OUT) && g_halt_out);

    g_scratch[0] = 0u;
    g_scratch[1] = 0u;
    if (((REQUEST_TYPE & RECIPIENT_MASK) == RECIPIENT_EP) && halted)
    {
        g_scratch[0] = 1u;
    }
    ep0_send(g_scratch, 2u, false);
}

/**
 * class_request() - HID class requests to interface 0; others are stalled.
 *
 * Side effects: see the handlers.
 */
static void class_request(void)
{
    static uint8_t idle_rate;

    if (((REQUEST_TYPE & RECIPIENT_MASK) != RECIPIENT_IFACE) ||
        (INDEX_LOW != 0u))
    {
        ep0_stall();
        return;
    }
    switch (REQUEST)
    {
    case HID_GET_REPORT:
        hid_get_report();
        break;
    case HID_SET_REPORT:
        hid_set_report();
        break;
    case HID_SET_IDLE:
        idle_rate = VALUE_HIGH;
        (void)ep0_ack();
        break;
    case HID_GET_IDLE:
        ep0_send(&idle_rate, 1u, false);
        break;
    case HID_SET_PROTOCOL: /* only the report protocol exists: accept */
        (void)ep0_ack();
        break;
    case HID_GET_PROTOCOL:
        g_scratch[0] = 1u; /* report protocol */
        ep0_send(g_scratch, 1u, false);
        break;
    default:
        ep0_stall();
        break;
    }
}

/**
 * hid_get_report() - GET_REPORT: an empty input report (0xAA, zeros, checksum).
 *
 * Side effects: one control read.
 */
static void hid_get_report(void)
{
    uint8_t index;

    for (index = 0u; index < USB_PACKET; index++)
    {
        g_scratch[index] = 0u;
    }
    reports_seal(g_scratch); /* 0xAA first, checksum last */
    ep0_send(g_scratch, USB_PACKET, false);
}

/**
 * hid_set_report() - SET_REPORT: an output report sent through endpoint 0,
 * kept for usb_receive() (one at a time; a second is acknowledged and dropped).
 *
 * Side effects: reads endpoint 0's FIFO; one status stage.
 */
static void hid_set_report(void)
{
    uint8_t count;

    if ((LENGTH_HIGH != 0u) || (LENGTH_LOW == 0u) || (LENGTH_LOW > EP0_SIZE) ||
        !ep0_wait(RXOUTB0))
    {
        ep0_stall();
        return;
    }
    count = UBYCTLX;
    for (uint8_t index = 0u; index < count; index++)
    {
        /* Every byte is read: reading UEPDATX advances the FIFO. */
        if (!g_rx_full && (index < USB_PACKET))
        {
            g_rx_buf[index] = UEPDATX;
        }
        else
        {
            (void)UEPDATX;
        }
    }
    UEPSTAX &= (uint8_t)~RXOUTB0;
    g_rx_full = g_rx_full || (count == USB_PACKET);
    (void)ep0_ack();
}

/**
 * read_out_packet() - Copy a packet from the OUT endpoint, if one arrived.
 * @packet: buffer of USB_PACKET bytes.
 *
 * Side effects: reads the endpoint FIFO and frees it.
 *
 * Return: true if a full 16-byte packet was copied (shorter ones are dropped).
 */
static bool read_out_packet(uint8_t *packet)
{
    uint8_t count;

    UEPNUM = EP_OUT;
    if ((UEPSTAX & RXOUTB0) == 0u)
    {
        return false;
    }
    count = UBYCTLX;
    for (uint8_t index = 0u; index < count; index++)
    {
        /* Every byte is read: reading UEPDATX advances the FIFO. */
        if (index < USB_PACKET)
        {
            packet[index] = UEPDATX;
        }
        else
        {
            (void)UEPDATX;
        }
    }
    UEPSTAX &= (uint8_t)~RXOUTB0;
    return (count == USB_PACKET);
}

/* ---- endpoint 0 transfers ---- */

/**
 * ep0_send() - Data stage of a control read, then its status stage.
 * @source: the bytes, or (@is_string) an ASCII string.
 * @length: bytes to send in full (for a string: its descriptor length).
 * @is_string: send @source as a USB string descriptor (header + UTF-16LE).
 *
 * Sends at most wLength bytes, and a zero-length packet when the data ends on
 * a packet boundary short of wLength.
 *
 * Side effects: endpoint 0 transfers; logs LOG_CTRL_ABORT if the host gives up.
 */
static void ep0_send(const uint8_t *source, uint8_t length, bool is_string)
{
    uint8_t requested = request_length();
    uint8_t to_send = (length < requested) ? length : requested;
    uint8_t sent = 0u;
    bool more;

    g_source = source;
    g_source_is_string = is_string;
    g_source_length = length;
    UEPNUM = 0u;
    UEPSTAX |= EP_DIR;
    do
    {
        uint8_t chunk = ep0_write_packet(sent, to_send);

        if (!ep0_in_packet())
        {
            return;
        }
        sent = (uint8_t)(sent + chunk);
        more = (chunk == EP0_SIZE) &&
               !((sent == to_send) && (to_send == requested));
    } while (more);
    ep0_status_out();
}

/**
 * ep0_write_packet() - Fill endpoint 0's FIFO with the next packet.
 * @start: index of the first byte to send.
 * @length: total bytes of this data stage.
 *
 * Side effects: writes the FIFO.
 *
 * Return: bytes written (0 for a zero-length packet).
 */
static uint8_t ep0_write_packet(uint8_t start, uint8_t length)
{
    uint8_t count = (uint8_t)(length - start);
    uint8_t index;

    if (count > EP0_SIZE)
    {
        count = EP0_SIZE;
    }
    for (index = 0u; index < count; index++)
    {
        UEPDATX = descriptor_byte((uint8_t)(start + index));
    }
    return count;
}

/**
 * descriptor_byte() - Byte @index of what ep0_send() is sending.
 * @index: byte position.
 *
 * A string goes out as a string descriptor: bLength (the full length, even
 * when the host asks for less), type 3, then each character as UTF-16LE.
 *
 * Side effects: none.
 *
 * Return: the byte.
 */
static uint8_t descriptor_byte(uint8_t index)
{
    if (!g_source_is_string)
    {
        return g_source[index];
    }
    if (index == 0u)
    {
        return g_source_length;
    }
    if (index == 1u)
    {
        return DESC_STRING;
    }
    if ((index & 1u) != 0u)
    {
        return 0u; /* high byte of the UTF-16 character */
    }
    return g_source[(uint8_t)(index - 2u) >> 1];
}

/**
 * ep0_in_packet() - Send the filled FIFO as an IN packet and wait for it.
 *
 * Side effects: endpoint 0 status bits; on failure clears the data stage and
 * logs LOG_CTRL_ABORT.
 *
 * Return: true when the host acknowledged it.
 */
static bool ep0_in_packet(void)
{
    UEPSTAX |= TXRDY;
    if (ep0_wait(TXCMP))
    {
        UEPSTAX &= (uint8_t)~TXCMP;
        return true;
    }
    UEPNUM = 0u;
    UEPSTAX &= (uint8_t) ~(EP_DIR | TXRDY);
    LOG_EVENT(LOG_CTRL_ABORT, REQUEST, STAGE_DATA);
    return false;
}

/**
 * ep0_status_out() - Status stage of a control read: the host's OUT
 * zero-length packet.
 *
 * Side effects: endpoint 0 status bits; logs LOG_CTRL_ABORT on a timeout.
 */
static void ep0_status_out(void)
{
    UEPSTAX &= (uint8_t)~EP_DIR;
    if (ep0_wait(RXOUTB0))
    {
        UEPSTAX &= (uint8_t)~RXOUTB0;
        return;
    }
    LOG_EVENT(LOG_CTRL_ABORT, REQUEST, STAGE_STATUS);
}

/**
 * ep0_ack() - Status stage of a control write: an IN zero-length packet.
 *
 * Side effects: endpoint 0 status bits.
 *
 * Return: true when the host acknowledged it.
 */
static bool ep0_ack(void)
{
    UEPNUM = 0u;
    UEPSTAX |= TXRDY;
    if (!ep0_wait(TXCMP))
    {
        LOG_EVENT(LOG_CTRL_ABORT, REQUEST, STAGE_STATUS);
        return false;
    }
    UEPSTAX &= (uint8_t)~TXCMP;
    return true;
}

/**
 * ep0_stall() - Refuse the current request (STALL on endpoint 0).
 *
 * Side effects: sets STALLRQ (cleared once the STALL went out, in
 * handle_ep0()); logs LOG_STALL.
 */
static void ep0_stall(void)
{
    LOG_EVENT(LOG_STALL, REQUEST_TYPE, REQUEST);
    UEPNUM = 0u;
    UEPSTAX |= STALLRQ;
}

/**
 * ep0_wait() - Wait until one of the bits in @mask is set in endpoint 0's
 * status.
 * @mask: UEPSTAX bits.
 *
 * Side effects: polls the controller for up to CTRL_TIMEOUT_MS.
 *
 * Return: false if the transfer has to be abandoned: timeout, USB reset or a
 * new SETUP.
 */
static bool ep0_wait(uint8_t mask)
{
    uint16_t start = tick_ms();

    for (;;)
    {
        UEPNUM = 0u;
        if ((UEPSTAX & mask) != 0u)
        {
            return true;
        }
        if (((UEPSTAX & RXSETUP) != 0u) || ((USBINT & EORINT) != 0u) ||
            ((uint16_t)(tick_ms() - start) > CTRL_TIMEOUT_MS))
        {
            return false;
        }
    }
}

/**
 * request_length() - The SETUP packet's wLength, capped at 255 (no reply of
 * this device is longer).
 *
 * Side effects: none.
 *
 * Return: the length.
 */
static uint8_t request_length(void)
{
    return (LENGTH_HIGH != 0u) ? 0xFFu : LENGTH_LOW;
}

/**
 * string_length() - Length of a NUL-terminated string.
 * @text: the string.
 *
 * Side effects: none.
 *
 * Return: characters before the NUL (at most 255).
 */
static uint8_t string_length(const char *text)
{
    uint8_t count = 0u;

    while ((count < 0xFFu) && (text[count] != '\0'))
    {
        count++;
    }
    return count;
}
