/*
 * usb_host_net.c — USB-host network transport for the wired GoPro link.
 *
 * See usb_host_net.h.  Lifted from the wired proof-of-concept (git aa4e7d7)
 * and reshaped into a component with a wifi_manager-style link callback.
 */

#include <string.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "lwip/ip4_addr.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "usbh_core.h"

#include "usb_host_net.h"

static const char *TAG = "usb_host_net";

/* GoPro USB-network convention: the camera runs a DHCP server and reserves
 * the .51 host in the same /24 it leases to us.  We derive the camera IP from
 * our assigned address by replacing the last octet (docs/wired-variant-followup.md). */
#define GOPRO_LAST_OCTET 51

/* CherryUSB bus id for our single host controller (matches usbh_initialize). */
#define USB_BUSID 0

/* ---- Recovery watchdog tunables -----------------------------------------
 * After a *brief* host absence (OTA flash + reboot) the GoPro's internal hub
 * re-enumerates but its RNDIS network function never re-presents, so we get a
 * hub with no camera behind it and the link never comes up.  The camera only
 * clears that stale gadget state on a real VBUS drop (or a multi-minute idle).
 *
 * The watchdog detects "no camera link within a timeout" and cycles the whole
 * CherryUSB stack: usbh_deinitialize() drops the ESP32 root-port VBUS (via
 * dwc2_drivebus(bus,0)) and frees the ISR/PHY, and usbh_initialize() re-powers
 * and re-enumerates from scratch — reproducing the "VBUS drop" cure
 * automatically.  See memory project_wired_vbus_control. */
#define WATCHDOG_BASE_MS     8000   /* good-case link-up is ~5.5 s; add margin */
#define WATCHDOG_MAX_MS      32000  /* backoff cap between cycle attempts */
#define WATCHDOG_STACK       3072
#define WATCHDOG_PRIO        4

static usb_host_net_link_cb_t s_on_link;
static volatile uint32_t      s_camera_ip;   /* network byte order; 0 when down */
static volatile bool          s_up;
static SemaphoreHandle_t      s_linkup_sem;   /* given by on_got_ip on link up */

/* ---- Diagnostics --------------------------------------------------------- */

static const char *event_name(uint8_t event)
{
    switch (event) {
    case USBH_EVENT_DEVICE_RESET:          return "DEVICE_RESET";
    case USBH_EVENT_DEVICE_CONNECTED:      return "DEVICE_CONNECTED";
    case USBH_EVENT_DEVICE_DISCONNECTED:   return "DEVICE_DISCONNECTED";
    case USBH_EVENT_DEVICE_CONFIGURED:     return "DEVICE_CONFIGURED";
    case USBH_EVENT_INTERFACE_UNSUPPORTED: return "INTERFACE_UNSUPPORTED";
    case USBH_EVENT_INTERFACE_START:       return "INTERFACE_START";
    case USBH_EVENT_INTERFACE_STOP:        return "INTERFACE_STOP";
    case USBH_EVENT_INIT:                  return "INIT";
    case USBH_EVENT_DEINIT:                return "DEINIT";
    case USBH_EVENT_ERROR:                 return "ERROR";
    default:                               return "?";
    }
}

static void dump_hubport(uint8_t busid, uint8_t hub_index, uint8_t hub_port)
{
    struct usbh_hubport *hport = usbh_find_hubport(busid, hub_index, hub_port);
    if (!hport || !hport->connected) {
        ESP_LOGW(TAG, "hubport %u/%u not connected", hub_index, hub_port);
        return;
    }

    const struct usb_device_descriptor *dd = &hport->device_desc;
    ESP_LOGI(TAG, "--- Device on bus %u hub %u port %u (addr %u, speed %u) ---",
             busid, hub_index, hub_port, hport->dev_addr, hport->speed);
    ESP_LOGI(TAG, "  VID:PID         = 0x%04x:0x%04x", dd->idVendor, dd->idProduct);
    ESP_LOGI(TAG, "  class/sub/proto = 0x%02x / 0x%02x / 0x%02x",
             dd->bDeviceClass, dd->bDeviceSubClass, dd->bDeviceProtocol);
    ESP_LOGI(TAG, "  Product         = %s", hport->iProduct ? hport->iProduct : "(none)");
    ESP_LOGI(TAG, "  bNumInterfaces  = %u", hport->config.config_desc.bNumInterfaces);
}

/* ---- Link state transitions ---------------------------------------------- */

static void set_link_down(void)
{
    if (!s_up && s_camera_ip == 0) {
        return;   /* already down */
    }
    s_up        = false;
    s_camera_ip = 0;
    ESP_LOGI(TAG, "camera link DOWN");
    if (s_on_link) {
        s_on_link(false, 0);
    }
}

/* ---- USB host event handler ---------------------------------------------- */

static void on_usb_event(uint8_t busid, uint8_t hub_index, uint8_t hub_port,
                         uint8_t intf, uint8_t event)
{
    ESP_LOGI(TAG, "usb event=%s bus=%u hub=%u port=%u intf=%u",
             event_name(event), busid, hub_index, hub_port, intf);

    switch (event) {
    case USBH_EVENT_DEVICE_CONFIGURED:
        dump_hubport(busid, hub_index, hub_port);
        /* The CDC-NCM/RNDIS class driver brings up the esp_netif + DHCP
         * client from here; link "up" is signalled later on IP_EVENT_ETH_GOT_IP. */
        break;
    case USBH_EVENT_DEVICE_DISCONNECTED:
        set_link_down();
        break;
    default:
        break;
    }
}

/* ---- IP event handler ---------------------------------------------------- */

static void on_got_ip(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg; (void)base; (void)event_id;
    ip_event_got_ip_t *evt = (ip_event_got_ip_t *)event_data;
    const esp_netif_ip_info_t *ip = &evt->ip_info;

    /* Derive the camera IP: same /24, last octet = 51. */
    uint32_t self_be  = ip->ip.addr;            /* already network byte order */
    uint32_t mask_be  = htonl(0xFFFFFF00);
    uint32_t gopro_be = (self_be & mask_be) | htonl(GOPRO_LAST_OCTET);

    ip4_addr_t gopro_addr = { .addr = gopro_be };
    ESP_LOGI(TAG, "USB netif %s got IP " IPSTR " — camera at " IPSTR,
             esp_netif_get_ifkey(evt->esp_netif), IP2STR(&ip->ip), IP2STR(&gopro_addr));

    s_camera_ip = gopro_be;
    s_up        = true;
    if (s_linkup_sem) {
        xSemaphoreGive(s_linkup_sem);   /* wake the recovery watchdog */
    }
    if (s_on_link) {
        s_on_link(true, gopro_be);
    }
}

/* ---- Recovery watchdog --------------------------------------------------- */

/*
 * Tear down and re-bring-up the CherryUSB host stack.  usbh_deinitialize()
 * stops the hub thread, releases all ports and calls usb_hc_deinit(), which
 * drops the ESP32 root-port VBUS (dwc2_drivebus(bus,0)) and frees the dwc2 ISR
 * + USB PHY; usbh_initialize() re-powers VBUS and re-enumerates.
 *
 * HARDWARE NOTE (see memory project_wired_vbus_control): this only resets the
 * camera when the ESP32 actually supplies its VBUS.  On the bench the camera is
 * fed by an external powered hub, so this software cycle cannot drop camera
 * power and may not recover it.  The final battery-less design must give the
 * ESP32 a way to hard-kill GoPro VBUS (GPIO load switch) under INDEPENDENT
 * control logic — deliberately NOT wired into this watchdog.
 */
static void usb_stack_cycle(void)
{
    ESP_LOGW(TAG, "no camera link — cycling USB host stack (drops root VBUS)");
    usbh_deinitialize(USB_BUSID);
    usbh_initialize(USB_BUSID, ESP_USBH_BASE, on_usb_event);
}

static void recovery_task(void *arg)
{
    (void)arg;
    while (1) {
        /* Phase 1: wait for a camera link, cycling the stack on each timeout
         * with exponential backoff.  The first wait gives CherryUSB time to
         * auto-enumerate a normal (re)connect before we force a cycle. */
        uint32_t wait_ms = WATCHDOG_BASE_MS;
        while (!s_up) {
            if (xSemaphoreTake(s_linkup_sem, pdMS_TO_TICKS(wait_ms)) == pdTRUE) {
                break;   /* link came up */
            }
            if (s_up) break;   /* raced with on_got_ip */
            usb_stack_cycle();
            wait_ms = (wait_ms >= WATCHDOG_MAX_MS / 2) ? WATCHDOG_MAX_MS
                                                       : wait_ms * 2;
        }

        ESP_LOGI(TAG, "camera link established — watchdog idle");

        /* Phase 2: link is up; idle until it drops, then resume Phase 1 (with a
         * fresh base timeout so a clean replug recovers without a forced cycle). */
        while (s_up) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        /* Drain any stale give left over from the link we just lost. */
        xSemaphoreTake(s_linkup_sem, 0);
        ESP_LOGW(TAG, "camera link lost — watchdog re-armed");
    }
}

/* ---- Public API ---------------------------------------------------------- */

void usb_host_net_init(usb_host_net_link_cb_t on_link)
{
    s_on_link   = on_link;
    s_camera_ip = 0;
    s_up        = false;

    /* CherryUSB's CDC-NCM/RNDIS host class creates an "eth"-type esp_netif, so
     * the camera's DHCP lease surfaces as IP_EVENT_ETH_GOT_IP. */
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP,
                                               on_got_ip, NULL));

    usbh_initialize(USB_BUSID, ESP_USBH_BASE, on_usb_event);
    ESP_LOGI(TAG, "USB host initialized — waiting for camera");

    /* Recovery watchdog: forces a stack cycle if the camera never enumerates a
     * usable link (the brief-host-bounce stale-gadget case).  Created last so
     * the host stack and IP handler are already live. */
    s_linkup_sem = xSemaphoreCreateBinary();
    configASSERT(s_linkup_sem);
    BaseType_t ok = xTaskCreate(recovery_task, "usbnet_wd", WATCHDOG_STACK,
                                NULL, WATCHDOG_PRIO, NULL);
    configASSERT(ok == pdPASS);
}

bool usb_host_net_is_up(void)
{
    return s_up;
}

uint32_t usb_host_net_camera_ip(void)
{
    return s_camera_ip;
}
