#pragma once

// s3-direct-stock-20261104/gpio_proposal.csv. GPIO35..37 belong to Octal PSRAM.
enum {
    PIN_BOOT_N=0, PIN_BTN1_N=1, PIN_BTN2_N=2, PIN_CHG_EN1=3,
    PIN_BAT_ADC=4, PIN_I2C_SDA=5, PIN_I2C_SCL=6, PIN_TP_INT_N=7,
    PIN_VBUS_VALID=8, PIN_LCD_DE=17, PIN_LCD_PCLK=18,
    PIN_USB_DM=19, PIN_USB_DP=20, PIN_BL_PWM=21,
    PIN_CHG_ALLOW=39, PIN_CHG_EN2=45,
};
#define LCD_DATA_GPIO_LIST {42,43,44,47,48,14,15,16,38,40,41,9,10,11,12,13}
enum {
    TCA_ADDR=0x20, FUSB_ADDR=0x22, TOUCH_ADDR=0x38,
    TCA_LCD_SCK=1<<0, TCA_LCD_SDA=1<<1, TCA_LCD_CS_N=1<<2,
    TCA_LCD_RESET_N=1<<3, TCA_TP_RESET_N=1<<4,
    TCA_CC_INT_N=1<<5, TCA_CHG_N=1<<6,
};
#define LCD_HRES 720
#define LCD_VRES 720
#define LCD_PCLK_HZ 30000000
// Tune only after checking the LCD-end waveform. CAP2 is the explicit baseline;
// CAP1 may reduce overshoot, while CAP3 is not a default cure for long traces.
#define LCD_DATA_DRIVE_CAP GPIO_DRIVE_CAP_2
#define LCD_TIMING_DRIVE_CAP GPIO_DRIVE_CAP_2 // PCLK and DE
// Optical orientation must be checked on the actual FT6336U assembly.
#define TOUCH_SWAP_XY 0
#define TOUCH_MIRROR_X 0
#define TOUCH_MIRROR_Y 0
