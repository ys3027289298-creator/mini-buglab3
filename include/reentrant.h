/* 把整数转成文本，返回线程内部缓冲中的指针。
 *
 * 线程模型与生命周期：
 * - 缓冲是 _Thread_local 的每线程轮转槽位，不同线程之间互不共享；
 * - 同一线程连续调用（或重入嵌套，深度 <=16）拿到的是不同槽位，
 *   先前返回的指针在环回（同一函数满 64 次调用）之前始终有效；
 * - 调用方不需要也不应该 free 返回值。
 */
#ifdef __cplusplus
extern "C" {
#endif

const char *itoa_cached(long v);
/* 把两个数拼成 "a|b"，返回值同样落在本线程的轮转缓冲槽中。 */
const char *pair_text(long a, long b);

#ifdef __cplusplus
}
#endif
