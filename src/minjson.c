#include "minjson.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>

typedef struct {
    const char *p;
    const char *end;
    int err;
} jparser_t;

static void skip_ws(jparser_t *jp) {
    while (jp->p < jp->end &&
           (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\n' || *jp->p == '\r'))
        jp->p++;
}

static jval_t *new_val(jtype_t t) {
    jval_t *v = calloc(1, sizeof(*v));
    if (v) v->type = t;
    return v;
}

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    return q;
}

/* 解析 JSON 字符串（含引号），返回解码后的 malloc 字符串；失败 NULL。 */
static char *parse_string(jparser_t *jp) {
    if (jp->p >= jp->end || *jp->p != '"') { jp->err = 1; return NULL; }
    jp->p++;
    size_t cap = 32, n = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    while (jp->p < jp->end) {
        char c = *jp->p++;
        if (c == '"') { out[n] = 0; return out; }
        if (c == '\\') {
            if (jp->p >= jp->end) break;
            char e = *jp->p++;
            switch (e) {
                case '"':  c = '"'; break;
                case '\\': c = '\\'; break;
                case '/':  c = '/'; break;
                case 'b':  c = '\b'; break;
                case 'f':  c = '\f'; break;
                case 'n':  c = '\n'; break;
                case 'r':  c = '\r'; break;
                case 't':  c = '\t'; break;
                case 'u': {
                    if (jp->p + 4 > jp->end) { jp->err = 1; free(out); return NULL; }
                    unsigned cp = 0;
                    for (int i = 0; i < 4; i++) {
                        char h = *jp->p++;
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                        else { jp->err = 1; free(out); return NULL; }
                    }
                    /* 处理代理对 */
                    if (cp >= 0xD800 && cp <= 0xDBFF && jp->p + 6 <= jp->end &&
                        jp->p[0] == '\\' && jp->p[1] == 'u') {
                        jp->p += 2;
                        unsigned lo = 0;
                        for (int i = 0; i < 4; i++) {
                            char h = *jp->p++;
                            lo <<= 4;
                            if (h >= '0' && h <= '9') lo |= (unsigned)(h - '0');
                            else if (h >= 'a' && h <= 'f') lo |= (unsigned)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') lo |= (unsigned)(h - 'A' + 10);
                            else { jp->err = 1; free(out); return NULL; }
                        }
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    char utf[4];
                    int ulen;
                    if (cp < 0x80) { utf[0] = (char)cp; ulen = 1; }
                    else if (cp < 0x800) {
                        utf[0] = (char)(0xC0 | (cp >> 6));
                        utf[1] = (char)(0x80 | (cp & 0x3F)); ulen = 2;
                    } else if (cp < 0x10000) {
                        utf[0] = (char)(0xE0 | (cp >> 12));
                        utf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        utf[2] = (char)(0x80 | (cp & 0x3F)); ulen = 3;
                    } else {
                        utf[0] = (char)(0xF0 | (cp >> 18));
                        utf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
                        utf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        utf[3] = (char)(0x80 | (cp & 0x3F)); ulen = 4;
                    }
                    if (n + (size_t)ulen + 1 > cap) {
                        while (n + (size_t)ulen + 1 > cap) cap *= 2;
                        char *no = xrealloc(out, cap); if (!no) { free(out); return NULL; }
                        out = no;
                    }
                    memcpy(out + n, utf, (size_t)ulen); n += (size_t)ulen;
                    continue;
                }
                default: jp->err = 1; free(out); return NULL;
            }
        }
        if (n + 2 > cap) { cap = n + 2; char *no = xrealloc(out, cap); if (!no) { free(out); return NULL; } out = no; }
        out[n++] = c;
    }
    jp->err = 1;
    free(out);
    return NULL;
}

static jval_t *parse_value(jparser_t *jp);

static int parse_literal(jparser_t *jp, const char *lit, jtype_t t) {
    size_t l = strlen(lit);
    if ((size_t)(jp->end - jp->p) < l || memcmp(jp->p, lit, l) != 0) { jp->err = 1; return -1; }
    jp->p += l;
    (void)t;
    return 0;
}

static jval_t *parse_number(jparser_t *jp) {
    const char *start = jp->p;
    if (jp->p < jp->end && (*jp->p == '-' || *jp->p == '+')) jp->p++;
    int digits = 0;
    while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) { jp->p++; digits++; }
    if (jp->p < jp->end && *jp->p == '.') {
        jp->p++;
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) { jp->p++; digits++; }
    }
    if (jp->p < jp->end && (*jp->p == 'e' || *jp->p == 'E')) {
        jp->p++;
        if (jp->p < jp->end && (*jp->p == '+' || *jp->p == '-')) jp->p++;
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) jp->p++;
    }
    if (digits == 0) { jp->err = 1; return NULL; }
    jval_t *v = new_val(J_NUM);
    if (!v) return NULL;
    char tmp[64];
    size_t len = (size_t)(jp->p - start);
    if (len >= sizeof tmp) len = sizeof tmp - 1;
    memcpy(tmp, start, len); tmp[len] = 0;
    v->number = strtod(tmp, NULL);
    return v;
}

static jval_t *parse_object(jparser_t *jp) {
    jval_t *v = new_val(J_OBJ);
    if (!v) return NULL;
    jp->p++; /* { */
    skip_ws(jp);
    if (jp->p < jp->end && *jp->p == '}') { jp->p++; return v; }
    for (;;) {
        skip_ws(jp);
        char *key = parse_string(jp);
        if (!key) { json_free(v); return NULL; }
        skip_ws(jp);
        if (jp->p >= jp->end || *jp->p != ':') { free(key); json_free(v); jp->err = 1; return NULL; }
        jp->p++;
        skip_ws(jp);
        jval_t *val = parse_value(jp);
        if (!val) { free(key); json_free(v); return NULL; }
        if (v->npairs == v->pair_cap) {
            size_t nc = v->pair_cap ? v->pair_cap * 2 : 8;
            struct jpair *np = xrealloc(v->pairs, nc * sizeof(*np));
            if (!np) { free(key); json_free(val); json_free(v); return NULL; }
            v->pairs = np; v->pair_cap = nc;
        }
        v->pairs[v->npairs].key = key;
        v->pairs[v->npairs].val = val;
        v->npairs++;
        skip_ws(jp);
        if (jp->p >= jp->end) { json_free(v); jp->err = 1; return NULL; }
        if (*jp->p == ',') { jp->p++; continue; }
        if (*jp->p == '}') { jp->p++; return v; }
        json_free(v); jp->err = 1; return NULL;
    }
}

static jval_t *parse_array(jparser_t *jp) {
    jval_t *v = new_val(J_ARR);
    if (!v) return NULL;
    jp->p++; /* [ */
    skip_ws(jp);
    if (jp->p < jp->end && *jp->p == ']') { jp->p++; return v; }
    for (;;) {
        skip_ws(jp);
        jval_t *it = parse_value(jp);
        if (!it) { json_free(v); return NULL; }
        if (v->nitems == v->item_cap) {
            size_t nc = v->item_cap ? v->item_cap * 2 : 8;
            jval_t **ni = xrealloc(v->items, nc * sizeof(*ni));
            if (!ni) { json_free(it); json_free(v); return NULL; }
            v->items = ni; v->item_cap = nc;
        }
        v->items[v->nitems++] = it;
        skip_ws(jp);
        if (jp->p >= jp->end) { json_free(v); jp->err = 1; return NULL; }
        if (*jp->p == ',') { jp->p++; continue; }
        if (*jp->p == ']') { jp->p++; return v; }
        json_free(v); jp->err = 1; return NULL;
    }
}

static jval_t *parse_value(jparser_t *jp) {
    skip_ws(jp);
    if (jp->p >= jp->end) { jp->err = 1; return NULL; }
    char c = *jp->p;
    if (c == '{') return parse_object(jp);
    if (c == '[') return parse_array(jp);
    if (c == '"') {
        char *s = parse_string(jp);
        if (!s) return NULL;
        jval_t *v = new_val(J_STR);
        if (!v) { free(s); return NULL; }
        v->str = s;
        return v;
    }
    if (c == 't') {
        if (parse_literal(jp, "true", J_BOOL) != 0) return NULL;
        jval_t *v = new_val(J_BOOL); if (!v) return NULL; v->boolean = 1; return v;
    }
    if (c == 'f') {
        if (parse_literal(jp, "false", J_BOOL) != 0) return NULL;
        jval_t *v = new_val(J_BOOL); if (!v) return NULL; v->boolean = 0; return v;
    }
    if (c == 'n') {
        if (parse_literal(jp, "null", J_NULL) != 0) return NULL;
        return new_val(J_NULL);
    }
    if (c == '-' || (c >= '0' && c <= '9')) return parse_number(jp);
    jp->err = 1;
    return NULL;
}

jval_t *json_parse(const char *text, size_t len) {
    if (!text) return NULL;
    jparser_t jp = { text, text + len, 0 };
    jval_t *v = parse_value(&jp);
    if (!v || jp.err) { json_free(v); return NULL; }
    skip_ws(&jp);
    if (jp.p != jp.end) { json_free(v); return NULL; }
    return v;
}

void json_free(jval_t *v) {
    if (!v) return;
    if (v->type == J_STR) free(v->str);
    if (v->type == J_OBJ) {
        for (size_t i = 0; i < v->npairs; i++) {
            free(v->pairs[i].key);
            json_free(v->pairs[i].val);
        }
        free(v->pairs);
    }
    if (v->type == J_ARR) {
        for (size_t i = 0; i < v->nitems; i++) json_free(v->items[i]);
        free(v->items);
    }
    free(v);
}

const jval_t *json_obj_get(const jval_t *obj, const char *key) {
    if (!obj || obj->type != J_OBJ || !key) return NULL;
    for (size_t i = 0; i < obj->npairs; i++)
        if (strcmp(obj->pairs[i].key, key) == 0) return obj->pairs[i].val;
    return NULL;
}

const char *json_str(const jval_t *v) {
    return v && v->type == J_STR ? v->str : NULL;
}

void json_write_escaped(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"':  fputs("\\\"", out); break;
            case '\\': fputs("\\\\", out); break;
            case '\b': fputs("\\b", out); break;
            case '\f': fputs("\\f", out); break;
            case '\n': fputs("\\n", out); break;
            case '\r': fputs("\\r", out); break;
            case '\t': fputs("\\t", out); break;
            default:
                if (*p < 0x20) fprintf(out, "\\u%04x", *p);
                else fputc((int)*p, out);
        }
    }
    fputc('"', out);
}

static void dump_val(FILE *out, const jval_t *v) {
    if (!v) { fputs("null", out); return; }
    switch (v->type) {
        case J_NULL: fputs("null", out); break;
        case J_BOOL: fputs(v->boolean ? "true" : "false", out); break;
        case J_NUM: {
            char tmp[64];
            snprintf(tmp, sizeof tmp, "%g", v->number);
            fputs(tmp, out);
            break;
        }
        case J_STR: json_write_escaped(out, v->str ? v->str : ""); break;
        case J_OBJ: {
            fputc('{', out);
            for (size_t i = 0; i < v->npairs; i++) {
                if (i) fputc(',', out);
                json_write_escaped(out, v->pairs[i].key);
                fputc(':', out);
                dump_val(out, v->pairs[i].val);
            }
            fputc('}', out);
            break;
        }
        case J_ARR: {
            fputc('[', out);
            for (size_t i = 0; i < v->nitems; i++) {
                if (i) fputc(',', out);
                dump_val(out, v->items[i]);
            }
            fputc(']', out);
            break;
        }
    }
}

char *json_dump(const jval_t *v) {
    FILE *f = tmpfile();
    if (!f) return NULL;
    dump_val(f, v);
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)n, f);
    buf[rd] = 0;
    fclose(f);
    return buf;
}
