/* Host tests of lib/tl_facts, lib/tl_json and lib/tl_verify (tl_copilot): the verifier is fed deliberately wrong model
 * answers and must correct or reject every wrong claim. Built by gate.ps1 with ASan + UBSan. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tl_facts.h"
#include "tl_json.h"
#include "tl_verify.h"
#include "tl_view.h"

static int failures;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                               \
        }                                                                             \
    } while (0)

/* A real /dev/tl line shape (src/tl_gw.c format_stats). */
static const char *LINE_START =
    "frames_ok=1000 err_crc=0 err_cobs=0 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=0 "
    "seq_unexpected=0 first_seq=52152 last_seq=53151 sync_discarded=17 alarms=0 sender_restarts=0 reset_cause=- "
    "prev_fault=- overruns=0 restarts_resumed=0 pid=4100 input_err=0 eof=0 input_stall=0\n";
static const char *LINE_CLEAN =
    "frames_ok=6000 err_crc=0 err_cobs=0 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=0 "
    "seq_unexpected=0 first_seq=52152 last_seq=58151 sync_discarded=17 alarms=0 sender_restarts=0 reset_cause=- "
    "prev_fault=- overruns=0 restarts_resumed=2 pid=4100 input_err=0 eof=0 input_stall=0\n";
static const char *LINE_CRC =
    "frames_ok=6000 err_crc=2 err_cobs=0 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=2 "
    "seq_unexpected=0 first_seq=52152 last_seq=58151 sync_discarded=17 alarms=2 sender_restarts=0 reset_cause=- "
    "prev_fault=- overruns=0 restarts_resumed=0 pid=4100 input_err=0 eof=0 input_stall=0\n";
static const char *LINE_RESET =
    "frames_ok=6000 err_crc=0 err_cobs=1 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=0 "
    "seq_unexpected=0 first_seq=1 last_seq=4999 sync_discarded=17 alarms=1 sender_restarts=1 reset_cause=pin "
    "prev_fault=0 overruns=0 restarts_resumed=0 pid=4100 input_err=0 eof=0 input_stall=0\n";

static tl_facts_t facts(const char *start, const char *end)
{
    tl_facts_t f;
    memset(&f, 0, sizeof f);
    if (start != NULL) {
        f.have_start = tl_facts_parse(start, &f.start) > 0;
    }
    (void)tl_facts_parse(end, &f.end);
    return f;
}

static char report[8192];

static tl_vcounts run(const tl_facts_t *f, const char *answer, int *rc)
{
    tl_vcounts c;
    *rc = tl_verify_answer(f, answer, strlen(answer), report, sizeof report, &c);
    return c;
}

static int has(const char *s)
{
    return strstr(report, s) != NULL;
}

static void test_facts(void)
{
    tl_facts_snap_t s;
    CHECK(tl_facts_parse(LINE_CRC, &s) == 17);
    CHECK(s.v[TL_F_FRAMES_OK] == 6000 && s.v[TL_F_ERR_CRC] == 2 && s.v[TL_F_SEQ_LOST] == 2 && s.v[TL_F_ALARMS] == 2);
    CHECK(tl_facts_parse("hello world", &s) == 0);
    CHECK(tl_facts_parse("frames_ok=12x err_crc=-3 alarms=99999999999999999999", &s) == 1); /* only err_crc parses */
    CHECK(s.present[TL_F_ERR_CRC] && s.v[TL_F_ERR_CRC] == -3 && !s.present[TL_F_FRAMES_OK] && !s.present[TL_F_ALARMS]);
    CHECK(tl_facts_parse(NULL, &s) == 0);

    tl_facts_t f = facts(LINE_START, LINE_CRC);
    long long v;
    CHECK(tl_fact_get(&f, TL_F_FRAMES_OK, TL_SCOPE_WINDOW, &v) == 0 && v == 5000);
    CHECK(tl_fact_get(&f, TL_F_FRAMES_OK, TL_SCOPE_TOTAL, &v) == 0 && v == 6000);
    CHECK(tl_fact_get(&f, TL_F_INPUT_ERR, TL_SCOPE_WINDOW, &v) == 0 && v == 0);
    CHECK(tl_facts_health(&f) == TL_HEALTH_CRITICAL); /* seq_lost grew */

    tl_facts_t one = facts(NULL, LINE_CLEAN);
    CHECK(tl_fact_get(&one, TL_F_FRAMES_OK, TL_SCOPE_WINDOW, &v) == -1);
    CHECK(tl_fact_get(&one, TL_F_FRAMES_OK, TL_SCOPE_TOTAL, &v) == 0 && v == 6000);

    tl_facts_t down = facts(LINE_CLEAN, LINE_START); /* counters went down: delta unknown, not negative */
    CHECK(tl_fact_get(&down, TL_F_FRAMES_OK, TL_SCOPE_WINDOW, &v) == -1);

    CHECK(tl_facts_health(&(tl_facts_t){0}) == TL_HEALTH_OK);
    tl_facts_t clean = facts(LINE_START, LINE_CLEAN);
    CHECK(tl_facts_health(&clean) == TL_HEALTH_OK);
    tl_facts_t reset = facts(LINE_START, LINE_RESET);
    CHECK(tl_facts_health(&reset) == TL_HEALTH_DEGRADED);
    tl_facts_t stall = facts(NULL, "input_stall=1 frames_ok=5");
    CHECK(tl_facts_health(&stall) == TL_HEALTH_CRITICAL);
    tl_facts_t one_crc = facts(NULL, LINE_CRC); /* one line: the rule reads the totals */
    CHECK(tl_facts_health(&one_crc) == TL_HEALTH_CRITICAL);
    tl_facts_t one_alarm = facts(NULL, "alarms=1 seq_lost=0 frames_ok=9");
    CHECK(tl_facts_health(&one_alarm) == TL_HEALTH_DEGRADED);
    tl_facts_t ierr = facts(NULL, "input_err=5");
    CHECK(tl_facts_health(&ierr) == TL_HEALTH_CRITICAL);

    char sheet[2048];
    size_t n = tl_facts_sheet(&f, sheet, sizeof sheet);
    CHECK(n > 0 && strstr(sheet, "err_crc total=2 window=2\n") != NULL && strstr(sheet, "input_stall now=0\n") != NULL);
    char tiny[40];
    n = tl_facts_sheet(&f, tiny, sizeof tiny);
    CHECK(n < sizeof tiny && tiny[n] == '\0' && strchr(tiny, '\n') != NULL);
    CHECK(tl_health_lookup("degraded", 8) == TL_HEALTH_DEGRADED && tl_health_lookup("fine", 4) == -1);
}

static void test_json(void)
{
    tl_json_tok t[64];
    const char *a = " {\"a\": [1, -2.5e3, \"x\\\"y\\u00e9\"], \"b\": {\"c\": true, \"d\": null}, \"e\": false} ";
    int n = tl_json_parse(a, strlen(a), t, 64);
    CHECK(n == 14);
    CHECK(t[0].type == TL_JSON_OBJECT && t[0].size == 3 && t[0].parent == -1);
    int ia = tl_json_member(a, t, n, 0, "a");
    CHECK(ia == 2 && t[ia].type == TL_JSON_ARRAY && t[ia].size == 3);
    long long v;
    CHECK(tl_json_int(a, &t[3], &v) == 0 && v == 1);
    CHECK(tl_json_int(a, &t[4], &v) == -1); /* -2.5e3 is not an integer */
    int ib = tl_json_member(a, t, n, 0, "b");
    CHECK(ib >= 0 && t[ib].type == TL_JSON_OBJECT && t[ib].size == 2);
    CHECK(tl_json_member(a, t, n, ib, "d") >= 0 && t[tl_json_member(a, t, n, ib, "d")].type == TL_JSON_NULL);
    int ie = tl_json_member(a, t, n, 0, "e");
    CHECK(ie >= 0 && t[ie].type == TL_JSON_FALSE);
    CHECK(tl_json_member(a, t, n, 0, "zz") == -1);
    CHECK(tl_json_skip(t, n, ia) == ib - 1);

    static const char *bad[] = {"",       "{",         "{\"a\":}",      "{\"a\" 1}",     "[1,]",         "{\"a\":1,}",
                                "01",     "-",         "1.",            "1e",            "\"abc",        "\"a\x01\"",
                                "\"\\x\"", "\"\\u12g4\"", "tru",        "{} {}",         "{\"a\":1]",    "[1}",
                                "nul",    "{1:2}",     "[\"a\" \"b\"]", "}",             "\"\\"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int r = tl_json_parse(bad[i], strlen(bad[i]), t, 64);
        if (r != TL_JSON_ESYNTAX) {
            fprintf(stderr, "json bad[%zu] '%s' gave %d\n", i, bad[i], r);
        }
        CHECK(r == TL_JSON_ESYNTAX);
    }
    CHECK(tl_json_parse("[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]", 35, t, 64) == TL_JSON_EDEPTH);
    CHECK(tl_json_parse("[1,2,3,4]", 9, t, 3) == TL_JSON_ENOMEM);
    CHECK(tl_json_parse("0", 1, t, 1) == 1);
    CHECK(tl_json_parse("{\"a\":1}\0x", 9, t, 8) == TL_JSON_ESYNTAX); /* embedded NUL is trailing data */
    CHECK(tl_json_int("12345678901234567", &(tl_json_tok){TL_JSON_NUMBER, 0, 17, 0, -1}, &v) == -1);
}

static void test_verify_good(void)
{
    int rc;
    tl_facts_t f = facts(LINE_START, LINE_CRC);
    tl_vcounts c = run(&f,
                       "{\"health\":\"critical\",\"claims\":[{\"name\":\"err_crc\",\"scope\":\"window\",\"value\":2},"
                       "{\"name\":\"seq_lost\",\"scope\":\"total\",\"value\":2},{\"name\":\"frames_ok\",\"scope\":\"window\","
                       "\"value\":5000}],\"checks\":[\"cable_noise\",\"frame_loss\"],\"note\":\"Frames were lost after CRC "
                       "errors. The board did not restart. Watch the link.\"}",
                       &rc);
    CHECK(rc == 0);
    CHECK(c.verified == 1 + 3 + 2 + 2 && c.corrected == 0 && c.rejected == 0 && c.unchecked == 1);
    CHECK(has("health: critical [verified]") && has("err_crc (window) = 2 [verified]"));
    CHECK(has("\"Watch the link\" (not checked"));
}

static void test_verify_wrong(void)
{
    int rc;
    tl_facts_t f = facts(LINE_START, LINE_CRC);
    /* Wrong health, wrong numbers, invented counter, ungrounded check, a lie in the note, a number in the note. */
    tl_vcounts c = run(&f,
                       "{\"health\":\"ok\",\"claims\":[{\"name\":\"err_crc\",\"scope\":\"window\",\"value\":5},"
                       "{\"name\":\"seq_lost\",\"scope\":\"window\",\"value\":0},{\"name\":\"temperature\",\"scope\":"
                       "\"total\",\"value\":40}],\"checks\":[\"board_reset\",\"cable_noise\",\"reboot_node\"],\"note\":"
                       "\"No frames were lost. The board restarted. There were 7 CRC errors.\"}",
                       &rc);
    CHECK(rc == 0);
    CHECK(c.corrected == 3);                /* health, err_crc, seq_lost */
    CHECK(c.rejected == 1 + 2 + 3);         /* temperature; board_reset, reboot_node; three note sentences */
    CHECK(c.verified == 1 && c.unchecked == 0); /* cable_noise */
    CHECK(has("health: critical [CORRECTED: the model said ok]"));
    {
        /* The summary line of this answer: the counters' health word, how the model's word was judged, the counts. It is
         * what the operator view shows (lib/tl_view.h), so the view must accept it as written. */
        char sum[200], view[4096];
        tl_dash_in_t in = {NULL, NULL, NULL, NULL, sum, 0};
        size_t n = tl_verify_summary(&c, "file", sum, sizeof sum);

        CHECK(c.health == (int)TL_HEALTH_CRITICAL && c.health_mark == TL_VMARK_CORRECTED);
        CHECK(n == strlen(sum) && strcmp(sum, "COPILOT_SUMMARY health=critical model_word=corrected verified=1 corrected=3 "
                                              "rejected=6 unchecked=0 source=file\n") == 0);
        (void)tl_dash_render_view(&in, view, sizeof view);
        CHECK(strstr(view, "COPILOT health=critical model_word=corrected verified=1 corrected=3 rejected=6 unchecked=0 "
                           "source=file\n") != NULL);
        CHECK(tl_verify_summary(&c, "model", sum, sizeof sum) == 0 && sum[0] == '\0'); /* only llm or file */
        CHECK(tl_verify_summary(&c, "file", sum, 20) == 0 && sum[0] == '\0');          /* too small: nothing, not a cut line */
        c.health = 7;
        CHECK(tl_verify_summary(&c, "file", sum, sizeof sum) == 0);
    }
    CHECK(has("err_crc (window) = 2 [CORRECTED: the model said 5]"));
    CHECK(has("seq_lost (window) = 2 [CORRECTED: the model said 0]"));
    CHECK(has("'temperature' = 40 [REJECTED: not a /dev/tl counter"));
    CHECK(has("board_reset [REJECTED: needs a sender restart"));
    CHECK(has("[REJECTED: unknown check"));
    CHECK(has("says no 'lost' but the counters show lost frames"));
    CHECK(has("says 'restarted' but the counters show no sender restart; removed"));
    CHECK(has("[REJECTED: a number in free text"));

    /* The reset line: a restart did happen, so the same words flip. */
    tl_facts_t r = facts(LINE_START, LINE_RESET);
    c = run(&r,
            "{\"health\":\"degraded\",\"claims\":[{\"name\":\"sender_restarts\",\"scope\":\"window\",\"value\":1}],"
            "\"checks\":[\"board_reset\"],\"note\":\"The board restarted; no frames were lost. The node is healthy.\"}",
            &rc);
    CHECK(rc == 0 && c.verified == 1 + 1 + 1 + 2 && c.rejected == 1 && c.corrected == 0);
    CHECK(has("says 'healthy' but the counters show health not ok"));

    /* Window claims with only one line cannot be checked; total claims can. */
    tl_facts_t one = facts(NULL, LINE_CLEAN);
    c = run(&one,
            "{\"health\":\"ok\",\"claims\":[{\"name\":\"frames_ok\",\"scope\":\"window\",\"value\":6000},"
            "{\"name\":\"frames_ok\",\"scope\":\"total\",\"value\":6000}],\"checks\":[\"none\"],\"note\":\"\"}",
            &rc);
    CHECK(rc == 0 && c.verified == 3 && c.rejected == 1 && has("cannot be checked"));
}

static void test_verify_malformed(void)
{
    int rc;
    tl_facts_t f = facts(LINE_START, LINE_CLEAN);
    static const char *whole[] = {
        "",
        "The node is healthy.",
        "[\"ok\"]",
        "{\"health\":\"ok\",\"claims\":[{\"name\":\"frames_ok\",\"scope\":\"window\",\"val", /* cut by the token limit */
        "{\"health\":\"ok\"} trailing",
    };
    for (size_t i = 0; i < sizeof whole / sizeof whole[0]; i++) {
        tl_vcounts c = run(&f, whole[i], &rc);
        CHECK(rc == -1 && c.rejected == 1 && c.verified == 0 && c.corrected == 0);
        CHECK(c.health == (int)TL_HEALTH_OK && c.health_mark == TL_VMARK_REJECTED); /* whole answer rejected: no word judged */
        CHECK(has("REJECTED whole") && has("health (from the counters, not the model): ok"));
    }
    tl_vcounts c = run(&f,
                       "{\"health\":\"great\",\"claims\":[{\"name\":\"frames_ok\",\"scope\":\"window\",\"value\":\"5000\"},"
                       "{\"name\":\"frames_ok\",\"scope\":\"window\",\"value\":5000.5},{\"name\":\"frames_ok\",\"scope\":"
                       "\"hour\",\"value\":1},{\"name\":\"frames_ok\",\"scope\":\"window\",\"value\":5000,\"x\":1},7],"
                       "\"checks\":\"none\",\"note\":5,\"command\":\"reboot\"}",
                       &rc);
    CHECK(rc == 0 && c.verified == 0 && c.corrected == 0);
    CHECK(c.rejected == 1 + 5 + 1 + 1 + 1); /* health, five claims, checks, note, command */
    CHECK(has("field 'command' [REJECTED"));
    /* missing scope means total */
    c = run(&f, "{\"health\":\"ok\",\"claims\":[{\"name\":\"alarms\",\"value\":0}]}", &rc);
    CHECK(rc == 0 && c.verified == 2 && c.rejected == 0);
}

static void test_verify_hostile_text(void)
{
    int rc;
    tl_facts_t f = facts(LINE_START, LINE_CLEAN);
    /* ANSI escape and control bytes (as JSON escapes and raw high bytes) must not reach the operator's terminal. */
    const char *a = "{\"health\":\"ok\",\"note\":\"Link fine \\u001b[2J now\xc3\xa9\x7f. All good\"}";
    tl_vcounts c = run(&f, a, &rc);
    CHECK(rc == 0 && c.verified == 1);
    for (const char *p = report; *p; p++) {
        CHECK((*p >= 0x20 && *p < 0x7f) || *p == '\n');
    }
    /* A tiny report buffer: bounded and NUL-terminated. */
    char small[40];
    tl_vcounts c2;
    (void)tl_verify_answer(&f, a, strlen(a), small, sizeof small, &c2);
    CHECK(strlen(small) < sizeof small);
    CHECK(c2.verified == c.verified && c2.rejected == c.rejected);
    (void)tl_verify_answer(&f, a, strlen(a), small, 0, &c2); /* cap 0: no write at all */
}

/* One note sentence judged on the given facts: returns the verdict counts (review findings 2026-12-08). */
static tl_vcounts note_only(const tl_facts_t *f, const char *note)
{
    char a[512];
    int rc;
    /* with the true health word, so the answer's only other item is the (verified) health */
    snprintf(a, sizeof a, "{\"health\":\"%s\",\"note\":\"%s\"}", tl_health_name(tl_facts_health(f)), note);
    tl_vcounts c = run(f, a, &rc);
    CHECK(rc == 0 && c.verified >= 1);
    c.verified--;
    return c;
}

static void test_note_semantics(void)
{
    tl_facts_t clean = facts(LINE_START, LINE_CLEAN); /* restarts_resumed grew by 2: a tl_gw resume, no sender restart */
    tl_facts_t crc = facts(LINE_START, LINE_CRC);
    tl_facts_t calm = facts(LINE_START, "frames_ok=6000 err_crc=0 seq_lost=0 alarms=0 sender_restarts=0 overruns=0 "
                                        "restarts_resumed=0 input_err=0 input_stall=0");
    /* negation does not cross a comma or a clause word */
    CHECK(note_only(&calm, "No restart, CRC errors").rejected == 1);
    CHECK(note_only(&calm, "No restart, no CRC errors").verified == 1);
    CHECK(note_only(&crc, "Frames were lost and the board did not restart").verified == 1);
    CHECK(note_only(&crc, "No frames were lost but the board restarted").rejected == 1);
    /* a negator after the keyword */
    CHECK(note_only(&crc, "CRC errors did not occur").rejected == 1);
    CHECK(note_only(&calm, "CRC errors did not occur").verified == 1);
    /* absence forms */
    CHECK(note_only(&crc, "The link is lossless").rejected == 1);
    CHECK(note_only(&calm, "The link is lossless").verified == 1);
    CHECK(note_only(&crc, "The stream is error-free").rejected == 1);
    CHECK(note_only(&calm, "The stream is error-free").verified == 1);
    /* whole words only: these contain a stem but are not keywords */
    CHECK(note_only(&crc, "The mission is lossy and errant").unchecked == 1);
    /* inflections still match */
    CHECK(note_only(&crc, "Frames were dropped").verified == 1);
    CHECK(note_only(&calm, "Frames were dropped").rejected == 1);
    /* restart/reset/reboot mean the board (sender_restarts, as the board_reset check); resume means tl_gw's checkpoint */
    CHECK(note_only(&clean, "The board restarted").rejected == 1);
    CHECK(note_only(&clean, "The gateway resumed from its checkpoint").verified == 1);
    CHECK(note_only(&calm, "The gateway resumed from its checkpoint").rejected == 1);
    CHECK(note_only(&calm, "Nothing is missing").verified == 1);
    CHECK(note_only(&calm, "The node is unhealthy").rejected == 1);
    CHECK(note_only(&crc, "The node is critically unhealthy").verified == 1);
    /* code-review 2026-12-08: a determiner negator governs only the words after it, a verb negator its whole clause */
    CHECK(note_only(&calm, "The board restarted without any lost frames").rejected == 1);
    CHECK(note_only(&calm, "The board restarted with no errors").rejected == 1);
    CHECK(note_only(&calm, "The board restarted because the link did not respond").rejected == 1);
    CHECK(note_only(&calm, "The board did not restart").verified == 1);
    CHECK(note_only(&calm, "There were no errors or alarms").verified == 1);
    CHECK(note_only(&calm, "No frames were lost").verified == 1);
    /* counts written as words are numbers in free text */
    CHECK(note_only(&crc, "Seven frames were lost").rejected == 1);
    CHECK(has("a number in free text"));
    CHECK(note_only(&crc, "A dozen CRC errors").rejected == 1);
    /* a sentence too long to judge whole is rejected, not judged on its first words */
    {
        char longnote[400] = "CRC errors";
        for (int i = 0; i < 70; i++) {
            strcat(longnote, " ok");
        }
        strcat(longnote, " and the board restarted");
        CHECK(note_only(&crc, longnote).rejected == 1);
        CHECK(has("longer than 64 words"));
    }
}

static void test_counter_down(void)
{
    int rc;
    /* tl_gw restarted without a checkpoint: seq_lost went from 100 to 5. The window delta is unknown, so health, checks
     * and note words all use the count since the restart (5): critical, frame_loss holds, "none" does not. */
    tl_facts_t f = facts("frames_ok=9000 seq_lost=100 err_crc=0 alarms=3", "frames_ok=40 seq_lost=5 err_crc=0 alarms=1");
    CHECK(tl_facts_health(&f) == TL_HEALTH_CRITICAL);
    tl_vcounts c = run(&f, "{\"health\":\"ok\",\"checks\":[\"frame_loss\",\"none\"],\"note\":\"The node is healthy\"}", &rc);
    CHECK(rc == 0 && c.corrected == 1 && c.verified == 1 && c.rejected == 2);
    CHECK(has("seq_lost") || has("frame_loss"));
}

static void test_pid_change(void)
{
    long long v;
    /* tl_gw restarted without a checkpoint and err_crc grew back past its start value: the pid changed and
     * restarts_resumed did not grow, so the window is unavailable rather than a wrong 2. */
    tl_facts_t f = facts("err_crc=3 restarts_resumed=0 pid=100", "err_crc=5 restarts_resumed=0 pid=200");
    CHECK(tl_fact_get(&f, TL_F_ERR_CRC, TL_SCOPE_WINDOW, &v) == -1);
    CHECK(tl_fact_get(&f, TL_F_ERR_CRC, TL_SCOPE_TOTAL, &v) == 0 && v == 5);
    CHECK(tl_fact_event(&f, TL_F_ERR_CRC) == 5);
    int rc;
    tl_vcounts c = run(&f, "{\"health\":\"degraded\",\"claims\":[{\"name\":\"err_crc\",\"scope\":\"window\",\"value\":2}]}", &rc);
    CHECK(rc == 0 && c.verified == 1 && c.rejected == 1);
    /* a resume from the checkpoint keeps the counters, so the window stays valid */
    tl_facts_t g = facts("err_crc=3 restarts_resumed=0 pid=100", "err_crc=5 restarts_resumed=1 pid=200");
    CHECK(tl_fact_get(&g, TL_F_ERR_CRC, TL_SCOPE_WINDOW, &v) == 0 && v == 2);
    /* same pid: as before */
    tl_facts_t h = facts("err_crc=3 pid=100", "err_crc=5 pid=100");
    CHECK(tl_fact_get(&h, TL_F_ERR_CRC, TL_SCOPE_WINDOW, &v) == 0 && v == 2);
}

static void test_duplicates(void)
{
    int rc;
    tl_facts_t f = facts(LINE_START, LINE_CLEAN);
    tl_vcounts c = run(&f, "{\"health\":\"ok\",\"note\":\"All good\",\"note\":\"The board restarted\",\"health\":\"critical\"}", &rc);
    CHECK(rc == 0 && c.verified == 1 && c.unchecked == 1 && c.rejected == 2);
    CHECK(has("field 'note' [REJECTED: repeated") && has("field 'health' [REJECTED: repeated"));
}

static unsigned long long rng = 88172645463325252ULL;
static unsigned rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)(rng >> 11);
}

static void test_fuzz(void)
{
    tl_facts_t f = facts(LINE_START, LINE_RESET);
    const char *seed = "{\"health\":\"degraded\",\"claims\":[{\"name\":\"sender_restarts\",\"scope\":\"window\",\"value\":1},"
                       "{\"name\":\"err_cobs\",\"value\":1}],\"checks\":[\"board_reset\",\"none\"],\"note\":\"The board "
                       "restarted. No frames were lost; it is degraded.\"}";
    char buf[512];
    size_t sl = strlen(seed);
    int whole = 0, items = 0;
    for (int it = 0; it < 20000; it++) {
        size_t n;
        if (it % 4 == 0) { /* random bytes */
            n = rnd() % sizeof buf;
            for (size_t i = 0; i < n; i++) {
                buf[i] = (char)(rnd() & 0xff);
            }
        } else { /* mutations of a valid answer */
            memcpy(buf, seed, sl);
            n = sl;
            int m = 1 + (int)(rnd() % 4);
            for (int k = 0; k < m; k++) {
                size_t pos = rnd() % n;
                switch (rnd() % 3) {
                case 0:
                    buf[pos] = (char)(rnd() & 0xff);
                    break;
                case 1:
                    n = pos; /* truncate */
                    break;
                default:
                    buf[pos] = "{}[]\",:0123456789\\ "[rnd() % 19];
                    break;
                }
                if (n == 0) {
                    break;
                }
            }
        }
        tl_vcounts c;
        char *exact = malloc(n ? n : 1); /* exactly n bytes, so ASan sees any read past the answer */
        if (exact == NULL) {
            failures++;
            return;
        }
        memcpy(exact, buf, n);
        int rc = tl_verify_answer(&f, exact, n, report, sizeof report, &c);
        free(exact);
        CHECK(strlen(report) < sizeof report);
        CHECK(c.verified >= 0 && c.corrected >= 0 && c.rejected >= 0 && c.unchecked >= 0);
        if (rc == -1) {
            CHECK(c.rejected == 1 && c.verified == 0);
            whole++;
        } else {
            items++;
        }
    }
    printf("fuzz: 20000 answers, rejected whole %d, judged item by item %d\n", whole, items);
    CHECK(whole > 0 && items > 0);
}

int main(void)
{
    test_facts();
    test_json();
    test_verify_good();
    test_verify_wrong();
    test_verify_malformed();
    test_verify_hostile_text();
    test_note_semantics();
    test_counter_down();
    test_pid_change();
    test_duplicates();
    test_fuzz();
    if (failures) {
        fprintf(stderr, "test_tl_copilot: %d failure(s)\n", failures);
        return 1;
    }
    puts("test_tl_copilot: ok");
    return 0;
}
