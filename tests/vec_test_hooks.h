#ifndef VEC_TEST_HOOKS_H
#define VEC_TEST_HOOKS_H

#include <stddef.h>

/* 故障注入：需与 src/reallocptr.c 同时以 -DVEC_FAULT_INJECTION 编译 */
void   vec_fault_arm(size_t fail_on_call);  /* 第 fail_on_call 次底层分配返回 NULL */
void   vec_fault_disarm(void);              /* 解除故障，计数保留 */
void   vec_fault_reset(void);               /* 解除故障并清零调用计数 */
size_t vec_alloc_call_count(void);

/* 缓存跟踪：需以 -DVEC_CACHE_TRACE 编译，库内定义弱符号，测试可覆盖。
 * old_addr 是搬家前的地址数值（uintptr_t），只比对、不解引用。 */
#include <stdint.h>
void vec_cache_invalidate_hook(uintptr_t old_addr, const void *new_p,
                               size_t n_moved);

#endif
