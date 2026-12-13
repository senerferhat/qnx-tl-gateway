/*
 * tl_view.h - text dashboard of the gateway (portable C11, no QNX headers, no heap).
 *
 * Input: the /dev/tl status line (src/tl_gw.c format_stats) and, if there is one, tl_policy's status file line (-o; health
 * score, model verdicts, proposals). Both are "key=value key=value ..." lines. Output: a fixed block of text, one section per
 * concern, counts only (no rates, no timing):
 *   LINK    frames, lost, errors, alarms, input state, sender restarts, ring restarts
 *   BATTERY the last battery frame (type 0x03): pack mV, current mA, SoC %, temperature 0.01 degC, alarm bits and their
 *           names, battery frame count, alarm edges, bad battery frames. Labelled "synthetic replay from node": the node
 *           replays a synthetic pack, there is no battery on the bench.
 *   HEALTH  level and score (from tl_policy), level changes
 *   MODEL   last probability (permille), warnings, failure onsets, onsets warned before they began, false warnings
 *   GUARD   proposals, accepted, written, acked, retries, node_unresponsive, rejected (total and per reason), last verdict,
 *           node mode and period from the last ack
 * A field missing from a line is shown as "-" (an older tl_gw, or no tl_policy running).
 *
 * The operator view (tl_dash_render_view) adds, around those sections:
 *   STATE   one row that sums the screen up: link word (up / silent / input_error / ended / unreadable), frames lost,
 *           alarms, health level, guard on or off, the command in flight
 *   ALARMS  the last three alarms tl_watch printed (its output file): its own count n=, what grew since the alarm before
 *           (node silent, board restarted and its cause, frames lost, decode error, input error, node unresponsive,
 *           battery alarm bit, ring overrun) and the frames / lost / alarms counts of that moment
 *   GUARD   two more rows: the command in flight (the line's cmd_inflight= field) and the last four verdicts from tl_gw's
 *           own log ("tl_gw: guard proposal op= arg= verdict=")
 *   COPILOT the last line of the copilot's log when it is a COPILOT_SUMMARY line (src/tl_copilot.c writes it after the
 *           verifier ran: the health word from the counters, how the model's word was judged, the verifier's counts).
 *           Display only: nothing reads this row back, so the copilot gains no path to the guard or the node through it.
 * With ansi set, section labels are bold and state words green / yellow / red (SGR sequences only: removing every
 * "ESC [ ... m" from the ANSI text gives the plain text byte for byte; tests/test_tl_view.c checks that).
 * Every value is copied from a file another process wrote (tl_policy and the copilot are untrusted), so each byte outside
 * printable ASCII 0x21..0x7e is shown as '?': no escape sequence from such a file reaches the operator's terminal.
 */
#ifndef TL_VIEW_H
#define TL_VIEW_H

#include <stddef.h>

/* Copy the value of `key` in a "k=v k=v" line into out (at most cap-1 bytes, always terminated). The key must start the line
 * or follow a space, so "frames_ok" does not match inside "x_frames_ok". Returns 1 if found, 0 if not (out = "-"). */
int tl_kv_get(const char *line, const char *key, char *out, size_t cap);

/* Render the view from the two lines alone, plain text (no tl_watch output, no tl_gw log, no copilot log). gw_line may be
 * NULL or empty (gateway not readable), pol_line may be NULL (no tl_policy). Returns the length written (always
 * terminated; cut at cap-1 if too small). */
size_t tl_dash_render(const char *gw_line, const char *pol_line, char *out, size_t cap);

/* Input of the operator view. Every pointer may be NULL (that source was not given or could not be read). The three
 * *_text members are the tail of a text file (whole lines, newest last); only the first TL_VIEW_LINE-1 bytes of a line
 * are looked at. The renderer keeps two line buffers in static storage: one caller at a time. */
#define TL_VIEW_LINE 4096
typedef struct {
    const char *gw_line;      /* the /dev/tl status line */
    const char *pol_line;     /* tl_policy's status file line */
    const char *watch_text;   /* tl_watch's output (TL_ALARM lines) */
    const char *gwlog_text;   /* tl_gw's log, its stderr (guard proposal lines) */
    const char *copilot_text; /* the copilot's log (-o); only its last line is used */
    int ansi;                 /* 1: SGR colours, 0: plain text */
} tl_dash_in_t;

/* Render the operator view. Returns the length written (always terminated; cut at cap-1 if too small). */
size_t tl_dash_render_view(const tl_dash_in_t *in, char *out, size_t cap);

#endif /* TL_VIEW_H */
