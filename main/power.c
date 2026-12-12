#include "power.h"
#include "power_policy.h"
#include "board_io.h"
#include "board_pins.h"
#include "hid.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG="power";
static i2c_master_dev_handle_t fusb;
static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t calibration;
static power_state_t state = {.battery_percent = -1};
static portMUX_TYPE state_lock=portMUX_INITIALIZER_UNLOCKED;

power_state_t power_get(void)
{
    portENTER_CRITICAL(&state_lock);
    power_state_t result=state;
    portEXIT_CRITICAL(&state_lock);
    return result;
}
static unsigned battery_mv(void)
{
    int raw=0,mv=0;
    // Eight samples of the existing 470k/470k + capacitor divider.
    for(int i=0;i<8;i++) {
        int sample;
        if(adc_oneshot_read(adc,ADC_CHANNEL_3,&sample)!=ESP_OK) return 0;
        raw+=sample;
    }
    if(adc_cali_raw_to_voltage(calibration,raw/8,&mv)!=ESP_OK) return 0;
    return mv*2;
}
static esp_err_t read_cc(unsigned *cc1,unsigned *cc2)
{
    uint8_t a,b;
    // No external Rd on this PCB. Keep BOTH internal Rd enabled, never source/VCONN.
    ESP_RETURN_ON_ERROR(board_write_reg(fusb,0x02,0x07),TAG,"CC1 select");
    vTaskDelay(pdMS_TO_TICKS(5));
    ESP_RETURN_ON_ERROR(board_read_reg(fusb,0x40,&a,1),TAG,"CC1 read");
    ESP_RETURN_ON_ERROR(board_write_reg(fusb,0x02,0x0b),TAG,"CC2 select");
    vTaskDelay(pdMS_TO_TICKS(5));
    ESP_RETURN_ON_ERROR(board_read_reg(fusb,0x40,&b,1),TAG,"CC2 read");
    // BC_LVL during PD signalling is not a reliable static Rp measurement.
    if((a|b)&0x40) return ESP_ERR_INVALID_STATE;
    *cc1=a&3;*cc2=b&3;
    return ESP_OK;
}
typedef enum { INPUT_USB100, INPUT_ILIM, INPUT_SUSPEND } bq_input_t;
static bq_input_t input_mode;
static bool allow_pin, inhibited;
static unsigned grant_generation, unplug_generation;

// All callers hold state_lock. GPIO writes here must not block or use I2C.
// Skip equal states: a CE pulse restarts the charger's hardware safety timer.
static void apply_charger_locked(bq_input_t input, bool enable)
{
    if (inhibited) enable = false;
    if (allow_pin && (!enable || input != input_mode)) {
        gpio_set_level(PIN_CHG_ALLOW, 0);
        allow_pin = false;
    }
    if (input != input_mode) {
        if (input == INPUT_SUSPEND) {
            gpio_set_level(PIN_CHG_EN2, 1);
            gpio_set_level(PIN_CHG_EN1, 1);
        } else {
            gpio_set_level(PIN_CHG_EN1, 0);
            gpio_set_level(PIN_CHG_EN2, input == INPUT_ILIM);
        }
        input_mode = input;
    }
    if (!allow_pin && enable) {
        gpio_set_level(PIN_CHG_ALLOW, 1); // Q1 drives the active-low BQ CE pin.
        allow_pin = true;
    }
}

static void revoke_locked(bq_input_t input)
{
    ++grant_generation;
    apply_charger_locked(input, false);
    state.charge_allowed = false;
    state.charge_status = CHARGE_DISABLED;
    state.charge_status_valid = false;
}
void power_inhibit_charging(void)
{
    portENTER_CRITICAL(&state_lock);
    inhibited = true;
    revoke_locked(INPUT_USB100);
    portEXIT_CRITICAL(&state_lock);
}
void power_usb_grant_lost(bool mounted_suspend)
{
    portENTER_CRITICAL(&state_lock);
    if (!inhibited) revoke_locked(mounted_suspend ? INPUT_SUSPEND : INPUT_USB100);
    portEXIT_CRITICAL(&state_lock);
}
static void vbus_removed(void *unused)
{
    // Physical detach invalidates the grant even on charge-only sources.
    portENTER_CRITICAL_ISR(&state_lock);
    ++unplug_generation;
    revoke_locked(INPUT_USB100);
    portEXIT_CRITICAL_ISR(&state_lock);
}

static void power_task(void *unused)
{
    power_cc_filter_t cc_filter = {0};
    charge_pin_filter_t chg_filter = {0};
    battery_estimate_t estimate = {0};
    power_source_t previous_source = (power_source_t)-1;
    charge_status_t previous_status = CHARGE_DISABLED;
    unsigned last_grant = 0, last_unplug = 0, healthy_samples = 0;
    bool fault_latched = false;
    for (;;) {
        portENTER_CRITICAL(&state_lock);
        unsigned grant = grant_generation, unplug = unplug_generation;
        bool was_allowed = allow_pin;
        portEXIT_CRITICAL(&state_lock);
        if (last_grant != grant) {
            cc_filter = (power_cc_filter_t){0};
            chg_filter = (charge_pin_filter_t){0};
            healthy_samples = 0;
        }
        if (last_unplug != unplug) fault_latched = false;
        last_grant = grant;
        last_unplug = unplug;
        power_state_t s = {0};
        s.battery_mv = battery_mv();
        esp_err_t cc_err = read_cc(&s.cc1, &s.cc2);
        s.charge_status_valid = board_charge_pin_read(&s.charge_pin_low) == ESP_OK;
        // PD activity invalidates only CC; USB enumeration is an independent grant.
        bool bus_ok = (cc_err == ESP_OK || cc_err == ESP_ERR_INVALID_STATE) && s.charge_status_valid;
        s.source_error = !bus_ok;
        s.vbus = gpio_get_level(PIN_VBUS_VALID);
        bool configured = hid_usb_configured(), suspended = hid_usb_suspended();
        bool stable_cc = power_cc_update(&cc_filter, cc_err == ESP_OK, s.vbus, s.cc1, s.cc2);
        power_source_t source = power_decide(s.vbus, configured, suspended, stable_cc, s.battery_mv);
        if (s.vbus && !bus_ok) source = POWER_WAIT;
        bool granted = charge_source_granted(source);
        bool healthy = bus_ok && charge_voltage_plausible(s.battery_mv);
        if (!s.vbus) fault_latched = false;
        else if (was_allowed && !healthy) fault_latched = true;
        if (!granted || !healthy) healthy_samples = 0;
        else if (healthy_samples < 3) ++healthy_samples;

        if (was_allowed && granted && healthy) {
            s.charge_status = charge_pin_status(&chg_filter, s.charge_pin_low, esp_timer_get_time());
            if (s.charge_status == CHARGE_FAULT) fault_latched = true;
        } else {
            chg_filter = (charge_pin_filter_t){0};
            s.charge_status = CHARGE_UNKNOWN;
        }
        bool enable = healthy_samples >= 3 && !fault_latched;
        bq_input_t input = granted ? INPUT_ILIM :
            (s.vbus && suspended && (configured || !stable_cc) ? INPUT_SUSPEND : INPUT_USB100);
        s.permitted = source != POWER_WAIT;
        s.backlight_percent = s.permitted ? 20 : 0;
        s.battery_percent = battery_display_estimate(&estimate, s.battery_mv,
                                    enable && s.charge_status == CHARGE_ACTIVE);
        portENTER_CRITICAL(&state_lock);
        // A USB callback or VBUS edge may have withdrawn power during the I2C reads.
        if (grant_generation == grant && !inhibited) {
            apply_charger_locked(input, enable);
            s.charge_allowed = allow_pin;
            if (fault_latched) s.charge_status = CHARGE_FAULT;
            else if (!allow_pin) s.charge_status = CHARGE_DISABLED;
            state = s;
        }
        portEXIT_CRITICAL(&state_lock);
        if (!s.permitted) board_backlight_set(0);
        if (previous_source != source || previous_status != s.charge_status) {
            ESP_LOGI(TAG,"source=%u cc=%u/%u battery=%umV allow=%d status=%u /CHG=%d",
                     source,s.cc1,s.cc2,s.battery_mv,s.charge_allowed,s.charge_status,
                     s.charge_status_valid ? !s.charge_pin_low : -1);
            previous_source = source;
            previous_status = s.charge_status;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
esp_err_t power_start(void)
{
    const gpio_config_t input={.pin_bit_mask=1ULL<<PIN_VBUS_VALID,.mode=GPIO_MODE_INPUT,
        .intr_type=GPIO_INTR_NEGEDGE};
    ESP_RETURN_ON_ERROR(gpio_config(&input),TAG,"VBUS input");
    esp_err_t irq = gpio_install_isr_service(0);
    if (irq != ESP_OK && irq != ESP_ERR_INVALID_STATE) return irq;
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(PIN_VBUS_VALID,vbus_removed,NULL),TAG,"VBUS detach IRQ");
    ESP_RETURN_ON_ERROR(board_add_device(FUSB_ADDR,&fusb),TAG,"FUSB device");
    ESP_RETURN_ON_ERROR(board_write_reg(fusb,0x0c,0x01),TAG,"FUSB reset");
    vTaskDelay(pdMS_TO_TICKS(5));
    ESP_RETURN_ON_ERROR(board_write_reg(fusb,0x08,0x00),TAG,"disable DRP toggle");
    ESP_RETURN_ON_ERROR(board_write_reg(fusb,0x02,0x03),TAG,"Rd on both CC");
    ESP_RETURN_ON_ERROR(board_write_reg(fusb,0x0b,0x07),TAG,"measurement power");
    // Polling; mask interrupts, do not send PD packets or negotiate >5V.
    ESP_RETURN_ON_ERROR(board_write_reg(fusb,0x0a,0xff),TAG,"IRQ mask");
    const adc_oneshot_unit_init_cfg_t ac={.unit_id=ADC_UNIT_1};
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&ac,&adc),TAG,"ADC unit");
    const adc_oneshot_chan_cfg_t ch={.atten=ADC_ATTEN_DB_12,.bitwidth=ADC_BITWIDTH_DEFAULT};
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(adc,ADC_CHANNEL_3,&ch),TAG,"ADC channel");
    const adc_cali_curve_fitting_config_t cal={.unit_id=ADC_UNIT_1,.chan=ADC_CHANNEL_3,
        .atten=ADC_ATTEN_DB_12,.bitwidth=ADC_BITWIDTH_DEFAULT};
    ESP_RETURN_ON_ERROR(adc_cali_create_scheme_curve_fitting(&cal,&calibration),TAG,"ADC calibration");
    return xTaskCreatePinnedToCore(power_task,"power",4096,NULL,8,NULL,0)==pdPASS?ESP_OK:ESP_ERR_NO_MEM;
}
