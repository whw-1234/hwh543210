#include "lvgl.h"
#include "gui_guider.h"
#include "widgets_init.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

__attribute__((unused)) void kb_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *kb = lv_event_get_target(e);
    if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
    }
}

__attribute__((unused)) void ta_event_cb(lv_event_t *e) {
#if LV_USE_KEYBOARD
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *ta = lv_event_get_target(e);
    lv_obj_t *kb = lv_event_get_user_data(e);

    if (code == LV_EVENT_FOCUSED) {
        if (lv_indev_get_type(lv_indev_active()) != LV_INDEV_TYPE_KEYPAD) {
            lv_keyboard_set_textarea(kb, ta);
            lv_obj_remove_flag(kb, LV_OBJ_FLAG_HIDDEN);
        }
    } else if (code == LV_EVENT_READY) {
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_state(ta, LV_STATE_FOCUSED);
        lv_indev_reset(NULL, ta);
    } else if (code == LV_EVENT_DEFOCUSED) {
        lv_keyboard_set_textarea(kb, NULL);
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
    }
#endif
}

void clock_count(int *hour, int *min, int *sec)
{
    (*sec)++;
    if (*sec == 60) {
        *sec = 0;
        (*min)++;
    }
    if (*min == 60) {
        *min = 0;
        if (*hour < 12) {
            (*hour)++;
        } else {
            (*hour)++;
            *hour = *hour % 12;
        }
    }
}

void digital_clock_count(int *hour, int *minute, int *seconds, char *meridiem)
{
    (*seconds)++;
    if (*seconds == 60) {
        *seconds = 0;
        (*minute)++;
    }
    if (*minute == 60) {
        *minute = 0;
        if (*hour < 12) {
            (*hour)++;
        } else {
            (*hour)++;
            (*hour) = (*hour) % 12;
        }
    }
    if (*hour == 12 && *seconds == 0 && *minute == 0) {
        if ((lv_strcmp(meridiem, "PM") == 0)) {
            lv_strcpy(meridiem, "AM");
        } else {
            lv_strcpy(meridiem, "PM");
        }
    }
}

extern int screen_digital_clock_1_hour_value;
extern int screen_digital_clock_1_min_value;
extern int screen_digital_clock_1_sec_value;
extern char screen_digital_clock_1_meridiem[];

void screen_digital_clock_1_timer(lv_timer_t *timer)
{
    LV_UNUSED(timer);

    digital_clock_count(&screen_digital_clock_1_hour_value,
                        &screen_digital_clock_1_min_value,
                        &screen_digital_clock_1_sec_value,
                        screen_digital_clock_1_meridiem);

    if (lv_obj_is_valid(guider_ui.screen_digital_clock_1)) {
        lv_label_set_text_fmt(guider_ui.screen_digital_clock_1,
                              "%d:%02d:%02d %s",
                              screen_digital_clock_1_hour_value,
                              screen_digital_clock_1_min_value,
                              screen_digital_clock_1_sec_value,
                              screen_digital_clock_1_meridiem);
    }
}