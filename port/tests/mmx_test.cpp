#include "cpu.h"
#include <stdio.h>
#include "mmx.inc"
int main() {
    int bad = 0, n = 0;
    for (auto& c : CASES) { n++; uint64_t r = c.fn(c.a, c.b); if (r != c.r && ++bad < 20) printf("%s(%llx, %llx) = %llx, should be %llx\n", c.name, (long long)c.a, (long long)c.b, (long long)r, (long long)c.r); }
    printf("mmx: %d cases, %d mismatches\n", n, bad); return bad != 0;
}
