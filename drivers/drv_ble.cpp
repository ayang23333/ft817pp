#include "drv_ble.h"

#include <esp32-hal-alloc-ble-mem.h>
#include <esp_err.h>
#include <esp_log.h>
#include <host/ble_att.h>
#include <host/ble_gap.h>
#include <host/ble_gatt.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <nvs_flash.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

#include <atomic>
#include <cstring>

#include "ble_protocol.h"

namespace ft817pp {

namespace {

constexpr const char* kTag = "drv_ble";

// 128-bit UUID 对象（LSB-first）
const ble_uuid128_t kUuidService  = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdService));
const ble_uuid128_t kUuidAudioRx  = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdAudioRx));
const ble_uuid128_t kUuidAudioTx  = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdAudioTx));
const ble_uuid128_t kUuidCatTx    = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdCatTx));
const ble_uuid128_t kUuidCatRx    = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdCatRx));
const ble_uuid128_t kUuidCtrlStat = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdCtrlStat));
const ble_uuid128_t kUuidOtaCtrl  = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdOtaCtrl));
const ble_uuid128_t kUuidOtaData  = BLE_UUID128_INIT(FT817PP_UUID128_BYTES(ble::kUuidIdOtaData));

BleCallbacks gCallbacks{};
char         gDeviceName[28]   = "ft817pp";
uint8_t      gOwnAddrType      = BLE_OWN_ADDR_PUBLIC;
uint16_t     gAudioRxValHandle = 0;
uint16_t     gAudioTxValHandle = 0;
uint16_t     gCatTxValHandle   = 0;
uint16_t     gCatRxValHandle   = 0;
uint16_t     gCtrlValHandle    = 0;
uint16_t     gOtaCtrlValHandle = 0;
uint16_t     gOtaDataValHandle = 0;

std::atomic<uint16_t> gConnHandle{BLE_HS_CONN_HANDLE_NONE};
std::atomic<bool>     gAudioRxSub{false};
std::atomic<bool>     gCatRxSub{false};
std::atomic<bool>     gCtrlSub{false};
std::atomic<bool>     gOtaCtrlSub{false};
std::atomic<uint16_t> gMtu{23};
std::atomic<uint16_t> gConnItvlUnits{0};
std::atomic<uint8_t>  gTxPhy{1};
std::atomic<uint8_t>  gRxPhy{1};
std::atomic<uint16_t> gMaxTxOctets{27};

void startAdvertising();

int gattAccessAudioTx(uint16_t /*connHandle*/, uint16_t /*attrHandle*/,
                      struct ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len == 0 || len > 256) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t buf[256];
    if (os_mbuf_copydata(ctxt->om, 0, len, buf) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (gCallbacks.onAudioTxWrite != nullptr) {
        gCallbacks.onAudioTxWrite(buf, len, gCallbacks.ctx);
    }
    return 0;
}

int gattAccessCatTx(uint16_t /*connHandle*/, uint16_t /*attrHandle*/,
                    struct ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len == 0 || len > ble::kMaxCatPacketBytes) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t buf[ble::kMaxCatPacketBytes];
    if (os_mbuf_copydata(ctxt->om, 0, len, buf) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (gCallbacks.onCatTxWrite != nullptr) {
        gCallbacks.onCatTxWrite(buf, len, gCallbacks.ctx);
    }
    return 0;
}

int gattAccessNotifyOnly(uint16_t /*connHandle*/, uint16_t /*attrHandle*/,
                         struct ble_gatt_access_ctxt* /*ctxt*/, void* /*arg*/) {
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

int gattAccessCtrlStat(uint16_t /*connHandle*/, uint16_t /*attrHandle*/,
                       struct ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t buf[64] = {};
        size_t  len     = 0;
        if (gCallbacks.onCtrlRead != nullptr) {
            len = gCallbacks.onCtrlRead(buf, sizeof(buf), gCallbacks.ctx);
        }
        if (len > 0) {
            const int rc = os_mbuf_append(ctxt->om, buf, static_cast<uint16_t>(len));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return 0;
    }

    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len == 0 || len > 64) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        uint8_t buf[64];
        if (os_mbuf_copydata(ctxt->om, 0, len, buf) != 0) {
            return BLE_ATT_ERR_UNLIKELY;
        }
        if (gCallbacks.onCtrlWrite != nullptr) {
            gCallbacks.onCtrlWrite(buf, len, gCallbacks.ctx);
        }
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

int gattAccessOtaCtrl(uint16_t /*connHandle*/, uint16_t /*attrHandle*/,
                      struct ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t buf[64] = {};
        size_t  len     = 0;
        if (gCallbacks.onOtaCtrlRead != nullptr) {
            len = gCallbacks.onOtaCtrlRead(buf, sizeof(buf), gCallbacks.ctx);
        }
        if (len > 0) {
            const int rc = os_mbuf_append(ctxt->om, buf, static_cast<uint16_t>(len));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return 0;
    }

    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len == 0 || len > 64) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        uint8_t buf[64];
        if (os_mbuf_copydata(ctxt->om, 0, len, buf) != 0) {
            return BLE_ATT_ERR_UNLIKELY;
        }
        if (gCallbacks.onOtaCtrlWrite != nullptr) {
            gCallbacks.onOtaCtrlWrite(buf, len, gCallbacks.ctx);
        }
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

int gattAccessOtaData(uint16_t /*connHandle*/, uint16_t /*attrHandle*/,
                      struct ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len == 0 || len > 256) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t buf[256];
    if (os_mbuf_copydata(ctxt->om, 0, len, buf) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (gCallbacks.onOtaDataWrite != nullptr) {
        gCallbacks.onOtaDataWrite(buf, len, gCallbacks.ctx);
    }
    return 0;
}

struct ble_gatt_chr_def gCharacteristicsFull[] = {
    {
        .uuid       = &kUuidAudioRx.u,
        .access_cb  = gattAccessNotifyOnly,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &gAudioRxValHandle,
        .cpfd       = nullptr,
    },
    {
        .uuid       = &kUuidAudioTx.u,
        .access_cb  = gattAccessAudioTx,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE,
        .min_key_size = 0,
        .val_handle = &gAudioTxValHandle,
        .cpfd       = nullptr,
    },
    {
        .uuid       = &kUuidCatTx.u,
        .access_cb  = gattAccessCatTx,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
        .min_key_size = 0,
        .val_handle = &gCatTxValHandle,
        .cpfd       = nullptr,
    },
    {
        .uuid       = &kUuidCatRx.u,
        .access_cb  = gattAccessNotifyOnly,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &gCatRxValHandle,
        .cpfd       = nullptr,
    },
    {
        .uuid       = &kUuidCtrlStat.u,
        .access_cb  = gattAccessCtrlStat,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &gCtrlValHandle,
        .cpfd       = nullptr,
    },
    {
        .uuid       = &kUuidOtaCtrl.u,
        .access_cb  = gattAccessOtaCtrl,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &gOtaCtrlValHandle,
        .cpfd       = nullptr,
    },
    {
        .uuid       = &kUuidOtaData.u,
        .access_cb  = gattAccessOtaData,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE,
        .min_key_size = 0,
        .val_handle = &gOtaDataValHandle,
        .cpfd       = nullptr,
    },
    {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr, nullptr},
};

struct ble_gatt_chr_def gCharacteristicsOtaOnly[] = {
    {
        .uuid       = &kUuidOtaCtrl.u,
        .access_cb  = gattAccessOtaCtrl,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &gOtaCtrlValHandle,
        .cpfd       = nullptr,
    },
    {
        .uuid       = &kUuidOtaData.u,
        .access_cb  = gattAccessOtaData,
        .arg        = nullptr,
        .descriptors = nullptr,
        .flags      = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE,
        .min_key_size = 0,
        .val_handle = &gOtaDataValHandle,
        .cpfd       = nullptr,
    },
    {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr, nullptr},
};

struct ble_gatt_svc_def gServices[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = &kUuidService.u,
        .includes        = nullptr,
        .characteristics = gCharacteristicsFull,
    },
    {0, nullptr, nullptr, nullptr},
};

int onGapEvent(struct ble_gap_event* event, void* /*arg*/) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT: {
            if (event->connect.status != 0) {
                ESP_LOGW(kTag, "Connect failed (status=%d), restarting advertising",
                         event->connect.status);
                startAdvertising();
                return 0;
            }

            const uint16_t handle = event->connect.conn_handle;
            gConnHandle.store(handle, std::memory_order_release);
            gAudioRxSub.store(false, std::memory_order_release);
            gCatRxSub.store(false, std::memory_order_release);
            gCtrlSub.store(false, std::memory_order_release);
            gOtaCtrlSub.store(false, std::memory_order_release);
            gMtu.store(ble_att_mtu(handle), std::memory_order_release);
            gTxPhy.store(1, std::memory_order_release);
            gRxPhy.store(1, std::memory_order_release);
            gMaxTxOctets.store(27, std::memory_order_release);

            struct ble_gap_conn_desc desc {};
            if (ble_gap_conn_find(handle, &desc) == 0) {
                gConnItvlUnits.store(desc.conn_itvl, std::memory_order_release);
                ESP_LOGI(kTag, "Connected: handle=%u, itvl=%.2fms, timeout=%ums",
                         handle, desc.conn_itvl * 1.25f, desc.supervision_timeout * 10U);
            } else {
                ESP_LOGI(kTag, "Connected: handle=%u", handle);
            }

            // 主动请求 2M PHY（iOS CoreBluetooth 需由外设发起，iPhone 8+ / Mac 自动接受）
            int rc = ble_gap_set_prefered_le_phy(handle, BLE_GAP_LE_PHY_2M_MASK,
                                                 BLE_GAP_LE_PHY_2M_MASK,
                                                 BLE_GAP_LE_PHY_CODED_ANY);
            if (rc != 0) {
                ESP_LOGW(kTag, "ble_gap_set_prefered_le_phy rc=%d", rc);
            }

            // 主动请求 Data Length Extension (DLE 251B)
            rc = ble_gap_set_data_len(handle, ble::kDleTxOctets, ble::kDleTxTimeUs);
            if (rc != 0) {
                ESP_LOGW(kTag, "ble_gap_set_data_len rc=%d", rc);
            }

            // 请求符合 Apple Accessory Design Guidelines 的连接间隔 (15ms - 30ms, timeout 4s)
            struct ble_gap_upd_params upd {};
            upd.itvl_min            = ble::kConnItvlMinUnits;
            upd.itvl_max            = ble::kConnItvlMaxUnits;
            upd.latency             = ble::kConnLatency;
            upd.supervision_timeout = ble::kSupervisionTimeout10m;
            upd.min_ce_len          = 0;
            upd.max_ce_len          = 0;
            rc                      = ble_gap_update_params(handle, &upd);
            if (rc != 0) {
                ESP_LOGW(kTag, "ble_gap_update_params rc=%d", rc);
            }

            if (gCallbacks.onConnect != nullptr) {
                gCallbacks.onConnect(gCallbacks.ctx);
            }
            return 0;
        }

        case BLE_GAP_EVENT_DISCONNECT: {
            ESP_LOGW(kTag, "Disconnected: reason=0x%02X", event->disconnect.reason);
            gConnHandle.store(BLE_HS_CONN_HANDLE_NONE, std::memory_order_release);
            gAudioRxSub.store(false, std::memory_order_release);
            gCatRxSub.store(false, std::memory_order_release);
            gCtrlSub.store(false, std::memory_order_release);
            gOtaCtrlSub.store(false, std::memory_order_release);
            gMtu.store(23, std::memory_order_release);
            gConnItvlUnits.store(0, std::memory_order_release);
            gTxPhy.store(1, std::memory_order_release);
            gRxPhy.store(1, std::memory_order_release);
            gMaxTxOctets.store(27, std::memory_order_release);

            // 最高优先级：立即通知上层执行 PTT 关断与 TX PWM 静音
            if (gCallbacks.onDisconnect != nullptr) {
                gCallbacks.onDisconnect(event->disconnect.reason, gCallbacks.ctx);
            }

            startAdvertising();
            return 0;
        }

        case BLE_GAP_EVENT_ADV_COMPLETE: {
            if (gConnHandle.load(std::memory_order_acquire) == BLE_HS_CONN_HANDLE_NONE) {
                startAdvertising();
            }
            return 0;
        }

        case BLE_GAP_EVENT_MTU: {
            gMtu.store(event->mtu.value, std::memory_order_release);
            ESP_LOGI(kTag, "MTU updated: %u bytes", event->mtu.value);
            if (gCallbacks.onLinkParamsUpdated != nullptr) {
                gCallbacks.onLinkParamsUpdated(gCallbacks.ctx);
            }
            return 0;
        }

        case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE: {
            if (event->phy_updated.status == 0) {
                gTxPhy.store(event->phy_updated.tx_phy, std::memory_order_release);
                gRxPhy.store(event->phy_updated.rx_phy, std::memory_order_release);
                ESP_LOGI(kTag, "PHY updated: TX=%uM, RX=%uM",
                         event->phy_updated.tx_phy, event->phy_updated.rx_phy);
                if (gCallbacks.onLinkParamsUpdated != nullptr) {
                    gCallbacks.onLinkParamsUpdated(gCallbacks.ctx);
                }
            }
            return 0;
        }

        case BLE_GAP_EVENT_DATA_LEN_CHG: {
            gMaxTxOctets.store(event->data_len_chg.max_tx_octets, std::memory_order_release);
            ESP_LOGI(kTag, "DLE updated: tx_octets=%u, tx_time=%uus, rx_octets=%u",
                     event->data_len_chg.max_tx_octets, event->data_len_chg.max_tx_time,
                     event->data_len_chg.max_rx_octets);
            return 0;
        }

        case BLE_GAP_EVENT_CONN_UPDATE: {
            struct ble_gap_conn_desc desc {};
            if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0) {
                gConnItvlUnits.store(desc.conn_itvl, std::memory_order_release);
                ESP_LOGI(kTag, "Conn params updated: itvl=%.2fms, latency=%u, timeout=%ums",
                         desc.conn_itvl * 1.25f, desc.conn_latency, desc.supervision_timeout * 10U);
                if (gCallbacks.onLinkParamsUpdated != nullptr) {
                    gCallbacks.onLinkParamsUpdated(gCallbacks.ctx);
                }
            }
            return 0;
        }

        case BLE_GAP_EVENT_SUBSCRIBE: {
            const uint16_t attrHandle = event->subscribe.attr_handle;
            const bool     sub        = (event->subscribe.cur_notify != 0);
            if (attrHandle == gAudioRxValHandle) {
                gAudioRxSub.store(sub, std::memory_order_release);
                ESP_LOGI(kTag, "AUDIO_RX notify %s", sub ? "SUBSCRIBED" : "UNSUBSCRIBED");
                if (gCallbacks.onAudioRxSubscribe != nullptr) {
                    gCallbacks.onAudioRxSubscribe(sub, gCallbacks.ctx);
                }
            } else if (attrHandle == gCatRxValHandle) {
                gCatRxSub.store(sub, std::memory_order_release);
                ESP_LOGI(kTag, "CAT_RX notify %s", sub ? "SUBSCRIBED" : "UNSUBSCRIBED");
            } else if (attrHandle == gCtrlValHandle) {
                gCtrlSub.store(sub, std::memory_order_release);
                ESP_LOGI(kTag, "CTRL_STATUS notify %s", sub ? "SUBSCRIBED" : "UNSUBSCRIBED");
                if (sub && gCallbacks.onLinkParamsUpdated != nullptr) {
                    gCallbacks.onLinkParamsUpdated(gCallbacks.ctx);
                }
            } else if (attrHandle == gOtaCtrlValHandle) {
                gOtaCtrlSub.store(sub, std::memory_order_release);
                ESP_LOGI(kTag, "OTA_CTRL notify %s", sub ? "SUBSCRIBED" : "UNSUBSCRIBED");
                if (gCallbacks.onOtaCtrlSubscribe != nullptr) {
                    gCallbacks.onOtaCtrlSubscribe(sub, gCallbacks.ctx);
                }
            }
            return 0;
        }

        default:
            return 0;
    }
}

void startAdvertising() {
#if MYNEWT_VAL(BLE_EXT_ADV)
    constexpr uint8_t kAdvInstance = 0;
    if (ble_gap_ext_adv_active(kAdvInstance)) {
        (void)ble_gap_ext_adv_stop(kAdvInstance);
    }

    struct ble_gap_ext_adv_params params {};
    params.connectable   = 1;
    params.scannable     = 1;
    params.legacy_pdu    = 1;
    params.own_addr_type = gOwnAddrType;
    params.primary_phy   = BLE_HCI_LE_PHY_1M;
    params.secondary_phy = BLE_HCI_LE_PHY_1M;
    params.itvl_min      = 160;  // 100ms
    params.itvl_max      = 240;  // 150ms
    params.tx_power      = 127;  // controller default

    int rc = ble_gap_ext_adv_configure(kAdvInstance, &params, nullptr, onGapEvent, nullptr);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gap_ext_adv_configure failed: rc=%d", rc);
        return;
    }

    // 主广播包（21B <= 31B）：Flags + 完整 128-bit 服务 UUID
    const uint8_t advRaw[] = {
        0x02, 0x01, static_cast<uint8_t>(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP),
        0x11, 0x07, FT817PP_UUID128_BYTES(ble::kUuidIdService),
    };
    struct os_mbuf* advData = os_msys_get_pkthdr(sizeof(advRaw), 0);
    if (advData == nullptr || os_mbuf_append(advData, advRaw, sizeof(advRaw)) != 0) {
        if (advData != nullptr) os_mbuf_free_chain(advData);
        ESP_LOGE(kTag, "Failed to build ext adv data");
        return;
    }
    rc = ble_gap_ext_adv_set_data(kAdvInstance, advData);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gap_ext_adv_set_data failed: rc=%d", rc);
        return;
    }

    // 扫描响应包：完整设备名（"ft817pp" 或 "ft817pp-boot"）
    const size_t nameLen = std::strlen(gDeviceName);
    uint8_t      rspRaw[31];
    rspRaw[0] = static_cast<uint8_t>(1U + nameLen);
    rspRaw[1] = 0x09;  // Complete Local Name
    std::memcpy(&rspRaw[2], gDeviceName, nameLen);
    const size_t rspTotal = 2U + nameLen;

    struct os_mbuf* rspData = os_msys_get_pkthdr(static_cast<uint16_t>(rspTotal), 0);
    if (rspData == nullptr || os_mbuf_append(rspData, rspRaw, static_cast<uint16_t>(rspTotal)) != 0) {
        if (rspData != nullptr) os_mbuf_free_chain(rspData);
        ESP_LOGE(kTag, "Failed to build ext scan rsp data");
        return;
    }
    rc = ble_gap_ext_adv_rsp_set_data(kAdvInstance, rspData);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gap_ext_adv_rsp_set_data failed: rc=%d", rc);
        return;
    }

    rc = ble_gap_ext_adv_start(kAdvInstance, 0, 0);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(kTag, "ble_gap_ext_adv_start failed: rc=%d", rc);
    } else {
        ESP_LOGI(kTag, "ExtAdv (legacy PDU) started as '%s' (svc %s)",
                 gDeviceName, ble::kServiceUuidStr);
    }
#else
    struct ble_hs_adv_fields advFields {};
    advFields.flags                = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    advFields.uuids128             = &kUuidService;
    advFields.num_uuids128         = 1;
    advFields.uuids128_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&advFields);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gap_adv_set_fields failed: rc=%d", rc);
        return;
    }

    struct ble_hs_adv_fields rspFields {};
    rspFields.name                  = reinterpret_cast<const uint8_t*>(gDeviceName);
    rspFields.name_len              = static_cast<uint8_t>(std::strlen(gDeviceName));
    rspFields.name_is_complete      = 1;
    rspFields.tx_pwr_lvl_is_present = 1;
    rspFields.tx_pwr_lvl            = BLE_HS_ADV_TX_PWR_LVL_AUTO;

    rc = ble_gap_adv_rsp_set_fields(&rspFields);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gap_adv_rsp_set_fields failed: rc=%d", rc);
        return;
    }

    struct ble_gap_adv_params advParams {};
    advParams.conn_mode = BLE_GAP_CONN_MODE_UND;
    advParams.disc_mode = BLE_GAP_DISC_MODE_GEN;
    advParams.itvl_min  = 160;
    advParams.itvl_max  = 240;

    rc = ble_gap_adv_start(gOwnAddrType, nullptr, BLE_HS_FOREVER, &advParams, onGapEvent, nullptr);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(kTag, "ble_gap_adv_start failed: rc=%d", rc);
    } else {
        ESP_LOGI(kTag, "Advertising as '%s' (svc %s)", gDeviceName, ble::kServiceUuidStr);
    }
#endif
}

void onBleReset(int reason) {
    ESP_LOGW(kTag, "NimBLE host reset: reason=%d", reason);
}

void onBleSync() {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_hs_util_ensure_addr failed: rc=%d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &gOwnAddrType);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_hs_id_infer_auto failed: rc=%d", rc);
        return;
    }

    uint8_t addrVal[6] = {};
    ble_hs_id_copy_addr(gOwnAddrType, addrVal, nullptr);
    ESP_LOGI(kTag, "NimBLE synced, addr=%02X:%02X:%02X:%02X:%02X:%02X",
             addrVal[5], addrVal[4], addrVal[3], addrVal[2], addrVal[1], addrVal[0]);

    startAdvertising();
}

void bleHostTask(void* /*param*/) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

bool sendNotify(uint16_t valHandle, const uint8_t* data, size_t len) {
    if (valHandle == 0 || data == nullptr || len == 0) {
        return false;
    }
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint16_t connHandle = gConnHandle.load(std::memory_order_acquire);
        if (connHandle == BLE_HS_CONN_HANDLE_NONE) {
            return false;
        }
        struct os_mbuf* om = ble_hs_mbuf_from_flat(data, static_cast<uint16_t>(len));
        if (om == nullptr) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        // ble_gatts_notify_custom 无论成功与否都会回收 om
        const int rc = ble_gatts_notify_custom(connHandle, valHandle, om);
        if (rc == 0) {
            return true;
        }
        if (rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        return false;
    }
    return false;
}

}  // namespace

bool DrvBle::begin(const BleCallbacks& callbacks, const char* deviceName, bool otaOnly) {
    if (initialized_) {
        return true;
    }
    gCallbacks = callbacks;
    const char* name = (deviceName != nullptr && deviceName[0] != '\0') ? deviceName : ble::kDeviceName;
    std::strncpy(gDeviceName, name, sizeof(gDeviceName) - 1);
    gDeviceName[sizeof(gDeviceName) - 1] = '\0';
    gServices[0].characteristics         = otaOnly ? gCharacteristicsOtaOnly : gCharacteristicsFull;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "nvs_flash_init failed: %s", esp_err_to_name(err));
        return false;
    }

    err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "nimble_port_init failed: %s", esp_err_to_name(err));
        return false;
    }

    ble_hs_cfg.reset_cb = onBleReset;
    ble_hs_cfg.sync_cb  = onBleSync;

    ble_att_set_preferred_mtu(ble::kPreferredMtu);

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_svc_gap_device_name_set(gDeviceName);
    if (rc != 0) {
        ESP_LOGW(kTag, "ble_svc_gap_device_name_set rc=%d", rc);
    }

    rc = ble_gatts_count_cfg(gServices);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gatts_count_cfg failed: rc=%d", rc);
        return false;
    }
    rc = ble_gatts_add_svcs(gServices);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gatts_add_svcs failed: rc=%d", rc);
        return false;
    }

    nimble_port_freertos_init(bleHostTask);
    initialized_ = true;
    ESP_LOGI(kTag, "NimBLE GATT server initialized (name='%s', otaOnly=%d, BLE 5.0 2M PHY)",
             gDeviceName, otaOnly ? 1 : 0);
    return true;
}

bool DrvBle::isConnected() const {
    return gConnHandle.load(std::memory_order_acquire) != BLE_HS_CONN_HANDLE_NONE;
}

bool DrvBle::isAudioRxSubscribed() const {
    return isConnected() && gAudioRxSub.load(std::memory_order_acquire);
}

bool DrvBle::isCatRxSubscribed() const {
    return isConnected() && gCatRxSub.load(std::memory_order_acquire);
}

bool DrvBle::isCtrlSubscribed() const {
    return isConnected() && gCtrlSub.load(std::memory_order_acquire);
}

bool DrvBle::isOtaCtrlSubscribed() const {
    return isConnected() && gOtaCtrlSub.load(std::memory_order_acquire);
}

uint16_t DrvBle::negotiatedMtu() const {
    return gMtu.load(std::memory_order_acquire);
}

BleLinkInfo DrvBle::linkInfo() const {
    BleLinkInfo info{};
    info.connected         = isConnected();
    info.audioRxSubscribed = gAudioRxSub.load(std::memory_order_acquire);
    info.catRxSubscribed   = gCatRxSub.load(std::memory_order_acquire);
    info.ctrlSubscribed    = gCtrlSub.load(std::memory_order_acquire);
    info.otaCtrlSubscribed = gOtaCtrlSub.load(std::memory_order_acquire);
    info.mtu               = gMtu.load(std::memory_order_acquire);
    info.connIntervalUnits = gConnItvlUnits.load(std::memory_order_acquire);
    info.txPhy             = gTxPhy.load(std::memory_order_acquire);
    info.rxPhy             = gRxPhy.load(std::memory_order_acquire);
    info.maxTxOctets       = gMaxTxOctets.load(std::memory_order_acquire);
    return info;
}

bool DrvBle::notifyAudioRx(const uint8_t* data, size_t len) {
    if (!isAudioRxSubscribed()) {
        return false;
    }
    return sendNotify(gAudioRxValHandle, data, len);
}

bool DrvBle::notifyCatRx(const uint8_t* data, size_t len) {
    if (!isCatRxSubscribed()) {
        return false;
    }
    return sendNotify(gCatRxValHandle, data, len);
}

bool DrvBle::notifyCtrlStatus(const uint8_t* data, size_t len) {
    if (!isCtrlSubscribed()) {
        return false;
    }
    return sendNotify(gCtrlValHandle, data, len);
}

bool DrvBle::notifyOtaCtrl(const uint8_t* data, size_t len) {
    if (!isOtaCtrlSubscribed()) {
        return false;
    }
    return sendNotify(gOtaCtrlValHandle, data, len);
}

}  // namespace ft817pp
