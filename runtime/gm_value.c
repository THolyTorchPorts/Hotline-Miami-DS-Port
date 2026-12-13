/* gm_value.c - strings, arrays, refcounted handle heap */
#include "gm.h"
#include "gm_ids.h"
#include "gm_mem.h"
#include <stdlib.h>
#include <stdio.h>

static int g_heap_max = 65536;    /* 8192 on 4 MB DS (saves ~1.35 MB), 65536 on DSi/PC */
GMObj* gm_heap;
static uint16_t* free_list;       /* free handle stack (handles are 1..65535) */
static int free_top;
int gm_heap_live(void) { return g_heap_max - 1 - free_top; }   /* v1.0 perf: PC memlog */
static uint32_t* temp_list;       /* candidates for freeing at end of frame */
static int temp_n, temp_cap;
Value gm_strlit_vals[GM_NUM_STRINGS > 0 ? GM_NUM_STRINGS : 1];

static void heap_oom(void) {
    /* emergency: run gc now (unsafe if temporaries are live, but better than crash) */
    extern void gm_fatal(const char*);
    gm_fatal("heap handles exhausted");
}

static uint32_t h_alloc(void) {
    if (free_top <= 0) heap_oom();
    return free_list[--free_top];
}

static void temp_push(uint32_t h) {
    GMObj* o = &gm_heap[h];
    if (o->intemp || o->lit) return;
    o->intemp = 1;
    /* v2.3 OOM: if the temp list cannot grow, leave the object OUT of it (intemp back to 0) so it is still
       reference-counted normally instead of being written past the end of the array. */
    if ((temp_n >= temp_cap || !temp_list) && !GM_GROWM(temp_list, temp_cap, temp_n + 1, uint32_t, gm_is_lowmem() ? 512 : 4096)) { o->intemp = 0; return; }
    temp_list[temp_n++] = h;
}

void gm_heap_init(void) {
    g_heap_max = gm_is_lowmem() ? 4096 : 65536;
    gm_heap = (GMObj*)calloc((size_t)g_heap_max, sizeof(GMObj));
    free_list = (uint16_t*)malloc((size_t)g_heap_max * sizeof(uint16_t));
    { extern void gm_fatal(const char*); if (!gm_heap || !free_list) gm_fatal("out of memory (value heap)"); }   /* v2.3 OOM: boot-time */
    free_top = 0;
    for (int i = g_heap_max - 1; i >= 1; i--) free_list[free_top++] = (uint16_t)i;  /* 0 reserved */
    for (int i = 0; i < GM_NUM_STRINGS; i++) {
        uint32_t h = h_alloc();
        GMObj* o = &gm_heap[h];
        o->kind = 1; o->lit = 1; o->rc = 1;
        o->s.len = gm_strlits[i].len;
        o->s.p = (char*)gm_strlits[i].s;
        gm_strlit_vals[i].u = VBOX_TAG | h;
    }
}

static void obj_free(uint32_t h) {
    GMObj* o = &gm_heap[h];
    if (o->lit) return;
    if (o->kind == 1) {
        free(o->s.p);
    } else if (o->kind == 2) {
        for (int r = 0; r < o->a.rows; r++) {
            for (int i = 0; i < o->a.len[r]; i++) {
                Value v = o->a.row[r][i];
                if (v_isbox(v)) v_release(v);
            }
            free(o->a.row[r]);
        }
        free(o->a.row); free(o->a.len);
    }
    memset(o, 0, sizeof(*o));
    free_list[free_top++] = (uint16_t)h;
}

void gm_heap_frame_gc(void) {
    /* free objects with no references; objects freed may release children
       which get appended to the temp list during the loop */
    for (int i = 0; i < temp_n; i++) {
        uint32_t h = temp_list[i];
        GMObj* o = &gm_heap[h];
        o->intemp = 0;
        if (o->rc <= 0 && o->kind) obj_free(h);
    }
    temp_n = 0;
}

void v_retain(Value v) {
    if (!v_isbox(v)) return;
    gm_heap[v_handle(v)].rc++;
}

void v_release(Value v) {
    if (!v_isbox(v)) return;
    uint32_t h = v_handle(v);
    GMObj* o = &gm_heap[h];
    if (o->lit) return;
    if (--o->rc <= 0) temp_push(h);
}

Value v_str(const char* s, int len) {
    uint32_t h = h_alloc();
    GMObj* o = &gm_heap[h];
    o->kind = 1; o->rc = 0; o->lit = 0; o->intemp = 0;
    o->s.len = len;
    o->s.p = (char*)malloc(len + 1);
    if (!o->s.p) { gm_oom_note((uint32_t)len + 1); o->s.len = 0; temp_push(h); Value v; v.u = VBOX_TAG | h; return v; }   /* v2.3 OOM: empty string */
    if (len) memcpy(o->s.p, s, len);
    o->s.p[len] = 0;
    temp_push(h);
    Value v; v.u = VBOX_TAG | h;
    return v;
}

Value v_strz(const char* s) { return v_str(s, (int)strlen(s)); }

/* GM number -> string: integers without decimals, otherwise 2 decimals */
Value gm_real_to_string(gmreal r) {
    char buf[48];
    {   /* fast path: integral values below 2^24 (no double maths / printf) */
        union { float f; uint32_t u; } v; v.f = r;
        uint32_t ex = (v.u >> 23) & 0xFF;
        if (ex < 127 + 24 && (v.u & 0x7FFFFFFFu) != 0) {
            int32_t iv = gm_iround(r);
            if (ex >= 127 && (gmreal)iv == r) {
                char* p = buf + sizeof buf; *--p = 0;
                uint32_t a = iv < 0 ? (uint32_t)(-iv) : (uint32_t)iv;
                do { *--p = (char)('0' + a % 10); a /= 10; } while (a);
                if (iv < 0) *--p = '-';
                return v_str(p, (int)(buf + sizeof buf - 1 - p));
            }
        } else if ((v.u & 0x7FFFFFFFu) == 0) return v_strz("0");
    }
    if (r != r) return v_strz("NaN");
    double d = r;
    if (d == floor(d) && fabs(d) < 1e15) {
        snprintf(buf, sizeof buf, "%lld", (long long)d);
    } else {
        snprintf(buf, sizeof buf, "%.2f", d);
        /* GM keeps two decimals (e.g. 0.50) */
    }
    return v_strz(buf);
}

Value v_add(Value a, Value b) {
    if (v_isstr(a) && v_isstr(b)) {
        int la = v_slen(a), lb = v_slen(b);
        uint32_t h = h_alloc();
        GMObj* o = &gm_heap[h];
        o->kind = 1; o->rc = 0;
        o->s.len = la + lb;
        o->s.p = (char*)malloc(la + lb + 1);
        if (!o->s.p) { gm_oom_note((uint32_t)(la + lb + 1)); o->s.len = 0; temp_push(h); Value v; v.u = VBOX_TAG | h; return v; }   /* v2.3 OOM */
        memcpy(o->s.p, v_cstr(a), la);
        memcpy(o->s.p + la, v_cstr(b), lb);
        o->s.p[la + lb] = 0;
        temp_push(h);
        Value v; v.u = VBOX_TAG | h; return v;
    }
    if (v_isstr(a) || v_isstr(b)) {
        /* GM would error; be lenient: concatenate string forms */
        Value sa = v_isstr(a) ? a : gm_real_to_string(R(a));
        Value sb = v_isstr(b) ? b : gm_real_to_string(R(b));
        return v_add(sa, sb);
    }
    return VR(R(a) + R(b));
}

int v_eq(Value a, Value b) {
    int sa = v_isstr(a), sb = v_isstr(b);
    if (sa && sb) {
        int la = v_slen(a);
        return la == v_slen(b) && memcmp(v_cstr(a), v_cstr(b), la) == 0;
    }
    if (sa || sb) return 0;
    if (v_isarr(a) || v_isarr(b)) return a.u == b.u;
    return REQ(a.f, b.f);
}

int v_cmp(Value a, Value b) {
    int sa = v_isstr(a), sb = v_isstr(b);
    if (sa && sb) return strcmp(v_cstr(a), v_cstr(b));
    gmreal x = R(a), y = R(b);
    if (REQ(x, y)) return 0;
    return x < y ? -1 : 1;
}

/* ---------------- arrays ---------------- */
Value v_newarr(void) {
    uint32_t h = h_alloc();
    GMObj* o = &gm_heap[h];
    o->kind = 2; o->rc = 0;
    o->a.rows = 0; o->a.len = NULL; o->a.row = NULL;
    temp_push(h);
    Value v; v.u = VBOX_TAG | VBOX_ARRBIT | h;
    return v;
}

Value arr_get(Value a, gmreal fi0, gmreal fi1) {
    if (!v_isarr(a)) return VR(0);
    int i0 = (int)fi0, i1 = (int)fi1;
    GMObj* o = v_obj(a);
    if (i0 < 0 || i0 >= o->a.rows || i1 < 0 || i1 >= o->a.len[i0]) return VR(0);
    return o->a.row[i0][i1];
}

int arr_len(Value a) {
    if (!v_isarr(a)) return 0;
    GMObj* o = v_obj(a);
    return o->a.rows ? o->a.len[0] : 0;
}

Value* arr_slot(Value* slot, gmreal fi0, gmreal fi1) {
    static Value dummy;
    int i0 = (int)fi0, i1 = (int)fi1;
    if (i0 < 0 || i1 < 0 || i0 > 4096 || i1 > 65536) { dummy = VR(0); return &dummy; }
    if (!v_isarr(*slot)) {
        Value na = v_newarr();
        VSET(slot, na);
    }
    GMObj* o = v_obj(*slot);
    /* v2.3 OOM: an array that cannot be enlarged hands back a scratch cell. The script's write is lost
       (degraded), which is survivable; indexing a NULL row is not. */
    static Value oom_cell;
    if (i0 >= o->a.rows) {
        int nr = i0 + 1;
        int32_t* nlen = (int32_t*)realloc(o->a.len, nr * sizeof(int32_t));
        if (!nlen) { gm_oom_note((uint32_t)(nr * sizeof(int32_t))); oom_cell = VR(0); return &oom_cell; }
        o->a.len = nlen;
        Value** nrow = (Value**)realloc(o->a.row, nr * sizeof(Value*));
        if (!nrow) { gm_oom_note((uint32_t)(nr * sizeof(Value*))); oom_cell = VR(0); return &oom_cell; }
        o->a.row = nrow;
        for (int r = o->a.rows; r < nr; r++) { o->a.len[r] = 0; o->a.row[r] = NULL; }
        o->a.rows = nr;
    }
    if (i1 >= o->a.len[i0]) {
        int nl = i1 + 1;
        int cap = 8; while (cap < nl) cap <<= 1;
        Value* nr2 = (Value*)realloc(o->a.row[i0], cap * sizeof(Value));
        if (!nr2) { gm_oom_note((uint32_t)(cap * sizeof(Value))); oom_cell = VR(0); return &oom_cell; }
        o->a.row[i0] = nr2;
        for (int i = o->a.len[i0]; i < cap; i++) o->a.row[i0][i] = VR(0);
        o->a.len[i0] = nl;
    }
    return &o->a.row[i0][i1];
}
