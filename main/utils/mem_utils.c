#include "mem_utils.h"

#include "esp_heap_caps.h"

void app_free(void *ptr)
{
    /*
     * heap_caps_free() 在 ESP-IDF 下可安全释放
     * malloc() 和 heap_caps_malloc() 分配的内存。
     *
     * 统一使用 heap_caps_free 解决项目中
     * heap_caps_malloc(SPIRAM) + free() 不匹配的问题。
     */
    if (ptr != NULL) {
        heap_caps_free(ptr);
    }
}
