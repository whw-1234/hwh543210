#ifndef MEM_UTILS_H
#define MEM_UTILS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 统一释放函数。
 *
 * 解决项目中 heap_caps_malloc(SPIRAM) + free() 不匹配的问题。
 * 内部使用 heap_caps_free()，可安全释放 malloc() 和
 * heap_caps_malloc() 分配的内存。
 *
 * 分配时请直接使用 heap_caps_malloc() / malloc()，
 * 保持对内存来源的明确感知。
 */
void app_free(void *ptr);

#ifdef __cplusplus
}
#endif

#endif
