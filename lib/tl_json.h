/*
 * tl_json - a small strict JSON tokenizer for the model's answer (tl_copilot). Portable C11, no heap, no recursion.
 *
 * tl_json_parse() checks that the text is exactly one JSON value (RFC 8259 grammar: objects, arrays, strings with escapes,
 * numbers, true/false/null; whitespace around) and fills a flat token array in document order. A container token's
 * 'size' is its number of direct children (an object member counts once: the key token is the child, and the key's value
 * follows the key). Strings are referenced in place (start/end exclude the quotes, escapes are not decoded).
 * Errors: TL_JSON_ESYNTAX (not valid JSON or trailing data), TL_JSON_ENOMEM (more tokens than the caller's array),
 * TL_JSON_EDEPTH (nesting deeper than TL_JSON_MAX_DEPTH).
 */
#ifndef TL_JSON_H
#define TL_JSON_H

#include <stddef.h>

#define TL_JSON_MAX_DEPTH 16

typedef enum { TL_JSON_OBJECT, TL_JSON_ARRAY, TL_JSON_STRING, TL_JSON_NUMBER, TL_JSON_TRUE, TL_JSON_FALSE, TL_JSON_NULL } tl_json_type;

enum { TL_JSON_ESYNTAX = -1, TL_JSON_ENOMEM = -2, TL_JSON_EDEPTH = -3 };

typedef struct {
    tl_json_type type;
    size_t start, end; /* byte range in the text; for strings without the quotes */
    int size;          /* direct children of an object (keys) or array (elements); 0 otherwise */
    int parent;        /* index of the enclosing container or key, -1 for the root */
} tl_json_tok;

/* Returns the number of tokens (>= 1) or a negative TL_JSON_E* code. */
int tl_json_parse(const char *text, size_t len, tl_json_tok *toks, int max_toks);

/* Index of the token after the whole subtree that starts at tok i (skips a container's children, a key's value). */
int tl_json_skip(const tl_json_tok *toks, int ntok, int i);

/* In an object token obj, the index of the VALUE of member 'key' (exact match on the raw key bytes), or -1. */
int tl_json_member(const char *text, const tl_json_tok *toks, int ntok, int obj, const char *key);

/* 1 if string token i equals s exactly (raw bytes), else 0. */
int tl_json_streq(const char *text, const tl_json_tok *t, const char *s);

/* Integer value of a NUMBER token without fraction or exponent and within +-10^15. Returns 0 and sets *out, or -1. */
int tl_json_int(const char *text, const tl_json_tok *t, long long *out);

#endif
