#include "charsign.h"

int table_lookup(const int *table, char byte) {
    /* char 在多数平台是有符号的，负值直接当下标用 */
    return table[byte];
}
