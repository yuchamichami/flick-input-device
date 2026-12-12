// ESP-IDF esp_hid BLE transport, adapted from Espressif's CC0/Unlicense HID example.
#include "hid.h"
#include "candidate_strip.h"
#include "hid_queue.h"
#include "esp_hidd.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "esp_gatt_common_api.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "mbedtls/aes.h"
#include "nvs.h"
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <string.h>

static esp_hidd_dev_t *device;
static atomic_bool permitted,advertisement_ready,service_ready,authenticated;
static esp_bd_addr_t peer;
static const char *TAG="ble";
static const esp_ble_adv_params_t params={.adv_int_min=0xa0,.adv_int_max=0xf0,
    .adv_type=ADV_TYPE_IND,.own_addr_type=BLE_ADDR_TYPE_PUBLIC,.channel_map=ADV_CHNL_ALL,
    .adv_filter_policy=ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY};
static hid_queue_t outgoing;
static portMUX_TYPE queue_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t worker;
static unsigned generation;
static atomic_uint link_generation;
static atomic_bool host_suspended;
static void send_reports(void *arg);

static void clear_queue(void)
{
    portENTER_CRITICAL(&queue_lock);
    ++generation;
    outgoing.head = outgoing.count = 0;
    portEXIT_CRITICAL(&queue_lock);
}
// GAP and GATTS callbacks run on Bluedroid's BTC thread. The UI only
// updates the pairing deadline; keep the 64-bit value atomic on this S3.
static int64_t pair_until_us;
static bool admitted;
static esp_gatt_if_t hid_interface = ESP_GATT_IF_NONE;

bool hid_ble_pairing(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&queue_lock);
    bool open = now < pair_until_us;
    portEXIT_CRITICAL(&queue_lock);
    return open && atomic_load(&permitted);
}

void hid_ble_pair_window(void)
{
    int64_t until = esp_timer_get_time() + 60000000;
    portENTER_CRITICAL(&queue_lock);
    pair_until_us = until;
    portEXIT_CRITICAL(&queue_lock);
}

static bool resolves_private_address(const uint8_t *addr, const uint8_t *irk_le)
{
    if ((addr[0] & 0xc0) != 0x40) return false;
    // Bluetooth ah(k,r). Bluedroid stores IRKs in little-endian octet order;
    // GAP prints the private address as prand[3] followed by hash[3].
    uint8_t key[16], prand[16] = {0}, hash[16];
    for (unsigned i = 0; i < sizeof(key); ++i) key[i] = irk_le[15-i];
    memcpy(prand+13, addr, 3);
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    bool ok = mbedtls_aes_setkey_enc(&aes, key, 128) == 0
        && mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, prand, hash) == 0
        && memcmp(hash+13, addr+3, 3) == 0;
    mbedtls_aes_free(&aes);
    return ok;
}

static bool bonded_peer(const uint8_t *addr, uint8_t *identity)
{
    int n = esp_ble_get_bond_device_num();
    if (n <= 0) return false;
    esp_ble_bond_dev_t *list = calloc(n, sizeof(*list));
    if (!list) return false;
    bool known = false;
    if (esp_ble_get_bond_device_list(&n, list) == ESP_OK) {
        for (int i = 0; i < n && !known; ++i) {
            const esp_ble_bond_key_info_t *bond = &list[i].bond_key;
            if (!bond->key_mask) continue;
            known = memcmp(addr, list[i].bd_addr, ESP_BD_ADDR_LEN) == 0;
            if (!known && (bond->key_mask & ESP_BLE_ID_KEY_MASK)) {
                known = memcmp(addr, bond->pid_key.static_addr, ESP_BD_ADDR_LEN) == 0 ||
                    resolves_private_address(addr, bond->pid_key.irk);
            }
            if (known) memcpy(identity, list[i].bd_addr, ESP_BD_ADDR_LEN);
        }
    }
    free(list);
    return known;
}

// Bluedroid AUTO tracks services by UUID/instance, which stay the same when
// only the Report Map changes. Ask an old bonded client once to rediscover.
// Append a vendor output collection so existing keyboard/mouse and short
// companion reports keep their descriptor and IDs, including on USB.
static const uint8_t batch_descriptor[] = {
    0x06,0x00,0xff,0x09,0x01,0xa1,0x01,0x85,CANDIDATE_BATCH_ID,
    0x09,0x04,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,CANDIDATE_BATCH_BYTES,0x91,0x02,0xc0
};
static uint8_t ble_map[sizeof(keyboard_report_descriptor) + sizeof(editor_descriptor) +
                       sizeof(batch_descriptor) + sizeof(text_descriptor)];
enum { REPORT_MAP_VERSION = 6 };
typedef struct {
    esp_bd_addr_t identity;
    bool attempted, read_current;
} cache_peer_t;
static cache_peer_t cache_peers[CONFIG_BT_SMP_MAX_BONDS];
static unsigned cache_count;
static int cache_index = -1;
static esp_bd_addr_t cache_target;
static nvs_handle_t cache_store;
static esp_timer_handle_t cache_timer;

static void cache_key(const uint8_t *id, char key[14])
{
    snprintf(key, 14, "m%02x%02x%02x%02x%02x%02x", id[0],id[1],id[2],id[3],id[4],id[5]);
}

static int find_cache_peer(const uint8_t *id)
{
    for (unsigned i = 0; i < cache_count; ++i)
        if (memcmp(id, cache_peers[i].identity, ESP_BD_ADDR_LEN) == 0) return (int)i;
    if (cache_count == CONFIG_BT_SMP_MAX_BONDS) return -1;
    unsigned i = cache_count++;
    memcpy(cache_peers[i].identity, id, ESP_BD_ADDR_LEN);
    char key[14];
    cache_key(id, key);
    uint8_t version = 0;
    cache_peers[i].read_current = cache_store && nvs_get_u8(cache_store, key, &version) == ESP_OK
        && version == REPORT_MAP_VERSION;
    return (int)i;
}

static void indicate_map_change(void *arg)
{
    esp_bd_addr_t target;
    portENTER_CRITICAL(&queue_lock);
    int i = cache_index;
    bool send = i >= 0 && !cache_peers[i].attempted && !cache_peers[i].read_current &&
        atomic_load(&authenticated) && atomic_load(&permitted);
    if (send) {
        cache_peers[i].attempted = true;
        memcpy(target, cache_target, ESP_BD_ADDR_LEN);
    }
    portEXIT_CRITICAL(&queue_lock);
    if (send) {
        // The public Bluedroid API indicates the full handle range 0x0001..0xffff.
        esp_err_t err = esp_ble_gatts_send_service_change_indication(hid_interface, target);
        ESP_LOGI(TAG, "HID Report Map refresh request: %s", esp_err_to_name(err));
    }
}

// Record the revision only after observing a read of our actual Report Map.
// An accepted indication alone does not prove the client refreshed its cache.
static void observe_map_read(uint16_t handle)
{
    int i = cache_index;
    if (i < 0 || cache_peers[i].read_current || !atomic_load(&authenticated)) return;
    const uint8_t *data = NULL;
    uint16_t len = 0;
    if (esp_ble_gatts_get_attr_value(handle, &len, &data) != ESP_GATT_OK ||
        len != sizeof(ble_map) || !data ||
        memcmp(data, ble_map, len) != 0) return;
    portENTER_CRITICAL(&queue_lock);
    cache_peers[i].read_current = true;
    portEXIT_CRITICAL(&queue_lock);
    char key[14];
    cache_key(cache_peers[i].identity, key);
    if (cache_store && nvs_set_u8(cache_store, key, REPORT_MAP_VERSION) == ESP_OK)
        nvs_commit(cache_store);
    ESP_LOGI(TAG, "host read current HID Report Map (%u bytes)", (unsigned)len);
}

static void advertise(void)
{
    if(atomic_load(&permitted) && atomic_load(&advertisement_ready) && atomic_load(&service_ready))
        esp_ble_gap_start_advertising((esp_ble_adv_params_t *)&params);
}
static void gap(esp_gap_ble_cb_event_t event,esp_ble_gap_cb_param_t *p)
{
    switch(event) {
    case ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT:
        if(p->adv_data_cmpl.status==ESP_BT_STATUS_SUCCESS) atomic_store(&advertisement_ready,true);
        advertise();break;
    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
        ESP_LOGI(TAG,"advertising status=%u",p->adv_start_cmpl.status);break;
    case ESP_GAP_BLE_UPDATE_CONN_PARAMS_EVT:
        if (p->update_conn_params.status == ESP_BT_STATUS_SUCCESS)
            ESP_LOGI(TAG,"link update interval_us=%u latency=%u",
                     p->update_conn_params.conn_int * 1250u, p->update_conn_params.latency);
        break;
    case ESP_GAP_BLE_SEC_REQ_EVT:
        memcpy(peer,p->ble_security.ble_req.bd_addr,sizeof(peer));
        esp_ble_gap_security_rsp(p->ble_security.ble_req.bd_addr,hid_ble_pairing());break;
    case ESP_GAP_BLE_AUTH_CMPL_EVT:
        memcpy(peer,p->ble_security.auth_cmpl.bd_addr,sizeof(peer));
        atomic_store(&authenticated, admitted && p->ble_security.auth_cmpl.success);
        if (!atomic_load(&authenticated)) esp_ble_gap_disconnect(p->ble_security.auth_cmpl.bd_addr);
        else {
            if (worker) xTaskAbortDelay(worker);
            if (cache_index >= 0 && cache_timer) {
                esp_timer_stop(cache_timer);
                esp_timer_start_once(cache_timer, 2000000);
            }
        }
        ESP_LOGI(TAG,"pairing %s",p->ble_security.auth_cmpl.success?"OK":"failed");break;
    default:break;
    }
}
static void hid_event(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    if (id == ESP_HIDD_OUTPUT_EVENT && hid_ble_connected() && !atomic_load(&host_suspended)) {
        esp_hidd_event_data_t *event = data;
        if (event->output.map_index != 0) return;
        if (event->output.report_id == CANDIDATE_BATCH_ID) {
            const uint8_t *packets = event->output.data;
            if (!packets || event->output.length != CANDIDATE_BATCH_BYTES ||
                packets[0] > CANDIDATE_BATCH_COUNT) return;
            for (unsigned i = 0; i < packets[0]; ++i)
                candidate_receive(HID_ROUTE_BLE, packets+1+i*CANDIDATE_PAYLOAD, CANDIDATE_PAYLOAD);
        }
        if (event->output.report_id == CANDIDATE_REPORT_ID && event->output.length==CANDIDATE_PAYLOAD) {
            const uint8_t *p=event->output.data;
            if (p[0]!=DEVICE_TEXT_REQUEST) candidate_receive(HID_ROUTE_BLE,p,event->output.length);
        }
    }
    if (id == ESP_HIDD_CONTROL_EVENT) {
        bool sleep = ((esp_hidd_event_data_t *)data)->control.control == ESP_HID_CONTROL_SUSPEND;
        atomic_store(&host_suspended, sleep);
        if (sleep) candidate_drop(HID_ROUTE_BLE);
    }
    if(id==ESP_HIDD_START_EVENT) {atomic_store(&service_ready,true);advertise();}
    if(id==ESP_HIDD_DISCONNECT_EVENT) {atomic_store(&authenticated,false);clear_queue();advertise();}
}
// These handles and the text cache are owned by the Bluedroid callback.
static uint16_t request_handle, text_handle;
static bool text_cached;

static void bind_text_reports(const uint16_t *handles,unsigned count)
{
    // In the IDF HID table an output/feature value is followed by its
    // two-byte Report Reference (report ID, type). Handles are not fixed.
    for (unsigned i=1;i<count;i++) {
        uint16_t len=0;
        const uint8_t *ref=NULL;
        if (esp_ble_gatts_get_attr_value(handles[i],&len,&ref)!=ESP_GATT_OK || len!=2 || !ref) continue;
        if (ref[0]==CANDIDATE_REPORT_ID && ref[1]==ESP_HID_REPORT_TYPE_OUTPUT) request_handle=handles[i-1];
        if (ref[0]==DEVICE_TEXT_REPORT && ref[1]==ESP_HID_REPORT_TYPE_FEATURE) text_handle=handles[i-1];
    }
    ESP_LOGI(TAG,"text report handles ready=%d",request_handle && text_handle);
}

static void publish_text_report(const uint8_t *request)
{
    if (!text_handle || (!request && !text_cached)) return;
    uint8_t report[DEVICE_TEXT_BYTES]={0};
    if (request) {
        candidate_receive(HID_ROUTE_BLE,request,CANDIDATE_PAYLOAD);
        device_link_text_report(HID_ROUTE_BLE,report);
    }
    // esp_hidd_dev_feature_set waits indefinitely for SET_ATTR_VAL, which
    // cannot run while this GATT callback is still handling disconnect.
    if (esp_ble_gatts_set_attr_value(text_handle,sizeof(report),report)==ESP_OK)
        text_cached=report[7]!=0;
}

static void gatts(esp_gatts_cb_event_t event,esp_gatt_if_t interface,esp_ble_gatts_cb_param_t *p)
{
    if (event == ESP_GATTS_REG_EVT && p->reg.status == ESP_GATT_OK &&
        p->reg.app_id == ESP_GATT_UUID_HID_SVC) hid_interface = interface;
    if (interface==hid_interface && event==ESP_GATTS_CREAT_ATTR_TAB_EVT && p->add_attr_tab.status==ESP_GATT_OK)
        bind_text_reports(p->add_attr_tab.handles,p->add_attr_tab.num_handle);
    if (interface==hid_interface && event==ESP_GATTS_SET_ATTR_VAL_EVT && text_handle &&
        p->set_attr_val.attr_handle==text_handle) {
        // No SDK caller is waiting for our asynchronous attribute write.
        if (p->set_attr_val.status!=ESP_GATT_OK) ESP_LOGW(TAG,"text attribute status=%u",p->set_attr_val.status);
        return;
    }
    if (interface==hid_interface && event==ESP_GATTS_WRITE_EVT && p->write.handle==request_handle &&
        !p->write.is_prep && !p->write.offset && p->write.len==CANDIDATE_PAYLOAD) {
        uint8_t op=p->write.value[0];
        if (op==DEVICE_TEXT_REQUEST && hid_ble_connected() && !atomic_load(&host_suspended))
            publish_text_report(p->write.value);
        else if (op==DEVICE_POLL || op==DEVICE_ACK) publish_text_report(NULL);
    }
    if (event == ESP_GATTS_CONNECT_EVT && interface == hid_interface) {
        atomic_store(&host_suspended, false);
        memcpy(peer, p->connect.remote_bda, sizeof(peer));
        esp_bd_addr_t identity;
        bool known = bonded_peer(peer, identity);
        admitted = atomic_load(&permitted) && (hid_ble_pairing() || known);
        int i = known && admitted ? find_cache_peer(identity) : -1;
        portENTER_CRITICAL(&queue_lock);
        cache_index = i;
        memcpy(cache_target, p->connect.remote_bda, ESP_BD_ADDR_LEN);
        portEXIT_CRITICAL(&queue_lock);
        if (!admitted) {
            // esp_hid normally starts SMP at CONNECT, before a GAP SEC_REQ is guaranteed.
            esp_ble_gap_disconnect(peer);
            return;
        }
        ESP_LOGI(TAG,"link open interval_us=%u latency=%u",
                 p->connect.conn_params.interval * 1250u, p->connect.conn_params.latency);
    }
    if (event == ESP_GATTS_READ_EVT && interface == hid_interface) observe_map_read(p->read.handle);
    if (event == ESP_GATTS_SEND_SERVICE_CHANGE_EVT)
        ESP_LOGI(TAG, "GATT Service Changed status=0x%x", p->service_change.status);
    if (event == ESP_GATTS_DISCONNECT_EVT && interface == hid_interface) {
        candidate_drop(HID_ROUTE_BLE);
        publish_text_report(NULL);
        portENTER_CRITICAL(&queue_lock);
        cache_index = -1;
        portEXIT_CRITICAL(&queue_lock);
        if (cache_timer) esp_timer_stop(cache_timer);
        atomic_store(&authenticated, false);
        atomic_fetch_add(&link_generation, 1);
        // IDF's input_set waits on a semaphore indefinitely if its last GATT
        // completion vanished with the connection. Wake that specific TX worker.
        if (worker) xTaskAbortDelay(worker);
        if (!admitted) advertise();
        admitted = false;
    }
    esp_hidd_gatts_event_handler(event,interface,p);
}
esp_err_t hid_ble_start(void)
{
    atomic_store(&permitted,true);
    nvs_open("hid_schema", NVS_READWRITE, &cache_store);
    const esp_timer_create_args_t timer = {.callback=indicate_map_change, .name="hid_map"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer, &cache_timer), TAG, "HID migration timer");
    const esp_bt_controller_config_t controller=BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_bt_controller_init((esp_bt_controller_config_t *)&controller),TAG,"controller");
    ESP_RETURN_ON_ERROR(esp_bt_controller_enable(ESP_BT_MODE_BLE),TAG,"BLE enable");
    ESP_RETURN_ON_ERROR(esp_bluedroid_init(),TAG,"Bluedroid");
    ESP_RETURN_ON_ERROR(esp_bluedroid_enable(),TAG,"host enable");
    ESP_RETURN_ON_ERROR(esp_ble_gap_register_callback(gap),TAG,"GAP");
    ESP_RETURN_ON_ERROR(esp_ble_gatts_register_callback(gatts),TAG,"GATT");
    // Just Works bonding is admitted during the locally opened pairing window.
    esp_ble_auth_req_t auth=ESP_LE_AUTH_REQ_SC_BOND;
    esp_ble_io_cap_t io=ESP_IO_CAP_NONE;
    uint8_t key=ESP_BLE_ENC_KEY_MASK|ESP_BLE_ID_KEY_MASK,key_size=16;
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE,&auth,sizeof(auth)),TAG,"auth");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE,&io,sizeof(io)),TAG,"IO");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY,&key,1),TAG,"key");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY,&key,1),TAG,"peer key");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE,&key_size,1),TAG,"key size");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_device_name("Flick Kana"),TAG,"name");
    // Bluedroid's API accepts 128-bit UUIDs and compresses the Bluetooth base UUID on air.
    static uint8_t service_uuid[]={0xfb,0x34,0x9b,0x5f,0x80,0x00,0x00,0x80,
        0x00,0x10,0x00,0x00,0x12,0x18,0x00,0x00};
    esp_ble_adv_data_t adv={.include_name=true,.appearance=ESP_HID_APPEARANCE_KEYBOARD,
        .service_uuid_len=sizeof(service_uuid),.p_service_uuid=service_uuid,
        .flag=ESP_BLE_ADV_FLAG_GEN_DISC|ESP_BLE_ADV_FLAG_BREDR_NOT_SPT};
    ESP_RETURN_ON_ERROR(esp_ble_gap_config_adv_data(&adv),TAG,"advertisement");
    ESP_RETURN_ON_ERROR(esp_ble_gatt_set_local_mtu(185),TAG,"companion MTU");
    memcpy(ble_map,keyboard_report_descriptor,sizeof(keyboard_report_descriptor));
    size_t offset=sizeof(keyboard_report_descriptor);
    memcpy(ble_map+offset,editor_descriptor,sizeof(editor_descriptor));
    offset+=sizeof(editor_descriptor);
    memcpy(ble_map+offset,batch_descriptor,sizeof(batch_descriptor));
    memcpy(ble_map+offset+sizeof(batch_descriptor),text_descriptor,sizeof(text_descriptor));
    static esp_hid_raw_report_map_t maps[]={{.data=ble_map,.len=sizeof(ble_map)}};
    const esp_hid_device_config_t cfg={.vendor_id=0x303a,.product_id=0x4004,.version=0x0102,
        .device_name="Flick Kana",.manufacturer_name="Flick prototype",.serial_number="bringup",
        .report_maps=maps,.report_maps_len=1};
    ESP_RETURN_ON_ERROR(esp_hidd_dev_init(&cfg,ESP_HID_TRANSPORT_BLE,hid_event,&device),TAG,"HID service");
    return xTaskCreate(send_reports,"ble_hid_tx",4096,NULL,5,&worker)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
bool hid_ble_connected(void)
{
    return device && atomic_load(&permitted) && atomic_load(&authenticated)
        && esp_hidd_dev_connected(device);
}
bool hid_ble_enqueue(const flick_report_t *reports, size_t count)
{
    if (!worker || !hid_ble_connected()) return false;
    portENTER_CRITICAL(&queue_lock);
    bool ok = atomic_load(&authenticated) && atomic_load(&permitted) &&
        hid_queue_add(&outgoing, reports, count);
    portEXIT_CRITICAL(&queue_lock);
    if (ok) xTaskNotifyGive(worker);
    return ok;
}
void hid_ble_release(void)
{
    portENTER_CRITICAL(&queue_lock);
    ++generation;
    outgoing.head = outgoing.count = 0;
    if (worker && atomic_load(&authenticated) && atomic_load(&permitted)) {
        flick_report_t neutral[] = {{.id=FLICK_KEYBOARD_ID},{.id=FLICK_MOUSE_ID}};
        hid_queue_add(&outgoing, neutral, 2);
    }
    portEXIT_CRITICAL(&queue_lock);
    if (worker) xTaskNotifyGive(worker);
}

static bool still_current(unsigned epoch)
{
    portENTER_CRITICAL(&queue_lock);
    bool matches = generation == epoch;
    portEXIT_CRITICAL(&queue_lock);
    return matches && hid_ble_connected();
}

// Bluedroid waits for GATT confirmation inside input_set. Keep all HID sends
// on one worker so the panel, touch sampler, and USB CDC update window stay live.
static void send_reports(void *arg)
{
    bool held[3] = {0};
    unsigned previous_link = atomic_load(&link_generation);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            portENTER_CRITICAL(&queue_lock);
            bool available = outgoing.count != 0;
            unsigned epoch = generation;
            flick_report_t r = {0};
            if (available) r = hid_queue_take(&outgoing);
            portEXIT_CRITICAL(&queue_lock);
            if (!available) break;
            if (!still_current(epoch)) continue;
            unsigned link = atomic_load(&link_generation);
            if (link != previous_link) {
                memset(held, 0, sizeof(held));
                previous_link = link;
            }
            if (r.id == CANDIDATE_ACTION_ID) {
                esp_hidd_dev_feature_set(device, 0, r.id, r.data, CANDIDATE_ACTION_BYTES);
                continue;
            }
            bool down = r.data[0] || (r.id == FLICK_KEYBOARD_ID && r.data[2]);
            // A one-key keyboard report can release the old letter while pressing
            // the new one. Retry that transition just as we retry a neutral report.
            bool release = held[r.id] && (!down || r.id == FLICK_KEYBOARD_ID);
            bool sent = false;
            for (unsigned i = 0; i < 3 && still_current(epoch); ++i) {
                if (esp_hidd_dev_input_set(device, 0, r.id, r.data, hid_report_length(r.id)) == ESP_OK) {
                    sent = true;
                    break;
                }
                if (!release) break;
                vTaskDelay(pdMS_TO_TICKS(15));
            }
            if (sent) held[r.id] = down;
            else if (release && still_current(epoch)) esp_ble_gap_disconnect(peer);
            if (sent && r.id == FLICK_KEYBOARD_ID) vTaskDelay(1);
        }
    }
}
void hid_ble_pause(void)
{
    if(!device) return;
    atomic_store(&permitted,false);
    candidate_drop(HID_ROUTE_BLE);
    portENTER_CRITICAL(&queue_lock);
    pair_until_us = 0;
    portEXIT_CRITICAL(&queue_lock);
    clear_queue();
    esp_ble_gap_stop_advertising();
    if(esp_hidd_dev_connected(device)) esp_ble_gap_disconnect(peer);
}
void hid_ble_resume(void)
{
    if(!device) return;
    if(atomic_exchange(&permitted,true)) return;
    if(!esp_hidd_dev_connected(device)) advertise();
}
