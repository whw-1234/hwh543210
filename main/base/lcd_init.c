#include "lcd_init.h"
#include <string.h>
#include <assert.h>

spi_device_handle_t spi = NULL;

/*
 * 内部 SRAM 发送缓冲：
 * - 用于将 RGB565 像素做字节交换后再发 SPI
 * - 不建议放 PSRAM
 */
static uint16_t s_lcd_tx_buf[LCD_TX_CHUNK_PIXELS];

static const spi_bus_config_t buscfg = {
    .mosi_io_num = LCD_MOSI_PIN,
    .miso_io_num = -1,
    .sclk_io_num = LCD_SCK_PIN,
    .quadwp_io_num = -1,
    .quadhd_io_num = -1,
    .max_transfer_sz = LCD_TX_CHUNK_PIXELS * 2,
};

static const spi_device_interface_config_t devcfg = {
    .clock_speed_hz = LCD_SPI_CLK_HZ,
    .mode = 0,
    .spics_io_num = LCD_CS_PIN,
    .queue_size = 7,
    .flags = SPI_DEVICE_HALFDUPLEX,
};

static void LCD_GPIO_Init(void)
{
    esp_err_t ret;

    gpio_config_t io_conf = {
        .pin_bit_mask = ((1ULL << LCD_RES_PIN) |
                         (1ULL << LCD_DC_PIN)  |
                         (1ULL << LCD_BLK_PIN)),
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
    };

    ret = gpio_config(&io_conf);
    assert(ret == ESP_OK);

    ret = spi_bus_initialize(LCD_SPI_PORT, &buscfg, SPI_DMA_CH_AUTO);
    assert(ret == ESP_OK);

    ret = spi_bus_add_device(LCD_SPI_PORT, &devcfg, &spi);
    assert(ret == ESP_OK);

    LCD_RES_Set();
    LCD_DC_Set();
    LCD_BLK_Clr();
}

static inline void LCD_WriteBus8(uint8_t dat)
{
    esp_err_t ret;
    spi_transaction_t t;

    memset(&t, 0, sizeof(t));
    t.length = 8;
    t.tx_buffer = &dat;

    ret = spi_device_polling_transmit(spi, &t);
    assert(ret == ESP_OK);
}

void LCD_WR_DATA8(uint8_t dat)
{
    LCD_WriteBus8(dat);
}

void LCD_WR_DATA(uint16_t dat)
{
    esp_err_t ret;
    spi_transaction_t t;
    uint8_t tx_buf[2];

    tx_buf[0] = (uint8_t)((dat >> 8) & 0xFF);
    tx_buf[1] = (uint8_t)(dat & 0xFF);

    memset(&t, 0, sizeof(t));
    t.length = 16;
    t.tx_buffer = tx_buf;

    ret = spi_device_polling_transmit(spi, &t);
    assert(ret == ESP_OK);
}

void LCD_WR_REG(uint8_t dat)
{
    LCD_DC_Clr();
    LCD_WriteBus8(dat);
    LCD_DC_Set();
}

void LCD_Address_Set(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    uint16_t xs, xe, ys, ye;

    if (x1 > x2 || y1 > y2) {
        return;
    }

    if (x1 >= LCD_W) x1 = LCD_W - 1;
    if (x2 >= LCD_W) x2 = LCD_W - 1;
    if (y1 >= LCD_H) y1 = LCD_H - 1;
    if (y2 >= LCD_H) y2 = LCD_H - 1;

    if (USE_HORIZONTAL == 0) {
        xs = x1;
        xe = x2;
        ys = y1 + 20;
        ye = y2 + 20;
    }
    else if (USE_HORIZONTAL == 1) {
        xs = x1;
        xe = x2;
        ys = y1 + 20;
        ye = y2 + 20;
    }
    else if (USE_HORIZONTAL == 2) {
        xs = x1;
        xe = x2;
        ys = y1;
        ye = y2;
    }
    else {
        xs = x1;
        xe = x2;
        ys = y1;
        ye = y2;
    }

    LCD_WR_REG(0x2A);
    LCD_WR_DATA(xs);
    LCD_WR_DATA(xe);

    LCD_WR_REG(0x2B);
    LCD_WR_DATA(ys);
    LCD_WR_DATA(ye);

    LCD_WR_REG(0x2C);
}
void LCD_PushColors(uint16_t x, uint16_t y,
                    uint16_t width, uint16_t height,
                    const uint16_t *color_p)
{
    esp_err_t ret;
    spi_transaction_t t;
    uint32_t total_pixels;
    uint32_t sent = 0;

    if (color_p == NULL || width == 0 || height == 0) 
            return;
    if (x >= LCD_W || y >= LCD_H) 
            return;

    if ((x + width) > LCD_W)  width  = LCD_W - x;
    if ((y + height) > LCD_H) height = LCD_H - y;

    total_pixels = (uint32_t)width * height;

    LCD_Address_Set(x, y, x + width - 1, y + height - 1);
    LCD_DC_Set();

    memset(&t, 0, sizeof(t));

    while (sent < total_pixels) 
    {
        uint32_t chunk = total_pixels - sent;
        if (chunk > LCD_TX_CHUNK_PIXELS) 
        {
            chunk = LCD_TX_CHUNK_PIXELS;
        }

        /* RGB565 -> LCD 连续写入需要高字节在前 */
        for (uint32_t i = 0; i < chunk; i++) 
        {
            uint16_t c = color_p[sent + i];
            s_lcd_tx_buf[i] = (uint16_t)((c << 8) | (c >> 8));
        }

        t.length = chunk * 16;
        t.tx_buffer = s_lcd_tx_buf;

        ret = spi_device_polling_transmit(spi, &t);
        assert(ret == ESP_OK);

        sent += chunk;
    }
}

void LCD_Init(void)
{
    LCD_GPIO_Init();

    LCD_RES_Clr();
    vTaskDelay(pdMS_TO_TICKS(100));
    LCD_RES_Set();
    vTaskDelay(pdMS_TO_TICKS(100));

    LCD_WR_REG(0x11);
    vTaskDelay(pdMS_TO_TICKS(120));

    LCD_WR_REG(0x36);
    if (USE_HORIZONTAL == 0)
        LCD_WR_DATA8(0x00);
    else if (USE_HORIZONTAL == 1)
        LCD_WR_DATA8(0xC0);
    else if (USE_HORIZONTAL == 2)
        LCD_WR_DATA8(0x70);
    else
        LCD_WR_DATA8(0xA0);

    LCD_WR_REG(0x3A);
    LCD_WR_DATA8(0x05);   // RGB565

    LCD_WR_REG(0xB2);
    LCD_WR_DATA8(0x0C);
    LCD_WR_DATA8(0x0C);
    LCD_WR_DATA8(0x00);
    LCD_WR_DATA8(0x33);
    LCD_WR_DATA8(0x33);

    LCD_WR_REG(0xB7);
    LCD_WR_DATA8(0x35);

    LCD_WR_REG(0xBB);
    LCD_WR_DATA8(0x19);

    LCD_WR_REG(0xC0);
    LCD_WR_DATA8(0x2C);

    LCD_WR_REG(0xC2);
    LCD_WR_DATA8(0x01);

    LCD_WR_REG(0xC3);
    LCD_WR_DATA8(0x12);

    LCD_WR_REG(0xC4);
    LCD_WR_DATA8(0x20);

    LCD_WR_REG(0xC6);
    LCD_WR_DATA8(0x0F);

    LCD_WR_REG(0xD0);
    LCD_WR_DATA8(0xA4);
    LCD_WR_DATA8(0xA1);

    LCD_WR_REG(0xE0);
    LCD_WR_DATA8(0xD0);
    LCD_WR_DATA8(0x04);
    LCD_WR_DATA8(0x0D);
    LCD_WR_DATA8(0x11);
    LCD_WR_DATA8(0x13);
    LCD_WR_DATA8(0x2B);
    LCD_WR_DATA8(0x3F);
    LCD_WR_DATA8(0x54);
    LCD_WR_DATA8(0x4C);
    LCD_WR_DATA8(0x18);
    LCD_WR_DATA8(0x0D);
    LCD_WR_DATA8(0x0B);
    LCD_WR_DATA8(0x1F);
    LCD_WR_DATA8(0x23);

    LCD_WR_REG(0xE1);
    LCD_WR_DATA8(0xD0);
    LCD_WR_DATA8(0x04);
    LCD_WR_DATA8(0x0C);
    LCD_WR_DATA8(0x11);
    LCD_WR_DATA8(0x13);
    LCD_WR_DATA8(0x2C);
    LCD_WR_DATA8(0x3F);
    LCD_WR_DATA8(0x44);
    LCD_WR_DATA8(0x51);
    LCD_WR_DATA8(0x2F);
    LCD_WR_DATA8(0x1F);
    LCD_WR_DATA8(0x1F);
    LCD_WR_DATA8(0x20);
    LCD_WR_DATA8(0x23);

    LCD_WR_REG(0x21);
    LCD_WR_REG(0x29);

    LCD_BLK_Set();
}