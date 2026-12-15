#!/bin/sh
# usage: liftdiff.sh <old lifted dir> <new lifted dir> <work dir> [iterations]     (gcc on the PATH; see liftdiff.c)
set -e
HERE=$(cd "$(dirname "$0")" && pwd); O=$1; N=$2; W=$3; IT=${4:-20}; rm -rf "$W"; mkdir -p "$W"
# guest memory wraps at MSIZE, every access counts as a step, NaNs are stored in one form, popped x87 registers are marked
{ echo '#define MSIZE 0x40000u'; echo 'extern long g_ticks; extern unsigned g_garb; void diff_bail(int);'
  echo 'static inline __attribute__((always_inline)) unsigned MA(unsigned a) { if (--g_ticks < 0) diff_bail(1); return a & (MSIZE - 1); }'
  sed -E 's/g_mem \+ a\b/g_mem + MA(a)/g; s/g_mem\[a\]/g_mem[MA(a)]/g; s/fprintf\(stderr, "guest divide error\\n"\); abort\(\);/diff_bail(2);/; s/(void rt_stf\([^{]*\{)/\1 if (v != v) v = NAN;/; s/(void rt_std\([^{]*\{)/\1 if (v != v) v = NAN;/; s/(void rt_fpop\(CPU\* c\) \{)/\1 g_garb |= 1u << c->top;/; s/(void rt_fpush\(CPU\* c, double v\) \{[^;]*;)/\1 g_garb \&= ~(1u << c->top);/; s/#ifndef AVP2_RT_H/#ifndef AVP2_RT_H\n#include <math.h>/' "$HERE/../../runtime/rt.h"; } > "$W/rt_diff.h"
conv() { # dir prefix
  for f in "$1"/recomp_[0-9]*.c; do b=$(basename "$f" .c)
    sed -E "s/^#include \"recomp_decl.h\"/#include \"rt_diff.h\"/; s/^void f_([0-9a-f]+)\(CPU\*/void $2_\1(CPU*/; s/^(L_[0-9a-f]+: \{)/\1 (void)MA(0);/; s/\bf_([0-9a-f]{8})\(cpu\);/rt_call_from(cpu, 0x\1u, 0);/g" "$f" > "$W/$2_$b.c"; done
  { echo '#include "rt_diff.h"'; grep -oh "^    { 0x[0-9a-f]*u, f_[0-9a-f]* }" "$1/recomp_funcs.c" | sed -E "s/.*f_([0-9a-f]+) \}/void $2_\1(CPU*);/"
    echo "const RtFunc $2_funcs[] = {"; grep -oh "^    { 0x[0-9a-f]*u, f_[0-9a-f]* }" "$1/recomp_funcs.c" | sed "s/f_/$2_/; s/\$/,/"; echo "{0,0}}; const uint32_t $2_nfuncs = sizeof $2_funcs / sizeof $2_funcs[0] - 1;"; } > "$W/$2_table.c"
}
conv "$O" old; conv "$N" new; cp "$HERE/liftdiff.c" "$W/"
cd "$W"; printf 'O := $(patsubst %%.c,%%.o,$(wildcard *.c))\nall: $(O)\n%%.o: %%.c\n\t@gcc -pipe -std=gnu11 -O1 -w -fno-strict-aliasing -fwrapv -ffp-contract=off -I. -c -o $@ $<\n' > Makefile
make -j28 >make.txt 2>&1 || { tail -5 make.txt; exit 1; }
gcc -o liftdiff.exe *.o -lm
./liftdiff.exe "$IT"
