#ifndef __LCD_INIT_H
#define __LCD_INIT_H

#include <stdint.h>
#include <stdbool.h>
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"

#define USE_HORIZONTAL 1  // 0/1竖屏，2/3横屏

#if USE_HORIZONTAL == 0 || USE_HORIZONTAL == 1
#define LCD_W 240
#define LCD_H 280
#else
#define LCD_W 284
#define LCD_H 240
#endif

#define LCD_SPI_PORT  SPI2_HOST
#define LCD_SCK_PIN   15
#define LCD_MOSI_PIN  18
#define LCD_RES_PIN   8
#define LCD_DC_PIN    16
#define LCD_CS_PIN    17
#define LCD_BLK_PIN   9

/* 先从 20MHz 开始，稳定后再试 26MHz / 40MHz */
#define LCD_SPI_CLK_HZ       (40 * 1000 * 1000)

/* 每次发送的像素块大小，单位：像素 */
#define LCD_TX_CHUNK_PIXELS  2048

extern spi_device_handle_t spi;

#define LCD_RES_Clr()  gpio_set_level(LCD_RES_PIN, 0)
#define LCD_RES_Set()  gpio_set_level(LCD_RES_PIN, 1)

#define LCD_DC_Clr()   gpio_set_level(LCD_DC_PIN, 0)
#define LCD_DC_Set()   gpio_set_level(LCD_DC_PIN, 1)

#define LCD_BLK_Clr()  gpio_set_level(LCD_BLK_PIN, 0)
#define LCD_BLK_Set()  gpio_set_level(LCD_BLK_PIN, 1)

#define LCD_CS_Clr()   gpio_set_level(LCD_CS_PIN, 0)
#define LCD_CS_Set()   gpio_set_level(LCD_CS_PIN, 1)

void LCD_Init(void);
void LCD_Address_Set(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2);

void LCD_WR_REG(uint8_t dat);
void LCD_WR_DATA8(uint8_t dat);
void LCD_WR_DATA(uint16_t dat);

void LCD_PushColors(uint16_t x, uint16_t y,
                    uint16_t width, uint16_t height,
                    const uint16_t *color_p);

#endif