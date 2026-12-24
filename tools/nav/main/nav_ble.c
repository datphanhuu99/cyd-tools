/* nav_ble: NimBLE peripheral "CYD-Nav". Callback RX chỉ chép gói vào hàng đợi; task "navrx" ghép + xử lý. */
#include <string.h>
#include "esp_bt.h"
#include "esp_log.h"
#include "esp_nimble_hci.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "nav.h"

static const char *TAG = "navble";

/* 6e9a000X-5c1d-4f2b-9a3e-7c0d1a2b3c4d (byte little-endian) */
#define NAV_UUID(b) BLE_UUID128_INIT(0x4d, 0x3c, 0x2b, 0x1a, 0x0d, 0x7c, 0x3e, 0x9a, 0x2b, 0x4f, 0x1d, 0x5c, b, 0x00, 0x9a, 0x6e)
static const ble_uuid128_t SVC_UUID = NAV_UUID(0x01);
static const ble_uuid128_t RX_UUID = NAV_UUID(0x02);
static const ble_uuid128_t TX_UUID = NAV_UUID(0x03);

#define QLEN 24
typedef struct { uint16_t n; uint8_t d[NAV_PKT_MAX]; } pkt_t;
static QueueHandle_t s_q;
static volatile uint32_t s_drops;

static uint8_t s_own_addr;
static uint16_t s_tx_handle;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_sub;
static volatile nav_ble_state_t s_state = NAV_BLE_OFF;
static uint8_t s_tx_seq;

static void advertise(void);

nav_ble_state_t nav_ble_state(void) { return s_state; }

bool nav_ble_inject(const uint8_t *p, int n)
{
    pkt_t k;
    if (n > NAV_PKT_MAX) return false;
    k.n = n;
    memcpy(k.d, p, n);
    return xQueueSend(s_q, &k, pdMS_TO_TICKS(200)) == pdTRUE;
}

void nav_send(uint8_t type, const uint8_t *body, int len)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !s_sub || len > 200) return;
    uint8_t b[208];
    b[0] = __atomic_fetch_add(&s_tx_seq, 1, __ATOMIC_RELAXED);
    b[1] = 3; /* gói đầu + cuối */
    b[2] = type;
    memcpy(b + 3, body, len);
    struct os_mbuf *om = ble_hs_mbuf_from_flat(b, len + 3);
    if (om && ble_gattc_notify_custom(s_conn, s_tx_handle, om) != 0) ESP_LOGW(TAG, "notify fail");
}

void nav_send_hello(void)
{
    uint16_t z = nav_ui_zoom();
    uint8_t b[7] = {1, 320 & 0xff, 320 >> 8, 240, 0, z & 0xff, z >> 8};
    nav_send(NAV_HELLO, b, sizeof b);
}

void nav_send_zoom(void)
{
    uint16_t z = nav_ui_zoom();
    uint8_t b[2] = {z & 0xff, z >> 8};
    nav_send(NAV_ZOOM, b, sizeof b);
}

static int rx_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    pkt_t k;
    uint16_t n = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, k.d, sizeof k.d, &n) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    k.n = n;
    if (xQueueSend(s_q, &k, 0) != pdTRUE) s_drops++;
    return 0;
}

static int tx_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SVC_UUID.u,
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {.uuid = &RX_UUID.u, .access_cb = rx_access, .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE},
                {.uuid = &TX_UUID.u, .access_cb = tx_access, .val_handle = &s_tx_handle, .flags = BLE_GATT_CHR_F_NOTIFY},
                {0},
            },
    },
    {0},
};

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            s_sub = false;
            s_state = NAV_BLE_CONN;
            ESP_LOGI(TAG, "connected");
        } else {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected (reason 0x%x)", ev->disconnect.reason);
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_sub = false;
        nav_proto_link_lost();
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_tx_handle) {
            s_sub = ev->subscribe.cur_notify;
            s_state = s_sub ? NAV_BLE_READY : NAV_BLE_CONN;
            ESP_LOGI(TAG, "tx notify %s", s_sub ? "on" : "off");
            if (s_sub) nav_send_hello();
        }
        break;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "mtu %u", ev->mtu.value);
        break;
    default: break;
    }
    return 0;
}

static void advertise(void)
{
    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.name = (uint8_t *)"CYD-Nav";
    f.name_len = 7;
    f.name_is_complete = 1;
    f.uuids128 = (ble_uuid128_t *)&SVC_UUID;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc) ESP_LOGE(TAG, "adv fields %d", rc);
    struct ble_gap_adv_params ap = {0};
    ap.conn_mode = BLE_GAP_CONN_MODE_UND;
    ap.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(s_own_addr, NULL, BLE_HS_FOREVER, &ap, gap_event, NULL);
    if (rc && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "adv start %d", rc);
    else {
        s_state = NAV_BLE_ADV;
        ESP_LOGI(TAG, "advertising CYD-Nav");
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr);
    advertise();
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void rx_task(void *arg)
{
    static pkt_t k;
    uint32_t drops = 0;
    for (;;) {
        if (xQueueReceive(s_q, &k, portMAX_DELAY) == pdTRUE) nav_proto_packet(k.d, k.n);
        if (s_drops != drops) {
            drops = s_drops;
            ESP_LOGW(TAG, "rx queue full, %u pkts dropped", drops);
        }
    }
}

void nav_ble_start(void)
{
    s_q = xQueueCreate(QLEN, sizeof(pkt_t));
    xTaskCreatePinnedToCore(rx_task, "navrx", 4096, NULL, 5, NULL, 0);
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));
    ESP_ERROR_CHECK(esp_nimble_hci_and_controller_init());
    nimble_port_init();
    ble_hs_cfg.sync_cb = on_sync;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_svcs));
    ble_svc_gap_device_name_set("CYD-Nav");
    ble_att_set_preferred_mtu(247);
    nimble_port_freertos_init(host_task);
}
