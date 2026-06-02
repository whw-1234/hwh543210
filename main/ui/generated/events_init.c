#include "events_init.h"

#include <string.h>
#include <stdio.h>

#include "lvgl.h"
#include "header.h"
#include "esp_log.h"
#include "app_ui_command.h"

#if LV_USE_GUIDER_SIMULATOR && LV_USE_FREEMASTER
#include "freemaster_client.h"
#endif

#define TAG "UI_EVENT"

extern lv_ui guider_ui;

static void screen_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    switch (code) {
    case LV_EVENT_GESTURE:
    {
        lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());

        switch (dir) {
        case LV_DIR_LEFT:
        {
            lv_indev_wait_release(lv_indev_active());
            ESP_LOGI(TAG, "screen gesture LEFT -> goto screen_1");

            ui_load_scr_animation(&guider_ui,
                                  &guider_ui.screen_1,
                                  guider_ui.screen_1_del,
                                  &guider_ui.screen_del,
                                  setup_scr_screen_1,
                                  LV_SCR_LOAD_ANIM_NONE,
                                  0,
                                  0,
                                  false,
                                  true);
            break;
        }

        default:
            break;
        }

        break;
    }

    default:
        break;
    }
}

static void screen_img_3_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        ESP_LOGI(TAG, "screen_img_3 PRESSED -> goto screen_1");

        ui_load_scr_animation(&guider_ui,
                              &guider_ui.screen_1,
                              guider_ui.screen_1_del,
                              &guider_ui.screen_del,
                              setup_scr_screen_1,
                              LV_SCR_LOAD_ANIM_NONE,
                              0,
                              0,
                              true,
                              true);
    }
}

static void screen_btn_1_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        ESP_LOGI(TAG, "screen_btn_1 PRESSED -> goto screen_2");

        ui_load_scr_animation(&guider_ui,
                              &guider_ui.screen_2,
                              guider_ui.screen_2_del,
                              &guider_ui.screen_del,
                              setup_scr_screen_2,
                              LV_SCR_LOAD_ANIM_NONE,
                              0,
                              0,
                              false,
                              true);
    }
}

void events_init_screen(lv_ui *ui)
{
    lv_obj_add_event_cb(ui->screen,
                        screen_event_handler,
                        LV_EVENT_ALL,
                        ui);

    lv_obj_add_event_cb(ui->screen_img_3,
                        screen_img_3_event_handler,
                        LV_EVENT_ALL,
                        ui);

    lv_obj_add_event_cb(ui->screen_btn_1,
                        screen_btn_1_event_handler,
                        LV_EVENT_ALL,
                        ui);
}

static void screen_1_btn_1_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        ESP_LOGI(TAG, "screen_1_btn_1 PRESSED -> back to screen");

        ui_load_scr_animation(&guider_ui,
                              &guider_ui.screen,
                              guider_ui.screen_del,
                              &guider_ui.screen_1_del,
                              setup_scr_screen,
                              LV_SCR_LOAD_ANIM_NONE,
                              0,
                              0,
                              false,
                              true);
    }
}

static void screen_1_btn_2_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        const char *input_text = lv_textarea_get_text(guider_ui.screen_1_ta_1);

        if (input_text == NULL || input_text[0] == '\0') {
            ESP_LOGW(TAG, "screen_1_btn_2 PRESSED -> input empty");

            if (guider_ui.screen_1_btn_2_label) {
                lv_label_set_text(guider_ui.screen_1_btn_2_label, "为空");
            }

            return;
        }

        /*
         * 这里保持和你原来的 g_tcp_server_ip[16] 一致。
         * 只做 UI 层输入校验，不在 UI 回调里直接连接 TCP。
         */
        if (strlen(input_text) >= 16) {
            ESP_LOGW(TAG, "screen_1_btn_2 PRESSED -> IP too long");

            if (guider_ui.screen_1_btn_2_label) {
                lv_label_set_text(guider_ui.screen_1_btn_2_label, "IP过长");
            }

            return;
        }

        ESP_LOGI(TAG, "screen_1_btn_2 PRESSED -> post tcp connect command: %s", input_text);

        if (guider_ui.screen_1_btn_2_label) {
            lv_label_set_text(guider_ui.screen_1_btn_2_label, "连接中");
        }

        app_ui_cmd_connect_tcp(input_text);
    }
}

static void screen_1_btn_3_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        const char *input_text = lv_textarea_get_text(guider_ui.screen_1_ta_2);

        if (input_text == NULL || input_text[0] == '\0') {
            ESP_LOGW(TAG, "screen_1_btn_3 PRESSED -> OTA url empty");

            if (guider_ui.screen_1_btn_3_label) {
                lv_label_set_text(guider_ui.screen_1_btn_3_label, "为空");
            }

            return;
        }

        if (strncmp(input_text, "http://", 7) != 0 &&
            strncmp(input_text, "https://", 8) != 0) {
            ESP_LOGW(TAG, "screen_1_btn_3 PRESSED -> OTA url invalid: %s", input_text);

            if (guider_ui.screen_1_btn_3_label) {
                lv_label_set_text(guider_ui.screen_1_btn_3_label, "链接无效");
            }

            return;
        }

        if (strlen(input_text) >= 512) {
            ESP_LOGW(TAG, "screen_1_btn_3 PRESSED -> OTA url too long");

            if (guider_ui.screen_1_btn_3_label) {
                lv_label_set_text(guider_ui.screen_1_btn_3_label, "链接过长");
            }

            return;
        }

        ESP_LOGI(TAG, "screen_1_btn_3 PRESSED -> post OTA command");

        if (guider_ui.screen_1_btn_3_label) {
            lv_label_set_text(guider_ui.screen_1_btn_3_label, "启动中");
        }

        /*
         * 不在 UI 线程里直接设置 ota_firmware_url / EVENT_OTA_START。
         * 交给 app_ui_command.c 的 worker 去处理。
         */
        app_ui_cmd_start_ota(input_text);
    }
}

void events_init_screen_1(lv_ui *ui)
{
    lv_obj_add_event_cb(ui->screen_1_btn_1,
                        screen_1_btn_1_event_handler,
                        LV_EVENT_ALL,
                        ui);

    lv_obj_add_event_cb(ui->screen_1_btn_2,
                        screen_1_btn_2_event_handler,
                        LV_EVENT_ALL,
                        ui);

    lv_obj_add_event_cb(ui->screen_1_btn_3,
                        screen_1_btn_3_event_handler,
                        LV_EVENT_ALL,
                        ui);
}

static void screen_2_ddlist_1_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_VALUE_CHANGED) {
        char buf[16] = {0};

        lv_dropdown_get_selected_str(guider_ui.screen_2_ddlist_1,
                                     buf,
                                     sizeof(buf));

        ESP_LOGI(TAG, "screen_2_ddlist_1 changed -> %s", buf);

        /*
         * 不在 UI 线程里直接 onenet_post_single_int_property。
         */
        app_ui_cmd_report_led(buf);
    }
}

static void screen_2_ddlist_2_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_VALUE_CHANGED) {
        char buf[16] = {0};

        lv_dropdown_get_selected_str(guider_ui.screen_2_ddlist_2,
                                     buf,
                                     sizeof(buf));

        ESP_LOGI(TAG, "screen_2_ddlist_2 changed -> %s", buf);

        /*
         * 不在 UI 线程里直接 mqtt_publish_device_status。
         */
        app_ui_cmd_report_air(buf);
    }
}

static void screen_2_btn_1_event_handler(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        ESP_LOGI(TAG, "screen_2_btn_1 PRESSED -> back to screen");

        ui_load_scr_animation(&guider_ui,
                              &guider_ui.screen,
                              guider_ui.screen_del,
                              &guider_ui.screen_2_del,
                              setup_scr_screen,
                              LV_SCR_LOAD_ANIM_NONE,
                              0,
                              0,
                              false,
                              true);
    }
}

void events_init_screen_2(lv_ui *ui)
{
    lv_obj_add_event_cb(ui->screen_2_ddlist_1,
                        screen_2_ddlist_1_event_handler,
                        LV_EVENT_ALL,
                        ui);

    lv_obj_add_event_cb(ui->screen_2_ddlist_2,
                        screen_2_ddlist_2_event_handler,
                        LV_EVENT_ALL,
                        ui);

    lv_obj_add_event_cb(ui->screen_2_btn_1,
                        screen_2_btn_1_event_handler,
                        LV_EVENT_ALL,
                        ui);
}

void events_init(lv_ui *ui)
{
    events_init_screen(ui);
    events_init_screen_1(ui);
    events_init_screen_2(ui);
}