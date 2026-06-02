#include "lcd.h"
#include "lcd_init.h"
#include "lcdfont.h"
#include "mem_utils.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "esp_log.h"

#define MAX_ALLOWED_DISTANCE    50
#define LCD_DMA_CHUNK_PIXELS    256
#define LCD_FILL_CACHE_PIXELS   256

static uint16_t *s_lcd_fill_cache = NULL;   // 优先放PSRAM
static uint16_t *s_lcd_dma_buf    = NULL;   // 必须放内部DMA内存

int LCD_BufferInit(void)
{
    if (s_lcd_fill_cache == NULL) {
        s_lcd_fill_cache = (uint16_t *)heap_caps_malloc(
            LCD_FILL_CACHE_PIXELS * sizeof(uint16_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        if (s_lcd_fill_cache == NULL) {
            s_lcd_fill_cache = (uint16_t *)heap_caps_malloc(
                LCD_FILL_CACHE_PIXELS * sizeof(uint16_t),
                MALLOC_CAP_8BIT
            );
        }
        if (s_lcd_fill_cache == NULL) {
            return -1;
        }
    }

    if (s_lcd_dma_buf == NULL) {
        s_lcd_dma_buf = (uint16_t *)heap_caps_malloc(
            LCD_DMA_CHUNK_PIXELS * sizeof(uint16_t),
            MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL
        );
        if (s_lcd_dma_buf == NULL) {
            return -1;
        }
    }

    return 0;
}

void LCD_BufferDeinit(void)
{
    if (s_lcd_fill_cache) {
        app_free(s_lcd_fill_cache);
        s_lcd_fill_cache = NULL;
    }

    if (s_lcd_dma_buf) {
        app_free(s_lcd_dma_buf);
        s_lcd_dma_buf = NULL;
    }
}

/* 内部发送像素，自动做 RGB565 高低字节交换 */
static void LCD_PushPixels(const uint16_t *color_p, uint32_t total_pixels)
{
    esp_err_t ret;
    spi_transaction_t t;
    uint32_t remaining;
    uint32_t chunk_pixels;
    uint32_t offset;

    if (color_p == NULL || total_pixels == 0) {
        return;
    }

    if (s_lcd_dma_buf == NULL) {
        if (LCD_BufferInit() != 0) {
            return;
        }
    }

    memset(&t, 0, sizeof(t));
    LCD_DC_Set();

    remaining = total_pixels;
    offset = 0;

    while (remaining > 0) {
        chunk_pixels = (remaining > LCD_DMA_CHUNK_PIXELS) ? LCD_DMA_CHUNK_PIXELS : remaining;

        for (uint32_t i = 0; i < chunk_pixels; i++) {
            uint16_t c = color_p[offset + i];
            s_lcd_dma_buf[i] = (uint16_t)((c << 8) | (c >> 8));
        }

        t.length = chunk_pixels * 16;
        t.tx_buffer = s_lcd_dma_buf;

        ret = spi_device_polling_transmit(spi, &t);
        if (ret != ESP_OK) {
            ESP_LOGE("LCD", "SPI transfer failed: %s", esp_err_to_name(ret));
            return;
        }

        offset += chunk_pixels;
        remaining -= chunk_pixels;
    }
}

void LCD_DrawBitmap(uint16_t x, uint16_t y,
                    uint16_t width, uint16_t height,
                    const uint16_t *color_p)
{
    if (width == 0 || height == 0 || color_p == NULL) {
        return;
    }

    if (x >= SCREEN_WIDTH || y >= SCREEN_HEIGHT) {
        return;
    }

    if ((x + width) > SCREEN_WIDTH) {
        width = SCREEN_WIDTH - x;
    }
    if ((y + height) > SCREEN_HEIGHT) {
        height = SCREEN_HEIGHT - y;
    }

    LCD_Address_Set(x, y, x + width - 1, y + height - 1);
    LCD_PushPixels(color_p, (uint32_t)width * (uint32_t)height);
}

void LCD_Fill(uint16_t xsta, uint16_t ysta, uint16_t xend, uint16_t yend, uint16_t color)
{
    esp_err_t ret;
    spi_transaction_t t;
    uint32_t pixelCount;
    uint32_t remaining;
    uint32_t chunk_pixels;
    uint16_t color_be;

    if (xsta > xend || ysta > yend) {
        return;
    }

    if (xsta >= SCREEN_WIDTH)  xsta = SCREEN_WIDTH - 1;
    if (xend >= SCREEN_WIDTH)  xend = SCREEN_WIDTH - 1;
    if (ysta >= SCREEN_HEIGHT) ysta = SCREEN_HEIGHT - 1;
    if (yend >= SCREEN_HEIGHT) yend = SCREEN_HEIGHT - 1;

    pixelCount = (uint32_t)(xend - xsta + 1U) * (uint32_t)(yend - ysta + 1U);
    if (pixelCount == 0) {
        return;
    }

    if (LCD_BufferInit() != 0) {
        return;
    }

    color_be = (uint16_t)((color << 8) | (color >> 8));

    for (uint32_t i = 0; i < LCD_FILL_CACHE_PIXELS; i++) {
        s_lcd_fill_cache[i] = color_be;
    }

    LCD_Address_Set(xsta, ysta, xend, yend);
    LCD_DC_Set();

    memset(&t, 0, sizeof(t));
    t.tx_buffer = s_lcd_fill_cache;

    remaining = pixelCount;
    while (remaining > 0) {
        chunk_pixels = (remaining > LCD_FILL_CACHE_PIXELS) ? LCD_FILL_CACHE_PIXELS : remaining;
        t.length = chunk_pixels * 16;

        ret = spi_device_polling_transmit(spi, &t);
        if (ret != ESP_OK) {
            ESP_LOGE("LCD", "SPI transfer failed: %s", esp_err_to_name(ret));
            return;
        }

        remaining -= chunk_pixels;
    }
}

void LCD_DrawPoint(uint16_t x, uint16_t y, uint16_t color)
{
    if (x >= SCREEN_WIDTH || y >= SCREEN_HEIGHT) {
        return;
    }

    LCD_Address_Set(x, y, x, y);
    LCD_WR_DATA(color);
}

void LCD_DrawLine(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color)
{
    uint16_t t;
    int xerr = 0, yerr = 0, delta_x, delta_y, distance;
    int incx, incy, uRow, uCol;

    delta_x = x2 - x1;
    delta_y = y2 - y1;
    uRow = x1;
    uCol = y1;

    if (delta_x > 0)
        incx = 1;
    else if (delta_x == 0)
        incx = 0;
    else {
        incx = -1;
        delta_x = -delta_x;
    }

    if (delta_y > 0)
        incy = 1;
    else if (delta_y == 0)
        incy = 0;
    else {
        incy = -1;
        delta_y = -delta_y;
    }

    distance = (delta_x > delta_y) ? delta_x : delta_y;

    for (t = 0; t < distance + 1; t++) {
        LCD_DrawPoint((uint16_t)uRow, (uint16_t)uCol, color);
        xerr += delta_x;
        yerr += delta_y;

        if (xerr > distance) {
            xerr -= distance;
            uRow += incx;
        }
        if (yerr > distance) {
            yerr -= distance;
            uCol += incy;
        }
    }
}

void gui_draw_hline(uint16_t x0, uint16_t y0, uint16_t len, uint16_t color)
{
    if (len == 0) return;
    LCD_DrawLine(x0, y0, x0 + len - 1, y0, color);
}

void gui_fill_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color)
{
    uint32_t i;
    uint32_t imax = (r * 724) >> 10;
    uint32_t sqmax = r * r + (r >> 1);
    uint32_t x = r;
    uint32_t i_squared = 1;

    gui_draw_hline(x0 - r, y0, 2 * r, color);

    for (i = 1; i < imax + 1; i++) {
        if ((i_squared + x * x) > sqmax) {
            if (x > imax) {
                gui_draw_hline(x0 - i + 1, y0 + x, 2 * (i - 1), color);
                gui_draw_hline(x0 - i + 1, y0 - x, 2 * (i - 1), color);
            }
            x--;
        }

        gui_draw_hline(x0 - x, y0 + i, 2 * x, color);
        gui_draw_hline(x0 - x, y0 - i, 2 * x, color);

        i_squared += (i << 1) + 1;
    }
}

void LCD_DrawThickLine(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color, uint8_t size)
{
    if (size == 1) {
        LCD_DrawLine(x1, y1, x2, y2, color);
        return;
    }

    if (x1 < size || x2 < size || y1 < size || y2 < size)
        return;

    int16_t dx = x2 - x1;
    int16_t dy = y2 - y1;
    uint16_t abs_dx = dx > 0 ? (uint16_t)dx : (uint16_t)(-dx);
    uint16_t abs_dy = dy > 0 ? (uint16_t)dy : (uint16_t)(-dy);

    if ((abs_dx > MAX_ALLOWED_DISTANCE) || (abs_dy > MAX_ALLOWED_DISTANCE))
        return;

    uint16_t t;
    int xerr = 0, yerr = 0, delta_x, delta_y, distance;
    int incx, incy, uRow, uCol;

    delta_x = x2 - x1;
    delta_y = y2 - y1;
    uRow = x1;
    uCol = y1;

    if (delta_x > 0)
        incx = 1;
    else if (delta_x == 0)
        incx = 0;
    else {
        incx = -1;
        delta_x = -delta_x;
    }

    if (delta_y > 0)
        incy = 1;
    else if (delta_y == 0)
        incy = 0;
    else {
        incy = -1;
        delta_y = -delta_y;
    }

    distance = (delta_x > delta_y) ? delta_x : delta_y;

    for (t = 0; t <= distance + 1; t++) {
        gui_fill_circle((uint16_t)uRow, (uint16_t)uCol, size, color);
        xerr += delta_x;
        yerr += delta_y;

        if (xerr > distance) {
            xerr -= distance;
            uRow += incx;
        }
        if (yerr > distance) {
            yerr -= distance;
            uCol += incy;
        }
    }
}

void DrawThickLine(int x0, int y0, int x1, int y1, int thickness, uint16_t color)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x0 >= SCREEN_WIDTH)  x0 = SCREEN_WIDTH - 1;
    if (y0 >= SCREEN_HEIGHT) y0 = SCREEN_HEIGHT - 1;
    if (x1 >= SCREEN_WIDTH)  x1 = SCREEN_WIDTH - 1;
    if (y1 >= SCREEN_HEIGHT) y1 = SCREEN_HEIGHT - 1;

    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, e2;

    for (;;) {
        for (int i = -thickness; i <= thickness; i++) {
            for (int j = -thickness; j <= thickness; j++) {
                if (x0 + i >= 0 && x0 + i < SCREEN_WIDTH &&
                    y0 + j >= 0 && y0 + j < SCREEN_HEIGHT) {
                    LCD_DrawPoint((uint16_t)(x0 + i), (uint16_t)(y0 + j), color);
                }
            }
        }

        if (x0 == x1 && y0 == y1)
            break;

        e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void LCD_DrawRectangle(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color)
{
    LCD_DrawLine(x1, y1, x2, y1, color);
    LCD_DrawLine(x1, y1, x1, y2, color);
    LCD_DrawLine(x1, y2, x2, y2, color);
    LCD_DrawLine(x2, y1, x2, y2, color);
}

void Draw_Circle(uint16_t x0, uint16_t y0, uint8_t r, uint16_t color)
{
    int a = 0, b = r;

    while (a <= b) {
        LCD_DrawPoint(x0 - b, y0 - a, color);
        LCD_DrawPoint(x0 + b, y0 - a, color);
        LCD_DrawPoint(x0 - a, y0 + b, color);
        LCD_DrawPoint(x0 - a, y0 - b, color);
        LCD_DrawPoint(x0 + b, y0 + a, color);
        LCD_DrawPoint(x0 + a, y0 - b, color);
        LCD_DrawPoint(x0 + a, y0 + b, color);
        LCD_DrawPoint(x0 - b, y0 + a, color);

        a++;
        if ((a * a + b * b) > (r * r)) {
            b--;
        }
    }
}

void LCD_ShowChinese(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode)
{
    while (*s != 0) {
        if (sizey == 12)
            LCD_ShowChinese12x12(x, y, s, fc, bc, sizey, mode);
        else if (sizey == 16)
            LCD_ShowChinese16x16(x, y, s, fc, bc, sizey, mode);
        else if (sizey == 24)
            LCD_ShowChinese24x24(x, y, s, fc, bc, sizey, mode);
        else if (sizey == 32)
            LCD_ShowChinese32x32(x, y, s, fc, bc, sizey, mode);
        else
            return;

        s += 2;
        x += sizey;
    }
}

void LCD_ShowChinese12x12(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode)
{
    uint8_t i, j, m = 0;
    uint16_t k;
    uint16_t HZnum;
    uint16_t TypefaceNum;
    uint16_t x0 = x;

    TypefaceNum = (sizey / 8 + ((sizey % 8) ? 1 : 0)) * sizey;
    HZnum = sizeof(tfont12) / sizeof(typFNT_GB12);

    for (k = 0; k < HZnum; k++) {
        if ((tfont12[k].Index[0] == *(s)) && (tfont12[k].Index[1] == *(s + 1))) {
            LCD_Address_Set(x, y, x + sizey - 1, y + sizey - 1);
            for (i = 0; i < TypefaceNum; i++) {
                for (j = 0; j < 8; j++) {
                    if (!mode) {
                        if (tfont12[k].Msk[i] & (0x01 << j))
                            LCD_WR_DATA(fc);
                        else
                            LCD_WR_DATA(bc);
                        m++;
                        if (m % sizey == 0) {
                            m = 0;
                            break;
                        }
                    } else {
                        if (tfont12[k].Msk[i] & (0x01 << j))
                            LCD_DrawPoint(x, y, fc);
                        x++;
                        if ((x - x0) == sizey) {
                            x = x0;
                            y++;
                            break;
                        }
                    }
                }
            }
        }
    }
}

void LCD_ShowChinese16x16(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode)
{
    uint8_t i, j, m = 0;
    uint16_t k;
    uint16_t HZnum;
    uint16_t TypefaceNum;
    uint16_t x0 = x;

    TypefaceNum = (sizey / 8 + ((sizey % 8) ? 1 : 0)) * sizey;
    HZnum = sizeof(tfont16) / sizeof(typFNT_GB16);

    for (k = 0; k < HZnum; k++) {
        if ((tfont16[k].Index[0] == *(s)) && (tfont16[k].Index[1] == *(s + 1))) {
            LCD_Address_Set(x, y, x + sizey - 1, y + sizey - 1);
            for (i = 0; i < TypefaceNum; i++) {
                for (j = 0; j < 8; j++) {
                    if (!mode) {
                        if (tfont16[k].Msk[i] & (0x01 << j))
                            LCD_WR_DATA(fc);
                        else
                            LCD_WR_DATA(bc);
                        m++;
                        if (m % sizey == 0) {
                            m = 0;
                            break;
                        }
                    } else {
                        if (tfont16[k].Msk[i] & (0x01 << j))
                            LCD_DrawPoint(x, y, fc);
                        x++;
                        if ((x - x0) == sizey) {
                            x = x0;
                            y++;
                            break;
                        }
                    }
                }
            }
        }
    }
}

void LCD_ShowChinese24x24(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode)
{
    uint8_t i, j, m = 0;
    uint16_t k;
    uint16_t HZnum;
    uint16_t TypefaceNum;
    uint16_t x0 = x;

    TypefaceNum = (sizey / 8 + ((sizey % 8) ? 1 : 0)) * sizey;
    HZnum = sizeof(tfont24) / sizeof(typFNT_GB24);

    for (k = 0; k < HZnum; k++) {
        if ((tfont24[k].Index[0] == *(s)) && (tfont24[k].Index[1] == *(s + 1))) {
            LCD_Address_Set(x, y, x + sizey - 1, y + sizey - 1);
            for (i = 0; i < TypefaceNum; i++) {
                for (j = 0; j < 8; j++) {
                    if (!mode) {
                        if (tfont24[k].Msk[i] & (0x01 << j))
                            LCD_WR_DATA(fc);
                        else
                            LCD_WR_DATA(bc);
                        m++;
                        if (m % sizey == 0) {
                            m = 0;
                            break;
                        }
                    } else {
                        if (tfont24[k].Msk[i] & (0x01 << j))
                            LCD_DrawPoint(x, y, fc);
                        x++;
                        if ((x - x0) == sizey) {
                            x = x0;
                            y++;
                            break;
                        }
                    }
                }
            }
        }
    }
}

void LCD_ShowChinese32x32(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode)
{
    uint8_t i, j, m = 0;
    uint16_t k;
    uint16_t HZnum;
    uint16_t TypefaceNum;
    uint16_t x0 = x;

    TypefaceNum = (sizey / 8 + ((sizey % 8) ? 1 : 0)) * sizey;
    HZnum = sizeof(tfont32) / sizeof(typFNT_GB32);

    for (k = 0; k < HZnum; k++) {
        if ((tfont32[k].Index[0] == *(s)) && (tfont32[k].Index[1] == *(s + 1))) {
            LCD_Address_Set(x, y, x + sizey - 1, y + sizey - 1);
            for (i = 0; i < TypefaceNum; i++) {
                for (j = 0; j < 8; j++) {
                    if (!mode) {
                        if (tfont32[k].Msk[i] & (0x01 << j))
                            LCD_WR_DATA(fc);
                        else
                            LCD_WR_DATA(bc);
                        m++;
                        if (m % sizey == 0) {
                            m = 0;
                            break;
                        }
                    } else {
                        if (tfont32[k].Msk[i] & (0x01 << j))
                            LCD_DrawPoint(x, y, fc);
                        x++;
                        if ((x - x0) == sizey) {
                            x = x0;
                            y++;
                            break;
                        }
                    }
                }
            }
        }
    }
}

void LCD_ShowChar(uint16_t x, uint16_t y, uint8_t num, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode)
{
    uint8_t temp, sizex, t, m = 0;
    uint16_t i, TypefaceNum;
    uint16_t x0 = x;

    sizex = sizey / 2;
    TypefaceNum = (sizex / 8 + ((sizex % 8) ? 1 : 0)) * sizey;
    num = num - ' ';

    LCD_Address_Set(x, y, x + sizex - 1, y + sizey - 1);

    for (i = 0; i < TypefaceNum; i++) {
        if (sizey == 12)
            temp = ascii_1206[num][i];
        else if (sizey == 16)
            temp = ascii_1608[num][i];
        else if (sizey == 24)
            temp = ascii_2412[num][i];
        else if (sizey == 32)
            temp = ascii_3216[num][i];
        else
            return;

        for (t = 0; t < 8; t++) {
            if (!mode) {
                if (temp & (0x01 << t))
                    LCD_WR_DATA(fc);
                else
                    LCD_WR_DATA(bc);
                m++;
                if (m % sizex == 0) {
                    m = 0;
                    break;
                }
            } else {
                if (temp & (0x01 << t))
                    LCD_DrawPoint(x, y, fc);
                x++;
                if ((x - x0) == sizex) {
                    x = x0;
                    y++;
                    break;
                }
            }
        }
    }
}

void LCD_ShowString(uint16_t x, uint16_t y, const uint8_t *p, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode)
{
    while (*p != '\0') {
        LCD_ShowChar(x, y, *p, fc, bc, sizey, mode);
        x += sizey / 2;
        p++;
    }
}

uint32_t mypow(uint8_t m, uint8_t n)
{
    uint32_t result = 1;
    while (n--) result *= m;
    return result;
}

void LCD_ShowIntNum(uint16_t x, uint16_t y, uint16_t num, uint8_t len, uint16_t fc, uint16_t bc, uint8_t sizey)
{
    uint8_t t, temp;
    uint8_t enshow = 0;
    uint8_t sizex = sizey / 2;

    for (t = 0; t < len; t++) {
        temp = (num / mypow(10, len - t - 1)) % 10;
        if (enshow == 0 && t < (len - 1)) {
            if (temp == 0) {
                LCD_ShowChar(x + t * sizex, y, ' ', fc, bc, sizey, 0);
                continue;
            } else {
                enshow = 1;
            }
        }
        LCD_ShowChar(x + t * sizex, y, temp + 48, fc, bc, sizey, 0);
    }
}

void LCD_ShowFloatNum1(uint16_t x, uint16_t y, float num, uint8_t len, uint16_t fc, uint16_t bc, uint8_t sizey)
{
    uint8_t t, temp, sizex;
    uint16_t num1;

    sizex = sizey / 2;
    num1 = (uint16_t)(num * 100);

    for (t = 0; t < len; t++) {
        temp = (num1 / mypow(10, len - t - 1)) % 10;
        if (t == (len - 2)) {
            LCD_ShowChar(x + (len - 2) * sizex, y, '.', fc, bc, sizey, 0);
            t++;
            len += 1;
        }
        LCD_ShowChar(x + t * sizex, y, temp + 48, fc, bc, sizey, 0);
    }
}

void LCD_ShowPicture(uint16_t x, uint16_t y, uint16_t length, uint16_t width, const uint8_t pic[])
{
    if (length == 0 || width == 0 || pic == NULL)
        return;

    LCD_DrawBitmap(x, y, length, width, (const uint16_t *)pic);
}

void DrawColorBars(void)
{
    uint16_t colors[] = {RED, GREEN, BLUE, YELLOW, CYAN, MAGENTA};

    for (int i = 0; i < 6; i++) {
        LCD_Fill(i * 40, 0, ((i + 1) * 40) - 1, SCREEN_HEIGHT - 1, colors[i]);
    }
}

void DrawGrayscale(void)
{
#define GRAY_LEVELS 24
    const uint16_t level_width = SCREEN_WIDTH / GRAY_LEVELS;
    const uint16_t remainder = SCREEN_WIDTH % GRAY_LEVELS;

    for (uint8_t n = 0; n < GRAY_LEVELS; n++) {
        uint16_t start_x = n * level_width;
        uint16_t end_x = start_x + level_width - 1;

        if (n == GRAY_LEVELS - 1) {
            end_x += remainder;
        }

        uint8_t gray = (uint8_t)((n * 255) / (GRAY_LEVELS - 1));
        uint16_t color = RGB(gray, gray, gray);

        LCD_Fill(start_x, 0, end_x, SCREEN_HEIGHT - 1, color);
    }
}

void DrawClearButton(void)
{
    LCD_Fill(SCREEN_WIDTH - BTN_WIDTH,
             SCREEN_HEIGHT - BTN_HEIGHT,
             SCREEN_WIDTH - 1,
             SCREEN_HEIGHT - 1,
             GRAY);

    LCD_ShowString(SCREEN_WIDTH - BTN_WIDTH + 5,
                   SCREEN_HEIGHT - BTN_HEIGHT + 8,
                   (const uint8_t *)"Clear",
                   BLACK, GRAY, 16, 0);
}

void LCD_FillCircle(uint16_t x0, uint16_t y0, uint8_t r, uint16_t color)
{
    if (r == 0) return;

    int16_t x = r;
    int16_t y = 0;
    int16_t err = 0;

    while (x >= y) {
        if ((x0 >= x) && (y0 + y < SCREEN_HEIGHT))
            LCD_Fill((uint16_t)(x0 - x), (uint16_t)(y0 + y), (uint16_t)(x0 + x), (uint16_t)(y0 + y), color);
        if ((x0 >= y) && (y0 + x < SCREEN_HEIGHT))
            LCD_Fill((uint16_t)(x0 - y), (uint16_t)(y0 + x), (uint16_t)(x0 + y), (uint16_t)(y0 + x), color);
        if ((x0 >= x) && (y0 >= y))
            LCD_Fill((uint16_t)(x0 - x), (uint16_t)(y0 - y), (uint16_t)(x0 + x), (uint16_t)(y0 - y), color);
        if ((x0 >= y) && (y0 >= x))
            LCD_Fill((uint16_t)(x0 - y), (uint16_t)(y0 - x), (uint16_t)(x0 + y), (uint16_t)(y0 - x), color);

        if (err <= 0) {
            y += 1;
            err += 2 * y + 1;
        }
        if (err > 0) {
            x -= 1;
            err -= 2 * x + 1;
        }
    }
}