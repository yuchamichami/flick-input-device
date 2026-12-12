#include "board_io.h"
#include "power.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_system.h"

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t tca, touch;
static SemaphoreHandle_t tca_mutex;
static uint8_t tca_shadow=0x1c;
static bool backlight_ready;
static const char *TAG="board";

void board_safe_outputs(void)
{
    // Also registered for orderly esp_restart(); external pulldowns cover POR/EN.
    gpio_set_level(PIN_CHG_ALLOW,0);
    gpio_set_level(PIN_CHG_EN1,0);
    gpio_set_level(PIN_CHG_EN2,0);
    gpio_set_level(PIN_BL_PWM,0);
    if (backlight_ready) ledc_stop(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0,0);
    gpio_config_t c={.pin_bit_mask=(1ULL<<PIN_CHG_ALLOW)|(1ULL<<PIN_CHG_EN1)|
        (1ULL<<PIN_CHG_EN2)|(1ULL<<PIN_BL_PWM),.mode=GPIO_MODE_OUTPUT};
    gpio_config(&c);
}

static void shutdown_outputs(void)
{
    power_inhibit_charging();
    board_safe_outputs();
}

esp_err_t board_bus_init(void)
{
    const i2c_master_bus_config_t cfg={.i2c_port=I2C_NUM_0,
        .sda_io_num=PIN_I2C_SDA,.scl_io_num=PIN_I2C_SCL,
        .clk_source=I2C_CLK_SRC_DEFAULT,.glitch_ignore_cnt=7,
        .flags.enable_internal_pullup=false}; // Board has external pull-ups.
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&cfg,&bus),TAG,"I2C bus");
    return esp_register_shutdown_handler(shutdown_outputs);
}
esp_err_t board_add_device(uint8_t addr, i2c_master_dev_handle_t *dev)
{
    const i2c_device_config_t cfg={.dev_addr_length=I2C_ADDR_BIT_LEN_7,
        .device_address=addr,.scl_speed_hz=400000};
    return i2c_master_bus_add_device(bus,&cfg,dev);
}
esp_err_t board_write_reg(i2c_master_dev_handle_t dev,uint8_t reg,uint8_t val)
{
    uint8_t b[]={reg,val};
    return i2c_master_transmit(dev,b,sizeof(b),100);
}
esp_err_t board_read_reg(i2c_master_dev_handle_t dev,uint8_t reg,uint8_t *out,size_t n)
{
    return i2c_master_transmit_receive(dev,&reg,1,out,n,100);
}
esp_err_t board_tca_init(void)
{
    ESP_RETURN_ON_ERROR(board_add_device(TCA_ADDR,&tca),TAG,"TCA device");
    tca_mutex=xSemaphoreCreateMutex();
    if (!tca_mutex) return ESP_ERR_NO_MEM;
    // Output latch FIRST, direction LAST: no spurious clock/reset/CS pulses.
    ESP_RETURN_ON_ERROR(board_write_reg(tca,1,tca_shadow),TAG,"TCA latch");
    ESP_RETURN_ON_ERROR(board_write_reg(tca,2,0),TAG,"TCA polarity");
    return board_write_reg(tca,3,0x60); // P5/P6 input, P7 output-low.
}
esp_err_t board_charge_pin_read(bool *low)
{
    uint8_t input;
    esp_err_t err = board_read_reg(tca, 0, &input, 1);
    if (err == ESP_OK) *low = (input & TCA_CHG_N) == 0;
    return err;
}

static esp_err_t tca_write_locked(uint8_t value)
{
    esp_err_t e=board_write_reg(tca,1,value);
    if (e==ESP_OK) tca_shadow=value;
    return e;
}
esp_err_t board_tca_update(uint8_t mask,uint8_t value)
{
    xSemaphoreTake(tca_mutex,portMAX_DELAY);
    esp_err_t e=tca_write_locked((tca_shadow&~mask)|(value&mask));
    xSemaphoreGive(tca_mutex);
    return e;
}
static esp_err_t spi9_locked(bool data,uint8_t value)
{
    unsigned word=(data?0x100:0)|value;
    for(int bit=8;bit>=0;--bit) {
        uint8_t v=(tca_shadow&~(TCA_LCD_SCK|TCA_LCD_SDA))|
            ((word&(1U<<bit))?TCA_LCD_SDA:0);
        esp_err_t e=tca_write_locked(v);
        if(e!=ESP_OK) return e;
        e=tca_write_locked(v|TCA_LCD_SCK); // NV3052 samples rising edge.
        if(e!=ESP_OK) return e;
    }
    return tca_write_locked(tca_shadow&~TCA_LCD_SCK);
}
esp_err_t board_lcd_command(uint8_t command,uint8_t data)
{
    xSemaphoreTake(tca_mutex,portMAX_DELAY);
    esp_err_t e=tca_write_locked(tca_shadow&~(TCA_LCD_CS_N|TCA_LCD_SCK));
    if(e==ESP_OK) e=spi9_locked(false,command);
    if(e==ESP_OK) e=spi9_locked(true,data);
    esp_err_t end=tca_write_locked((tca_shadow|TCA_LCD_CS_N)&~TCA_LCD_SCK);
    xSemaphoreGive(tca_mutex);
    return e==ESP_OK?end:e;
}
esp_err_t board_touch_init(void)
{
    ESP_RETURN_ON_ERROR(board_add_device(TOUCH_ADDR,&touch),TAG,"touch device");
    ESP_RETURN_ON_ERROR(board_tca_update(TCA_TP_RESET_N,0),TAG,"touch reset");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(board_tca_update(TCA_TP_RESET_N,TCA_TP_RESET_N),TAG,"touch release");
    // FT6336U table 3-5 specifies 300 ms before reporting after reset.
    // Espressif's FT6336U driver waits 500 ms and uses the power-on work mode.
    vTaskDelay(pdMS_TO_TICKS(500));
    // Cipher code, library release, interrupt/power modes, firmware and
    // panel vendor ID, read passively from the FT6336U work register map.
    uint8_t r[9];
    ESP_RETURN_ON_ERROR(board_read_reg(touch,0xa0,r,sizeof(r)),TAG,"touch identification");
    ESP_LOGI(TAG,"touch regs: cipher[A3:A0]=%02x:%02x lib=%02x.%02x fw[A6]=%02x vendor[A8]=%02x int[A4]=%02x power[A5]=%02x",
             r[3],r[0],r[1],r[2],r[6],r[8],r[4],r[5]);
    ESP_RETURN_ON_FALSE(r[3] == 0x64,ESP_ERR_NOT_SUPPORTED,TAG,
                        "unexpected touch chip ID %02x:%02x",r[3],r[0]);
    return ESP_OK;
}
esp_err_t board_touch_read_raw(uint8_t out[TOUCH_SAMPLE_BYTES])
{
    const uint8_t reg=0x01;
    // Bounded transfer timeout; I2C driver serializes access with charger/display traffic.
    return i2c_master_transmit_receive(touch,&reg,1,out,TOUCH_SAMPLE_BYTES,10);
}
esp_err_t board_backlight_init(void)
{
    const ledc_timer_config_t timer={.speed_mode=LEDC_LOW_SPEED_MODE,
        .duty_resolution=LEDC_TIMER_10_BIT,.timer_num=LEDC_TIMER_0,
        // TPS61150A SEL: at 5% duty, 5 kHz gives a 10 us pulse (settling typ. 6 us).
        .freq_hz=5000,.clk_cfg=LEDC_AUTO_CLK};
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer),TAG,"BL timer");
    const ledc_channel_config_t channel={.gpio_num=PIN_BL_PWM,
        .speed_mode=LEDC_LOW_SPEED_MODE,.channel=LEDC_CHANNEL_0,
        .timer_sel=LEDC_TIMER_0,.duty=0};
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel),TAG,"BL channel");
    backlight_ready=true;
    return ESP_OK;
}
void board_backlight_set(unsigned percent)
{
    if(!backlight_ready) return;
    if(percent>20) percent=20; // Bring-up ceiling; raise only after power/thermal check.
    ledc_set_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0,1023*percent/100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0);
}
