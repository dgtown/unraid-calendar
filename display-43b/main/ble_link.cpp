#include "ble_link.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "calendar.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "rtc.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "settings.h"

static const char *TAG = "ble";

// 6b3f000X-8c1e-4f4a-9a43-7d1c2a6c0de1, written least significant byte first.
#define CAL_UUID(x) \
    BLE_UUID128_INIT(0xe1, 0x0d, 0x6c, 0x2a, 0x1c, 0x7d, 0x43, 0x9a, 0x4a, 0x4f, 0x1e, 0x8c, x, 0x00, 0x3f, 0x6b)
static const ble_uuid128_t kService = CAL_UUID(0x01);
static const ble_uuid128_t kRx = CAL_UUID(0x02);      // sender writes here
static const ble_uuid128_t kStatus = CAL_UUID(0x03);  // display answers here

static const size_t kMaxCalendar = 200 * 1024;  // the "calendar" partition is 256 KB
static const size_t kMaxLine = 16 * 1024;

static SemaphoreHandle_t s_lock;
static std::string *s_rx;        // bytes written by the sender, not yet handled
static volatile bool s_rx_overflow;
static TaskHandle_t s_worker;

static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_status_handle;
static char s_status[64] = "idle";
static uint8_t s_own_addr_type;
static volatile BleState s_state = BleState::Off;
static volatile bool s_disconnected;

static char s_msg[96];
static bool s_msg_error;
static unsigned s_msg_seq;

// Receiving
static bool s_syncing;
static char *s_buf;  // PSRAM, the new calendar as "<key> <json>\n" lines
static size_t s_buf_len;
static int s_days;
static int64_t s_now, s_hello_us;
static int32_t s_offset;
static char s_key[40], s_updated[24], s_from[12], s_to[12];

static void set_message(const char *msg, bool error)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_msg, sizeof(s_msg), "%s", msg);
    s_msg_error = error;
    s_msg_seq++;
    xSemaphoreGive(s_lock);
}

unsigned ble_link_message(char *out, size_t len, bool *is_error)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(out, len, "%s", s_msg);
    if (is_error) *is_error = s_msg_error;
    unsigned seq = s_msg_seq;
    xSemaphoreGive(s_lock);
    return seq;
}

BleState ble_link_state() { return s_state; }

void ble_link_forget_sender()
{
    Settings s = settings_get();
    s.phone_key[0] = 0;
    settings_save(s);
    set_message("The next phone or computer to send will be accepted", false);
}

static void reply(const char *text)
{
    ESP_LOGI(TAG, "reply: %s", text);
    snprintf(s_status, sizeof(s_status), "%s", text);
    if (s_status_handle) ble_gatts_chr_updated(s_status_handle);  // notifies a subscribed sender
}

// ---- GATT ----

static int on_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return os_mbuf_append(ctxt->om, s_status, strlen(s_status)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        char buf[600];
        if (len > sizeof(buf)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        uint16_t got = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &got) != 0) return BLE_ATT_ERR_UNLIKELY;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_rx->size() + got > kMaxLine * 2) {
            s_rx->clear();
            s_rx_overflow = true;
        } else {
            s_rx->append(buf, got);
        }
        xSemaphoreGive(s_lock);
        if (s_worker) xTaskNotifyGive(s_worker);
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_chr_def kChars[] = {
    {
        .uuid = &kRx.u,
        .access_cb = on_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
    },
    {
        .uuid = &kStatus.u,
        .access_cb = on_access,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_status_handle,
    },
    {},
};

static const struct ble_gatt_svc_def kServices[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &kService.u,
        .characteristics = kChars,
    },
    {},
};

// ---- GAP ----

static int on_gap(struct ble_gap_event *event, void *);

static void advertise()
{
    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &kService;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc) ESP_LOGE(TAG, "advertising data: %d", rc);

    // The name goes in the scan response (no room next to a 128-bit UUID).
    struct ble_hs_adv_fields rsp = {};
    rsp.name = (const uint8_t *)BLE_NAME;
    rsp.name_len = strlen(BLE_NAME);
    rsp.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc) ESP_LOGE(TAG, "scan response: %d", rc);

    struct ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &params, on_gap, nullptr);
    if (rc && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "advertising: %d", rc);
    else s_state = BleState::Waiting;
}

static int on_gap(struct ble_gap_event *event, void *)
{
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                s_conn = event->connect.conn_handle;
                s_state = BleState::Connected;
                ESP_LOGI(TAG, "connected");
            } else {
                advertise();
            }
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(TAG, "disconnected (%d)", event->disconnect.reason);
            s_conn = BLE_HS_CONN_HANDLE_NONE;
            s_disconnected = true;
            if (s_worker) xTaskNotifyGive(s_worker);
            advertise();
            break;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            advertise();
            break;
        case BLE_GAP_EVENT_MTU:
            ESP_LOGI(TAG, "MTU %d", event->mtu.value);
            break;
        default:
            break;
    }
    return 0;
}

static void on_sync()
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    advertise();
    ESP_LOGI(TAG, "advertising as %s", BLE_NAME);
}

static void on_reset(int reason) { ESP_LOGW(TAG, "Bluetooth reset (%d)", reason); }

static void host_task(void *)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

// ---- the messages ----

static void end_sync(const char *why)
{
    s_syncing = false;
    s_buf_len = 0;
    char r[96];
    snprintf(r, sizeof(r), "error %s", why);
    reply(r);
    snprintf(r, sizeof(r), "Sending failed: %s", why);
    set_message(r, true);
    if (s_state == BleState::Receiving) s_state = s_conn != BLE_HS_CONN_HANDLE_NONE ? BleState::Connected : BleState::Waiting;
}

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

static double num_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : 0;
}

static void handle_line(const char *line)
{
    cJSON *d = cJSON_Parse(line);
    if (!d) {
        if (s_syncing) end_sync("bad data, send again");
        else reply("error bad data");
        return;
    }
    const char *type = str_of(d, "type");
    if (!strcmp(type, "hello")) {
        const char *key = str_of(d, "key");
        const Settings &st = settings_get();
        if (strlen(key) < 8) {
            reply("error no key");
        } else if (st.phone_key[0] && strcmp(key, st.phone_key) != 0) {
            reply("error locked");
            set_message("Another phone or computer tried to send (see Settings)", true);
        } else if (!s_buf) {
            reply("error can't save");
        } else {
            s_syncing = true;
            s_buf_len = 0;
            s_days = 0;
            snprintf(s_key, sizeof(s_key), "%s", key);
            s_now = (int64_t)num_of(d, "now");
            s_hello_us = esp_timer_get_time();
            s_offset = (int32_t)num_of(d, "offset");
            snprintf(s_updated, sizeof(s_updated), "%s", str_of(d, "updated"));
            snprintf(s_from, sizeof(s_from), "%s", str_of(d, "from"));
            snprintf(s_to, sizeof(s_to), "%s", str_of(d, "to"));
            s_state = BleState::Receiving;
            reply("ready");
        }
    } else if (!s_syncing) {
        reply("error say hello first");
    } else if (!strcmp(type, "day") || !strcmp(type, "month")) {
        bool day = !strcmp(type, "day");
        char key[12];
        snprintf(key, sizeof(key), "%s", str_of(d, day ? "date" : "ym"));
        if (strlen(key) != (day ? 10u : 7u) || strchr(key, ' ')) {
            end_sync("bad date");
        } else {
            cJSON_DeleteItemFromObjectCaseSensitive(d, "type");
            cJSON_DeleteItemFromObjectCaseSensitive(d, "date");
            cJSON_DeleteItemFromObjectCaseSensitive(d, "ym");
            char *json = cJSON_PrintUnformatted(d);
            size_t len = json ? strlen(json) + strlen(key) + 2 : 0;
            if (!json) {
                end_sync("out of memory");
            } else if (s_buf_len + len > kMaxCalendar) {
                end_sync("too much, send fewer weeks");
            } else {
                s_buf_len += snprintf(s_buf + s_buf_len, kMaxCalendar - s_buf_len + 1, "%s %s\n", key, json);
                if (day) s_days++;
            }
            cJSON_free(json);
        }
    } else if (!strcmp(type, "end")) {
        s_syncing = false;
        Settings st = settings_get();
        bool changed = false;
        if (!st.phone_key[0]) {  // the first sender is remembered
            snprintf(st.phone_key, sizeof(st.phone_key), "%s", s_key);
            changed = true;
        }
        if (s_now > 1735689600) {  // the sender's clock, as it was at hello
            rtc_set((time_t)(s_now + (esp_timer_get_time() - s_hello_us) / 1000000));
            if (st.utc_offset != s_offset) {
                st.utc_offset = s_offset;
                changed = true;
            }
            settings_apply_timezone(s_offset);
        }
        if (changed) settings_save(st);
        calendar_replace(s_buf, s_buf_len, s_updated, s_from, s_to);
        s_buf_len = 0;
        char r[32];
        snprintf(r, sizeof(r), "ok %d", s_days);
        reply(r);
        char m[64];
        snprintf(m, sizeof(m), "Received %d days", s_days);
        set_message(m, false);
        s_state = s_conn != BLE_HS_CONN_HANDLE_NONE ? BleState::Connected : BleState::Waiting;
    } else {
        reply("error unknown message");
    }
    cJSON_Delete(d);
}

static void worker(void *)
{
    std::string line;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        if (s_disconnected) {
            s_disconnected = false;
            if (s_syncing) end_sync("disconnected before finishing");
            else if (s_state == BleState::Connected) s_state = BleState::Waiting;
        }
        if (s_rx_overflow) {
            s_rx_overflow = false;
            if (s_syncing) end_sync("data too long, send again");
        }
        for (;;) {
            bool have = false;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            size_t nl = s_rx->find('\n');
            if (nl != std::string::npos) {
                line.assign(*s_rx, 0, nl);
                s_rx->erase(0, nl + 1);
                have = true;
            }
            xSemaphoreGive(s_lock);
            if (!have) break;
            if (line.size() > kMaxLine) {
                if (s_syncing) end_sync("data too long, send again");
                continue;
            }
            if (!line.empty()) handle_line(line.c_str());
        }
    }
}

void ble_link_start()
{
    s_lock = xSemaphoreCreateMutex();
    s_rx = new std::string();
    s_rx->reserve(kMaxLine * 2 + 600);
    s_buf = (char *)heap_caps_malloc(kMaxCalendar + 1, MALLOC_CAP_SPIRAM);

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Bluetooth failed to start: %s", esp_err_to_name(err));
        set_message("Bluetooth failed to start", true);
        return;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(kServices);
    if (rc == 0) rc = ble_gatts_add_svcs(kServices);
    if (rc) ESP_LOGE(TAG, "GATT services: %d", rc);
    ble_svc_gap_device_name_set(BLE_NAME);
    ble_att_set_preferred_mtu(517);

    xTaskCreatePinnedToCore(worker, "ble_rx", 8192, nullptr, 4, &s_worker, 1);
    nimble_port_freertos_init(host_task);
}
