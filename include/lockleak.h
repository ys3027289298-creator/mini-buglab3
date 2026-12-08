#include <stddef.h>

typedef struct {
    void *mu;
    long  balance;
    int   errors;
} acct_t;

void acct_init(acct_t *a);
/* 释放锁资源；调用前必须确保没有线程持有或等待该账户 */
void acct_destroy(acct_t *a);
/* 入账，金额为负表示出错路径 */
int  acct_add(acct_t *a, long amount);
/* 取余额 */
long acct_balance(acct_t *a);
int  acct_errors(acct_t *a);
