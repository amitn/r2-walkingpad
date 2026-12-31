#include "pad_ble.h"

#include <string.h>
#include <strings.h>

#include "esp_log.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

#define UUID_SVC    0xFE00
#define UUID_NOTIFY 0xFE01
#define UUID_WRITE  0xFE02
#define UUID_CCCD   0x2902

#define CONNECT_TIMEOUT_MS 10000

static const char *TAG = "pad_ble";

static pad_ble_cb_t      s_cb;
static uint8_t           s_own_addr_type;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool     s_ready;           // subscribed
static uint16_t          s_svc_start, s_svc_end;
static uint16_t          s_notify_h, s_notify_end, s_write_h, s_cccd_h;
static uint8_t           s_write_props;

static int gap_event(struct ble_gap_event *e, void *arg);

static void emit(pad_ble_ev_t ev)
{
    pad_ble_msg_t m = { .ev = ev };
    s_cb(&m);
}

// Setup failed half way: drop the link. The disconnect event reports it.
static void give_up(const char *what, int rc)
{
    ESP_LOGW(TAG, "%s (%d)", what, rc);
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
}

// ---- scanning ----

static bool looks_like_pad(const char *name)
{
    return strncasecmp(name, "KS-", 3) == 0 || strncasecmp(name, "KINGSMITH", 9) == 0 ||
           strncasecmp(name, "R1 PRO", 6) == 0 || strcasestr(name, "WALKINGPAD") != NULL;
}

static void on_adv(const struct ble_gap_disc_desc *d)
{
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data) != 0) return;

    pad_ble_msg_t m = { .ev = PAD_BLE_FOUND };
    if (f.name != NULL) {
        size_t n = f.name_len < sizeof(m.name) - 1 ? f.name_len : sizeof(m.name) - 1;
        memcpy(m.name, f.name, n);
    }
    bool pad = looks_like_pad(m.name);
    for (int i = 0; i < f.num_uuids16; i++) pad |= ble_uuid_u16(&f.uuids16[i].u) == UUID_SVC;
    if (!pad) return;
    m.addr.type = d->addr.type;
    memcpy(m.addr.val, d->addr.val, 6);
    s_cb(&m);
}

bool pad_ble_scan(void)
{
    if (!ble_hs_synced() || s_conn != BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_active()) return false;
    if (ble_gap_disc_active()) return true;
    // Active, because the name may only be in the scan response. Duplicates are kept, so a pad
    // whose connection attempt just failed is seen again.
    const struct ble_gap_disc_params p = { .itvl = 0xA0, .window = 0x50, .passive = 0, .filter_duplicates = 0 };
    int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0) ESP_LOGW(TAG, "scan did not start (%d)", rc);
    return rc == 0;
}

void pad_ble_scan_stop(void)
{
    if (ble_gap_disc_active()) ble_gap_disc_cancel();
}

// ---- connecting: service, characteristics, descriptor, subscribe ----

static int on_subscribed(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (conn != s_conn) return 0;
    if (err->status != 0) { give_up("could not enable notifications", err->status); return 0; }
    s_ready = true;
    ESP_LOGI(TAG, "ready, write %s response", s_write_props & BLE_GATT_CHR_PROP_WRITE ? "with" : "without");
    emit(PAD_BLE_UP);
    return 0;
}

static int on_dsc(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr, const struct ble_gatt_dsc *dsc, void *arg)
{
    if (conn != s_conn) return 0;
    if (err->status == 0) {
        if (ble_uuid_u16(&dsc->uuid.u) == UUID_CCCD && !s_cccd_h) s_cccd_h = dsc->handle;
        return 0;
    }
    if (err->status != BLE_HS_EDONE || !s_cccd_h) { give_up("no notification descriptor", err->status); return 0; }
    static const uint8_t on[2] = { 1, 0 };
    int rc = ble_gattc_write_flat(conn, s_cccd_h, on, sizeof(on), on_subscribed, NULL);
    if (rc != 0) give_up("subscribe failed", rc);
    return 0;
}

static int on_chr(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg)
{
    if (conn != s_conn) return 0;
    if (err->status == 0) {
        // The notify characteristic's descriptors end where the next characteristic begins.
        if (s_notify_h && chr->def_handle > s_notify_h && chr->def_handle <= s_notify_end) {
            s_notify_end = chr->def_handle - 1;
        }
        uint16_t uuid = ble_uuid_u16(&chr->uuid.u);
        if (uuid == UUID_NOTIFY) { s_notify_h = chr->val_handle; s_notify_end = s_svc_end; }
        if (uuid == UUID_WRITE)  { s_write_h = chr->val_handle; s_write_props = chr->properties; }
        return 0;
    }
    if (err->status != BLE_HS_EDONE || !s_notify_h || !s_write_h) { give_up("not a pad we know", err->status); return 0; }
    int rc = ble_gattc_disc_all_dscs(conn, s_notify_h, s_notify_end, on_dsc, NULL);
    if (rc != 0) give_up("descriptor discovery failed", rc);
    return 0;
}

static int on_svc(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg)
{
    if (conn != s_conn) return 0;
    if (err->status == 0) {
        s_svc_start = svc->start_handle;
        s_svc_end = svc->end_handle;
        return 0;
    }
    if (err->status != BLE_HS_EDONE || !s_svc_start) { give_up("no FE00 service", err->status); return 0; }
    int rc = ble_gattc_disc_all_chrs(conn, s_svc_start, s_svc_end, on_chr, NULL);
    if (rc != 0) give_up("characteristic discovery failed", rc);
    return 0;
}

static int gap_event(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_DISC:
        on_adv(&e->disc);
        break;

    case BLE_GAP_EVENT_CONNECT: {
        if (e->connect.status != 0) {
            ESP_LOGW(TAG, "connect failed (%d)", e->connect.status);
            emit(PAD_BLE_DOWN);
            break;
        }
        s_conn = e->connect.conn_handle;
        s_svc_start = s_svc_end = s_notify_h = s_notify_end = s_write_h = s_cccd_h = 0;
        const ble_uuid16_t svc = BLE_UUID16_INIT(UUID_SVC);
        int rc = ble_gattc_disc_svc_by_uuid(s_conn, &svc.u, on_svc, NULL);
        if (rc != 0) give_up("service discovery failed", rc);
        break;
    }

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "link closed (0x%x)", e->disconnect.reason);
        s_ready = false;
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        emit(PAD_BLE_DOWN);
        break;

    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (e->notify_rx.attr_handle != s_notify_h) break;
        pad_ble_msg_t m = { .ev = PAD_BLE_RX };
        uint16_t n = 0;
        ble_hs_mbuf_to_flat(e->notify_rx.om, m.data, sizeof(m.data), &n);
        m.len = (uint8_t)n;
        s_cb(&m);
        break;
    }
    default:
        break;
    }
    return 0;
}

bool pad_ble_connect(const pad_addr_t *addr)
{
    if (!ble_hs_synced() || s_conn != BLE_HS_CONN_HANDLE_NONE) return false;
    pad_ble_scan_stop();
    ble_addr_t a = { .type = addr->type };
    memcpy(a.val, addr->val, 6);
    int rc = ble_gap_connect(s_own_addr_type, &a, CONNECT_TIMEOUT_MS, NULL, gap_event, NULL);
    if (rc != 0) ESP_LOGW(TAG, "connect did not start (%d)", rc);
    return rc == 0;
}

void pad_ble_disconnect(void)
{
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    else if (ble_gap_conn_active()) ble_gap_conn_cancel();
}

bool pad_ble_write(const uint8_t *data, size_t len)
{
    if (!s_ready) return false;
    int rc = s_write_props & BLE_GATT_CHR_PROP_WRITE
                 ? ble_gattc_write_flat(s_conn, s_write_h, data, len, NULL, NULL)
                 : ble_gattc_write_no_rsp_flat(s_conn, s_write_h, data, len);
    if (rc != 0) ESP_LOGW(TAG, "write failed (%d)", rc);
    return rc == 0;
}

// ---- stack ----

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) { ESP_LOGE(TAG, "no Bluetooth address (%d)", rc); return; }
    emit(PAD_BLE_READY);
}

static void on_reset(int reason) { ESP_LOGW(TAG, "Bluetooth stack reset (%d)", reason); }

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void pad_ble_init(pad_ble_cb_t cb)
{
    s_cb = cb;
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
}

void pad_ble_stop(void)
{
    int rc = nimble_port_stop();        // also closes a link that is still open
    if (rc != 0) { ESP_LOGW(TAG, "Bluetooth did not stop (%d)", rc); return; }
    nimble_port_deinit();
}
