#include <assert.h>
#include <stdio.h>
#include <stdint.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "lvgl.h"
#include "lcd.h"
#include "lcd_init.h"
#include "touch.h"

static lv_display_t *g_lvgl_disp = NULL;
static uint16_t *g_lvgl_buf1 = NULL;
static uint16_t *g_lvgl_buf2 = NULL;
static lv_indev_t *g_touch_indev = NULL;

/* FPS / flush 统计 */
static uint32_t g_flush_cnt = 0;
static uint32_t g_flush_pixels = 0;
static TickType_t g_last_flush_stat_tick = 0;

static void my_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    int32_t x1, y1, x2, y2;
    uint16_t x, y, w, h;

    if (disp == NULL || area == NULL || px_map == NULL) {
        if (disp != NULL) {
            lv_display_flush_ready(disp);
        }
        return;
    }

    x1 = area->x1;
    y1 = area->y1;
    x2 = area->x2;
    y2 = area->y2;

    /* 完全越界 */
    if (x2 < 0 || y2 < 0 || x1 >= LCD_W || y1 >= LCD_H) {
        lv_display_flush_ready(disp);
        return;
    }

    /* 裁剪到屏幕范围 */
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 >= LCD_W) x2 = LCD_W - 1;
    if (y2 >= LCD_H) y2 = LCD_H - 1;

    if (x2 < x1 || y2 < y1) {
        lv_display_flush_ready(disp);
        return;
    }

    x = (uint16_t)x1;
    y = (uint16_t)y1;
    w = (uint16_t)(x2 - x1 + 1);
    h = (uint16_t)(y2 - y1 + 1);

    LCD_PushColors(x, y, w, h, (const uint16_t *)px_map);
    lv_display_flush_ready(disp);
}

static void my_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint8_t finger;

    LV_UNUSED(indev);

    finger = CST816_Get_FingerNum();

    if (finger > 0 && finger != 0xFF) {
        CST816_Get_XY_AXIS();

        if (CST816_Instance.X_Pos >= LCD_W) {
            CST816_Instance.X_Pos = LCD_W - 1;
        }

        if (CST816_Instance.Y_Pos >= LCD_H) {
            CST816_Instance.Y_Pos = LCD_H - 1;
        }

        data->state = LV_INDEV_STATE_PRESSED;
        data->point.x = (int16_t)CST816_Instance.X_Pos;
        data->point.y = (int16_t)CST816_Instance.Y_Pos;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

void lv_port_display_init(void)
{
    uint32_t buf_pixel_count;
    uint32_t buf_size_bytes;

    /*
     * 双缓冲，先保持 80 行。
     * 如果后面你测试发现内存足够、还想继续提速，
     * 可以再改成 LCD_W * 120 或 LCD_W * 160。
     */
    buf_pixel_count = LCD_W * 80;
    buf_size_bytes = buf_pixel_count * sizeof(uint16_t);

    /* Buffer 1 放 PSRAM */
    g_lvgl_buf1 = (uint16_t *)heap_caps_malloc(
        buf_size_bytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    assert(g_lvgl_buf1 != NULL);

    /* Buffer 2 也放 PSRAM */
    g_lvgl_buf2 = (uint16_t *)heap_caps_malloc(
        buf_size_bytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    assert(g_lvgl_buf2 != NULL);

    g_lvgl_disp = lv_display_create(LCD_W, LCD_H);
    assert(g_lvgl_disp != NULL);

    lv_display_set_color_format(g_lvgl_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(g_lvgl_disp, my_lvgl_flush_cb);

    /*
     * 双缓冲 + PARTIAL 模式
     * 这是你当前工程最稳妥的提速方案
     */
    lv_display_set_buffers(
        g_lvgl_disp,
        g_lvgl_buf1,
        g_lvgl_buf2,
        buf_size_bytes,
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );

    g_last_flush_stat_tick = xTaskGetTickCount();
}

void lv_port_touch_init(void)
{
    CST816_Init();

    g_touch_indev = lv_indev_create();
    assert(g_touch_indev != NULL);

    lv_indev_set_type(g_touch_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(g_touch_indev, my_touch_read_cb);

    printf("Touch input device registered.\n");
}