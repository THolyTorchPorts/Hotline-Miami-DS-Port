/* pc_win_compat.h - permite compilar el arnés PC (Makefile.pc) con MinGW en Windows.
   Uso: gcc -include tools/pc_win_compat.h ...   (no se usa en la ROM de DS) */
#ifndef PC_WIN_COMPAT_H
#define PC_WIN_COMPAT_H
#include <stdlib.h>
#include <io.h>
#include <direct.h>
#define aligned_alloc(a, s) malloc(s)
#define mkdir(p, m) _mkdir(p)
struct mallinfo2 { size_t uordblks; };
static inline struct mallinfo2 mallinfo2(void) { struct mallinfo2 m = { 0 }; return m; }
#endif
