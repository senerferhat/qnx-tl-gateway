/* tl_json - see tl_json.h. Portable C11. */
#include "tl_json.h"

#include <string.h>

enum need { NEED_VALUE, NEED_VALUE_OR_CLOSE_ARR, NEED_KEY, NEED_KEY_OR_CLOSE_OBJ, NEED_COLON, NEED_COMMA_OR_CLOSE, DONE };

static int is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_hex(char c)
{
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* p at the opening quote. On success returns the index of the closing quote. */
static long scan_string(const char *s, size_t len, size_t p)
{
    size_t i = p + 1;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') {
            return (long)i;
        }
        if (c < 0x20) {
            return -1;
        }
        if (c == '\\') {
            if (i + 1 >= len) {
                return -1;
            }
            char e = s[i + 1];
            if (e == 'u') {
                if (i + 5 >= len || !is_hex(s[i + 2]) || !is_hex(s[i + 3]) || !is_hex(s[i + 4]) || !is_hex(s[i + 5])) {
                    return -1;
                }
                i += 6;
                continue;
            }
            if (strchr("\"\\/bfnrt", e) == NULL || e == '\0') {
                return -1;
            }
            i += 2;
            continue;
        }
        i++;
    }
    return -1;
}

/* p at the first character of a number. On success returns the index one past it. */
static long scan_number(const char *s, size_t len, size_t p)
{
    size_t i = p;
    if (i < len && s[i] == '-') {
        i++;
    }
    if (i >= len || !is_digit(s[i])) {
        return -1;
    }
    if (s[i] == '0') {
        i++;
    } else {
        while (i < len && is_digit(s[i])) {
            i++;
        }
    }
    if (i < len && s[i] == '.') {
        i++;
        if (i >= len || !is_digit(s[i])) {
            return -1;
        }
        while (i < len && is_digit(s[i])) {
            i++;
        }
    }
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < len && (s[i] == '+' || s[i] == '-')) {
            i++;
        }
        if (i >= len || !is_digit(s[i])) {
            return -1;
        }
        while (i < len && is_digit(s[i])) {
            i++;
        }
    }
    return (long)i;
}

int tl_json_parse(const char *text, size_t len, tl_json_tok *toks, int max_toks)
{
    int stack[TL_JSON_MAX_DEPTH] = {0};
    int depth = 0;
    int n = 0;
    int pending_key = -1;
    enum need need = NEED_VALUE;
    size_t i = 0;

    if (text == NULL || toks == NULL || max_toks <= 0) {
        return TL_JSON_ENOMEM;
    }
    while (i < len) {
        char c = text[i];
        if (is_ws(c)) {
            i++;
            continue;
        }
        if (need == DONE) {
            return TL_JSON_ESYNTAX; /* trailing data */
        }
        if (need == NEED_COLON) {
            if (c != ':') {
                return TL_JSON_ESYNTAX;
            }
            need = NEED_VALUE;
            i++;
            continue;
        }
        if (need == NEED_COMMA_OR_CLOSE) {
            if (depth <= 0) {
                return TL_JSON_ESYNTAX; /* cannot happen: these states are only entered inside a container */
            }
            int top = stack[depth - 1];
            if (c == ',') {
                need = toks[top].type == TL_JSON_OBJECT ? NEED_KEY : NEED_VALUE;
                i++;
                continue;
            }
            if ((c == '}' && toks[top].type == TL_JSON_OBJECT) || (c == ']' && toks[top].type == TL_JSON_ARRAY)) {
                toks[top].end = i + 1;
                depth--;
                need = depth == 0 ? DONE : NEED_COMMA_OR_CLOSE;
                i++;
                continue;
            }
            return TL_JSON_ESYNTAX;
        }
        if (need == NEED_KEY || need == NEED_KEY_OR_CLOSE_OBJ) {
            if (depth <= 0) {
                return TL_JSON_ESYNTAX; /* cannot happen: these states are only entered inside a container */
            }
            int top = stack[depth - 1];
            if (c == '}' && need == NEED_KEY_OR_CLOSE_OBJ) {
                toks[top].end = i + 1;
                depth--;
                need = depth == 0 ? DONE : NEED_COMMA_OR_CLOSE;
                i++;
                continue;
            }
            if (c != '"') {
                return TL_JSON_ESYNTAX;
            }
            long q = scan_string(text, len, i);
            if (q < 0) {
                return TL_JSON_ESYNTAX;
            }
            if (n >= max_toks) {
                return TL_JSON_ENOMEM;
            }
            toks[n] = (tl_json_tok){TL_JSON_STRING, i + 1, (size_t)q, 0, top};
            toks[top].size++;
            pending_key = n++;
            need = NEED_COLON;
            i = (size_t)q + 1;
            continue;
        }
        /* NEED_VALUE or NEED_VALUE_OR_CLOSE_ARR */
        if (c == ']' && need == NEED_VALUE_OR_CLOSE_ARR) {
            if (depth <= 0) {
                return TL_JSON_ESYNTAX; /* cannot happen: these states are only entered inside a container */
            }
            int top = stack[depth - 1];
            toks[top].end = i + 1;
            depth--;
            need = depth == 0 ? DONE : NEED_COMMA_OR_CLOSE;
            i++;
            continue;
        }
        int parent = -1;
        if (depth > 0) {
            if (depth <= 0) {
                return TL_JSON_ESYNTAX; /* cannot happen: these states are only entered inside a container */
            }
            int top = stack[depth - 1];
            if (toks[top].type == TL_JSON_OBJECT) {
                parent = pending_key;
                pending_key = -1;
            } else {
                parent = top;
                toks[top].size++;
            }
        }
        if (n >= max_toks) {
            return TL_JSON_ENOMEM;
        }
        if (c == '{' || c == '[') {
            if (depth >= TL_JSON_MAX_DEPTH) {
                return TL_JSON_EDEPTH;
            }
            toks[n] = (tl_json_tok){c == '{' ? TL_JSON_OBJECT : TL_JSON_ARRAY, i, i + 1, 0, parent};
            stack[depth++] = n++;
            need = c == '{' ? NEED_KEY_OR_CLOSE_OBJ : NEED_VALUE_OR_CLOSE_ARR;
            i++;
            continue;
        }
        if (c == '"') {
            long q = scan_string(text, len, i);
            if (q < 0) {
                return TL_JSON_ESYNTAX;
            }
            toks[n++] = (tl_json_tok){TL_JSON_STRING, i + 1, (size_t)q, 0, parent};
            i = (size_t)q + 1;
        } else if (c == '-' || is_digit(c)) {
            long e = scan_number(text, len, i);
            if (e < 0) {
                return TL_JSON_ESYNTAX;
            }
            toks[n++] = (tl_json_tok){TL_JSON_NUMBER, i, (size_t)e, 0, parent};
            i = (size_t)e;
        } else {
            static const struct {
                const char *w;
                tl_json_type t;
            } lit[] = {{"true", TL_JSON_TRUE}, {"false", TL_JSON_FALSE}, {"null", TL_JSON_NULL}};
            int ok = 0;
            for (size_t k = 0; k < sizeof lit / sizeof lit[0]; k++) {
                size_t wl = strlen(lit[k].w);
                if (len - i >= wl && memcmp(text + i, lit[k].w, wl) == 0) {
                    toks[n++] = (tl_json_tok){lit[k].t, i, i + wl, 0, parent};
                    i += wl;
                    ok = 1;
                    break;
                }
            }
            if (!ok) {
                return TL_JSON_ESYNTAX;
            }
        }
        need = depth == 0 ? DONE : NEED_COMMA_OR_CLOSE;
    }
    return need == DONE ? n : TL_JSON_ESYNTAX;
}

static int is_descendant(const tl_json_tok *toks, int j, int i)
{
    int p = toks[j].parent;
    while (p >= 0) {
        if (p == i) {
            return 1;
        }
        p = toks[p].parent;
    }
    return 0;
}

int tl_json_skip(const tl_json_tok *toks, int ntok, int i)
{
    int j = i + 1;
    while (j < ntok && is_descendant(toks, j, i)) {
        j++;
    }
    return j;
}

int tl_json_streq(const char *text, const tl_json_tok *t, const char *s)
{
    size_t n = strlen(s);
    return t->type == TL_JSON_STRING && t->end - t->start == n && memcmp(text + t->start, s, n) == 0;
}

int tl_json_member(const char *text, const tl_json_tok *toks, int ntok, int obj, const char *key)
{
    if (obj < 0 || obj >= ntok || toks[obj].type != TL_JSON_OBJECT) {
        return -1;
    }
    int j = obj + 1;
    for (int k = 0; k < toks[obj].size && j < ntok; k++) {
        if (tl_json_streq(text, &toks[j], key) && j + 1 < ntok && toks[j + 1].parent == j) {
            return j + 1;
        }
        j = tl_json_skip(toks, ntok, j);
    }
    return -1;
}

int tl_json_int(const char *text, const tl_json_tok *t, long long *out)
{
    if (t->type != TL_JSON_NUMBER) {
        return -1;
    }
    size_t i = t->start;
    int neg = 0;
    long long v = 0;
    if (text[i] == '-') {
        neg = 1;
        i++;
    }
    if (t->end - i > 16) {
        return -1;
    }
    for (; i < t->end; i++) {
        if (!is_digit(text[i])) {
            return -1; /* fraction or exponent */
        }
        v = v * 10 + (text[i] - '0');
    }
    if (v > 1000000000000000LL) {
        return -1;
    }
    *out = neg ? -v : v;
    return 0;
}
