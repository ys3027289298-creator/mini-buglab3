#include <stddef.h>

/* 装一个信号处理器，把收到的信号次数记下来。 */
void install_counter(void);
/* 取当前的信号次数 */
int signal_count(void);
/* 触发一次信号 */
void raise_signal(void);
