#ifndef __LCD_H__
#define __LCD_H__

#include <stdint.h>
#include "lcd_init.h"
#include "driver/spi_master.h"

/* 动画时间参数 */
#define LOGO_DURATION        1500
#define TEXT_DURATION        2000
#define COLOR_FULL_INTERVAL  800
#define EFFECT_DURATION      1500

/* 屏幕尺寸统一别名 */
#define SCREEN_WIDTH   LCD_W
#define SCREEN_HEIGHT  LCD_H

/* 常用 RGB565 颜色宏 */
#define RGB(r, g, b) \
    (uint16_t)((((uint16_t)((r) & 0xF8)) << 8) | \
               (((uint16_t)((g) & 0xFC)) << 3) | \
               (((uint16_t)((b) & 0xF8)) >> 3))

#define WHITE    0xFFFF
#define BLACK    0x0000
#define BLUE     0x001F
#define BRED     0xF81F
#define GRED     0xFFE0
#define GBLUE    0x07FF
#define RED      0xF800
#define MAGENTA  0xF81F
#define GREEN    0x07E0
#define CYAN     0x7FFF
#define YELLOW   0xFFE0
#define BROWN    0xBC40
#define BRRED    0xFC07
#define GRAY     0x8430

/* UI 相关尺寸 */
#define BTN_WIDTH   60
#define BTN_HEIGHT  30

extern spi_device_handle_t spi;

int LCD_BufferInit(void);
void LCD_BufferDeinit(void);

void LCD_Init(void);
void LCD_Address_Set(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2);

void LCD_WR_REG(uint8_t data);
void LCD_WR_DATA(uint16_t data);
void LCD_WR_DATA8(uint8_t data);

void LCD_DrawBitmap(uint16_t x, uint16_t y,
                    uint16_t width, uint16_t height,
                    const uint16_t *color_p);

void LCD_Fill(uint16_t xsta, uint16_t ysta, uint16_t xend, uint16_t yend, uint16_t color);
void LCD_DrawPoint(uint16_t x, uint16_t y, uint16_t color);
void LCD_DrawLine(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color);
void LCD_DrawRectangle(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color);
void LCD_DrawThickLine(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color, uint8_t size);
void DrawThickLine(int x0, int y0, int x1, int y1, int thickness, uint16_t color);
void Draw_Circle(uint16_t x0, uint16_t y0, uint8_t r, uint16_t color);
void LCD_FillCircle(uint16_t x0, uint16_t y0, uint8_t r, uint16_t color);

void gui_draw_hline(uint16_t x0, uint16_t y0, uint16_t len, uint16_t color);
void gui_fill_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color);

void LCD_ShowChinese(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode);
void LCD_ShowChinese12x12(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode);
void LCD_ShowChinese16x16(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode);
void LCD_ShowChinese24x24(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode);
void LCD_ShowChinese32x32(uint16_t x, uint16_t y, uint8_t *s, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode);

void LCD_ShowChar(uint16_t x, uint16_t y, uint8_t num, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode);
void LCD_ShowString(uint16_t x, uint16_t y, const uint8_t *p, uint16_t fc, uint16_t bc, uint8_t sizey, uint8_t mode);
void LCD_ShowIntNum(uint16_t x, uint16_t y, uint16_t num, uint8_t len, uint16_t fc, uint16_t bc, uint8_t sizey);
void LCD_ShowFloatNum1(uint16_t x, uint16_t y, float num, uint8_t len, uint16_t fc, uint16_t bc, uint8_t sizey);
void LCD_ShowPicture(uint16_t x, uint16_t y, uint16_t length, uint16_t width, const uint8_t pic[]);

uint32_t mypow(uint8_t m, uint8_t n);

void DrawColorBars(void);
void DrawGrayscale(void);
void DrawClearButton(void);

#endif