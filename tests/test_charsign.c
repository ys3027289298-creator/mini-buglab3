#include <stdio.h>
#include "charsign.h"

int main(void) {
    setbuf(stdout, NULL);
    int table[256];
    for (int i = 0; i < 256; i++) table[i] = i;
    printf("charsign: 0x41 -> %d (expect 65)\n", table_lookup(table, (char)0x41));
    printf("charsign: 0x80 -> %d (expect 128)\n", table_lookup(table, (char)0x80));
    return 0;
}
