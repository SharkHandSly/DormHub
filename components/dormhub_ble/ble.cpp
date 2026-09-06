#include "dormhub/ble.hpp"

#include <cstring>

#include "dormhub/event.hpp"
#include "dormhub/event_bus.hpp"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

namespace dormhub::ble {
namespace {

constexpr char kTag[] = "ble";
uint8_t s_address_type;
bool s_running;
uint32_t s_passkey;

const ble_uuid128_t kServiceUuid = BLE_UUID128_INIT(
    0x44, 0x6f, 0x72, 0x6d, 0x48, 0x75, 0x62, 0x00,
    0x80, 0x00, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc);
const ble_uuid128_t kControlUuid = BLE_UUID128_INIT(
    0x44, 0x6f, 0x72, 0x6d, 0x43, 0x74, 0x72, 0x6c,
    0x80, 0x00, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc);

int access(uint16_t connection_handle, uint16_t, ble_gatt_access_ctxt* context, void*) {
    ble_gap_conn_desc connection{};
    if (ble_gap_conn_find(connection_handle, &connection) != 0 ||
        connection.sec_state.encrypted == 0 || connection.sec_state.authenticated == 0) {
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }
    if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        constexpr char status[] = "DormHub|BLE mode|write 1-11; 12=enable SoftAP+reboot";
        return os_mbuf_append(context->om, status, sizeof(status) - 1) == 0
                   ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR && OS_MBUF_PKTLEN(context->om) == 1) {
        uint8_t command = 0;
        uint16_t copied = 0;
        if (ble_hs_mbuf_to_flat(context->om, &command, sizeof(command), &copied) == 0 &&
            command >= 1 && command <= 12) {
            Event event{};
            event.type = command == 12 ? EventType::kWebCommand : EventType::kVoiceCommand;
            event.source = EventSource::kInput;
            if (command == 12) {
                event.flags = 9;
            } else {
                event.value_u32 = command;
            }
            event.timestamp_us = esp_timer_get_time();
            (void)EventBus::instance().publish(event, 0);
            return 0;
        }
    }
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
}

const ble_gatt_svc_def kServices[]{
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &kServiceUuid.u,
        .includes = nullptr,
        .characteristics = (ble_gatt_chr_def[]){{
            .uuid = &kControlUuid.u,
            .access_cb = access,
            .arg = nullptr,
            .descriptors = nullptr,
            .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                     BLE_GATT_CHR_F_READ_AUTHEN | BLE_GATT_CHR_F_WRITE |
                     BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN,
            .min_key_size = 16,
            .val_handle = nullptr,
            .cpfd = nullptr,
        }, {}},
    },
    {},
};

void advertise();

int gap_event(ble_gap_event* event, void*) {
    if (event->type == BLE_GAP_EVENT_CONNECT && event->connect.status == 0) {
        const int result = ble_gap_security_initiate(event->connect.conn_handle);
        if (result != 0) ESP_LOGW(kTag, "BLE security initiation failed: %d", result);
        return 0;
    }
    if (event->type == BLE_GAP_EVENT_PASSKEY_ACTION &&
        event->passkey.params.action == BLE_SM_IOACT_DISP) {
        ble_sm_io response{};
        response.action = BLE_SM_IOACT_DISP;
        response.passkey = s_passkey;
        const int result = ble_sm_inject_io(event->passkey.conn_handle, &response);
        if (result != 0) ESP_LOGW(kTag, "BLE passkey response failed: %d", result);
        return 0;
    }
    if (event->type == BLE_GAP_EVENT_REPEAT_PAIRING) {
        ble_gap_conn_desc connection{};
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &connection) != 0) {
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        // A phone that lost its local bond must be able to pair again using the
        // newly displayed code; discard only that peer's stale device-side bond.
        (void)ble_store_util_delete_peer(&connection.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    if ((event->type == BLE_GAP_EVENT_CONNECT && event->connect.status != 0) ||
        event->type == BLE_GAP_EVENT_DISCONNECT || event->type == BLE_GAP_EVENT_ADV_COMPLETE) {
        advertise();
    }
    return 0;
}

void advertise() {
    ble_hs_adv_fields fields{};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    const char* name = ble_svc_gap_device_name();
    fields.name = reinterpret_cast<uint8_t*>(const_cast<char*>(name));
    fields.name_len = std::strlen(name);
    fields.name_is_complete = 1;
    if (ble_gap_adv_set_fields(&fields) != 0) return;
    ble_gap_adv_params params{};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    s_running = ble_gap_adv_start(s_address_type, nullptr, BLE_HS_FOREVER,
                                  &params, gap_event, nullptr) == 0;
}

void synchronized() {
    if (ble_hs_util_ensure_addr(0) != 0 || ble_hs_id_infer_auto(0, &s_address_type) != 0) return;
    advertise();
}

void host_task(void*) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

}  // namespace

esp_err_t initialize() {
    const esp_err_t result = nimble_port_init();
    if (result != ESP_OK) return result;
    // Generate a fresh, unpredictable display-only pairing code each boot. Existing
    // bonded peers still reconnect normally; new peers must read the local screen.
    s_passkey = 100000U + esp_random() % 900000U;
    ble_hs_cfg.sync_cb = synchronized;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(kServices) != 0 || ble_gatts_add_svcs(kServices) != 0)
        return ESP_FAIL;
    if (ble_svc_gap_device_name_set("DormHub") != 0) return ESP_FAIL;
    nimble_port_freertos_init(host_task);
    ESP_LOGI(kTag, "BLE local control service initialized");
    return ESP_OK;
}

bool running() { return s_running; }
uint32_t pairing_passkey() { return s_passkey; }

}  // namespace dormhub::ble
