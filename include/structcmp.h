#include <stddef.h>
typedef struct {
    char name[16];
    int  age;
} person_t;

/* 判断两个人是否同一个人 */
int person_eq(const person_t *a, const person_t *b);
