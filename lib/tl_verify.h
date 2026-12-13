/*
 * tl_verify - checks every claim in a tl_copilot model answer against the real /dev/tl counters (lib/tl_facts.h) before
 * anything is shown to the operator. Portable C11, no QNX headers, no heap. The model is untrusted input: any byte
 * sequence must give a bounded report and counts, never a crash (host tests feed deliberately wrong answers).
 *
 * Answer format (constrained output; vm/copilot/answer.gbnf makes llama.cpp emit exactly this shape):
 *   {"health":"ok|degraded|critical",
 *    "claims":[{"name":"<counter>","scope":"total|window","value":<integer>}, ...],
 *    "checks":["cable_noise"|"board_reset"|"serial_port"|"frame_loss"|"protocol_version"|"none", ...],
 *    "note":"<short text, no digits>"}
 *
 * Verdicts, one per checkable item:
 *   VERIFIED   the item matches the counters (shown as is)
 *   CORRECTED  a number or the health word is wrong; the counter's value is shown instead, with what the model said
 *   REJECTED   the item cannot be true or cannot be checked (unknown counter, fact unavailable, a check whose
 *              precondition is false, a note sentence that contradicts the counters, a number in free text, a malformed
 *              item, an unknown key); it is removed and listed as rejected
 *   UNCHECKED  a note sentence with no checkable keyword; shown, marked "(not checked)"
 * An answer that is not one JSON object is rejected whole (rejected=1).
 *
 * Health: compared with tl_facts_health(). Checks: each has a precondition on the counters (tl_verify.c check_table).
 * Note sentences: a keyword table maps words (restart, lost, crc, stall, overrun, error, alarm, healthy, ...) to a
 * condition on the counters, judged within the keyword's clause: a determiner negator (no, without, zero, none, ...)
 * before it, or a verb negator (not, never, n't) anywhere in the clause, expects the condition to be false. A number in
 * digits or words, or a sentence over 64 words, rejects the sentence. This is a heuristic for short operator notes, not language understanding;
 * docs/copilot.md lists the limits.
 */
#ifndef TL_VERIFY_H
#define TL_VERIFY_H

#include <stddef.h>

#include "tl_facts.h"

typedef struct {
    int verified;
    int corrected;
    int rejected;
    int unchecked;
    int health;      /* the health word of the counters (tl_health), whatever the model said */
    int health_mark; /* how the model's health word was judged: TL_VMARK_* */
} tl_vcounts;

enum { TL_VMARK_VERIFIED = 0, TL_VMARK_CORRECTED = 1, TL_VMARK_REJECTED = 2 };
/* "verified" / "corrected" / "rejected" (rejected: no valid health word, or the whole answer was rejected). */
const char *tl_vmark_name(int mark);

/* The one-line summary of a judged answer, written by the copilot as the LAST line of its log entry (src/tl_copilot.c)
 * and shown by the operator view (lib/tl_view.h). It holds only what the verifier produced, never model text:
 *   COPILOT_SUMMARY health=<ok|degraded|critical> model_word=<verified|corrected|rejected> verified=<n> corrected=<n>
 *   rejected=<n> unchecked=<n> source=<llm|file>
 * Ends with a newline. Returns the length written without the terminator (0 if cap is too small or source is neither
 * word). */
size_t tl_verify_summary(const tl_vcounts *c, const char *source, char *out, size_t cap);

/* Verify the answer and write the operator report (text lines, NUL-terminated, truncated to cap) and the counts.
 * Returns 0 if the answer was a JSON object (items judged one by one), -1 if it was rejected whole. */
int tl_verify_answer(const tl_facts_t *facts, const char *answer, size_t len, char *report, size_t cap, tl_vcounts *counts);

/* Operator text for a check id ("cable_noise" -> "Check the cable, ..."), or NULL if unknown. Length n. */
const char *tl_check_text(const char *id, size_t n);

#endif
