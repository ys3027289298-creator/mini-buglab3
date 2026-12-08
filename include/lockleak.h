#include <stddef.h>

typedef struct {
    void *mu;
    long  balance;
    int   errors;
} acct_t;

void acct_init(acct_t *a);
/* 入账，金额为负表示出错路径 */
int  acct_add(acct_t *a, long amount);
/* 取余额 */
long acct_balance(acct_t *a);
int  acct_errors(acct_t *a);
