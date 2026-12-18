#ifndef _MAP1978_ESP32S3_N16R8_CONFIG_H_
#define _MAP1978_ESP32S3_N16R8_CONFIG_H_

#include <driver/gpio.h>

// INMP441 digital microphone
#define AUDIO_INPUT_SAMPLE_RATE       16000
#define AUDIO_I2S_MIC_GPIO_WS          GPIO_NUM_4
#define AUDIO_I2S_MIC_GPIO_SCK         GPIO_NUM_5
#define AUDIO_I2S_MIC_GPIO_DIN         GPIO_NUM_6

// MAX98357A I2S amplifier
#define AUDIO_OUTPUT_SAMPLE_RATE      24000
#define AUDIO_I2S_SPK_GPIO_DOUT        GPIO_NUM_7
#define AUDIO_I2S_SPK_GPIO_BCLK        GPIO_NUM_15
#define AUDIO_I2S_SPK_GPIO_LRCK        GPIO_NUM_16

// One BOOT button is used for Wi-Fi setup / push-to-talk toggle.
#define BOOT_BUTTON_GPIO               GPIO_NUM_0

// 0.96-inch SSD1306 OLED, 128x64, I2C address 0x3C.
#define DISPLAY_SDA_PIN                GPIO_NUM_41
#define DISPLAY_SCL_PIN                GPIO_NUM_42
#define DISPLAY_WIDTH                  128
#define DISPLAY_HEIGHT                 64
#define DISPLAY_MIRROR_X               false
#define DISPLAY_MIRROR_Y               false

#endif // _MAP1978_ESP32S3_N16R8_CONFIG_H_
