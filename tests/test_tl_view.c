/* Host tests for lib/tl_view (dashboard). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tl_view.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

/* A /dev/tl line as src/tl_gw.c format_stats writes it (ring mode, guard on). */
static const char k_gw[] =
    "frames_ok=11429 err_crc=2 err_cobs=1 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=3 "
    "seq_unexpected=0 first_seq=52152 last_seq=63580 sync_discarded=17 alarms=4 sender_restarts=2 reset_cause=software "
    "prev_fault=0 overruns=0 restarts_resumed=1 pid=4100 input_err=0 eof=1 input_stall=0 guard=on proposals=10050 "
    "accepted=13 cmd_written=13 frames_written=15 write_err=0 acked=13 ack_not_applied=0 acks_stale=0 retries=2 "
    "node_unresponsive=0 reboots_seen=0 rej_opcode=7 rej_arg=5 rej_rate=900 rej_safe_rate=0 rej_reboot_talking=11 "
    "rej_reboot_alarm=0 rej_reboot_rate=0 rej_busy=67 rej_queue_full=9047 rej_no_downlink=0 devctl_bad=0 node_mode=0 "
    "node_period_ms=10 node_rx_bad=0 last_verdict=ping:accept rx_restarts=1 "
    "bat_frames=4 bat_mv=51200 bat_ma=-12500 bat_soc=32 bat_temp_cdeg=2150 bat_alarm_bits=0x0005 bat_alarm_edges=2 "
    "bat_bad=1\n";

static const char k_pol[] =
    "policy_pid=77 samples=130 health=DEGRADED score=61 level_changes=3 read_errors=0 burn=0 model_p=912 "
    "model_warnings=4 model_onsets=1 model_onsets_warned=1 model_false=2 prop_sent=9 prop_queued=9 prop_eagain=0 "
    "prop_err=0 prop_reopens=0\n";

static void test_kv(void)
{
    char v[16];

    CHECK(tl_kv_get("frames_ok=5 x_frames_ok=9", "frames_ok", v, sizeof v) == 1 && strcmp(v, "5") == 0);
    CHECK(tl_kv_get("x_frames_ok=9 frames_ok=5", "frames_ok", v, sizeof v) == 1 && strcmp(v, "5") == 0);
    CHECK(tl_kv_get("x_frames_ok=9", "frames_ok", v, sizeof v) == 0 && strcmp(v, "-") == 0);
    CHECK(tl_kv_get("frames_okay=9", "frames_ok", v, sizeof v) == 0);
    CHECK(tl_kv_get("a=1 b=22\n", "b", v, sizeof v) == 1 && strcmp(v, "22") == 0);
    CHECK(tl_kv_get("a=123456789", "a", v, 4) == 1 && strcmp(v, "123") == 0); /* cut, terminated */
    CHECK(tl_kv_get("", "a", v, sizeof v) == 0);
    CHECK(tl_kv_get("a=1", "", v, sizeof v) == 0);
}

static void test_render_full(void)
{
    char out[2048];
    size_t n = tl_dash_render(k_gw, k_pol, out, sizeof out);

    CHECK(n == strlen(out));
    CHECK(strstr(out, "LINK    frames=11429 lost=3 unexpected=0 errors=3 alarms=4\n") != NULL);
    CHECK(strstr(out, "sender_restarts=2 reset_cause=software") != NULL);
    CHECK(strstr(out, "rx_restarts=1") != NULL);
    CHECK(strstr(out, "HEALTH  level=DEGRADED score=61 level_changes=3 samples=130\n") != NULL);
    CHECK(strstr(out, "MODEL   p_permille=912 warnings=4 onsets=1 onsets_warned=1 false_warnings=2\n") != NULL);
    /* rejected total = 7+5+900+11+67+9047 */
    CHECK(strstr(out, "GUARD   on proposals=10050 accepted=13 rejected=10037 written=13 frames=15 write_err=0\n") != NULL);
    CHECK(strstr(out, "node_unresponsive=0") != NULL);
    CHECK(strstr(out, "last_verdict=ping:accept node_mode=0 node_period_ms=10\n") != NULL);
    CHECK(strstr(out, "rejected: rej_opcode=7 rej_arg=5 rej_rate=900 rej_reboot_talking=11 rej_busy=67 "
                      "rej_queue_full=9047\n") != NULL);
    CHECK(strstr(out, "rej_safe_rate") == NULL); /* zero reasons are left out */
    /* the battery frame of docs/tl-proto-v1.md (payload 00 00 C8 00 FF FF CF 2C 20 08 66 00 05) as tl_gw prints it */
    CHECK(strstr(out, "BATTERY synthetic replay from node: frames=4 bad=1\n") != NULL);
    CHECK(strstr(out, "        pack_mv=51200 current_ma=-12500 soc_pct=32 temp_cdeg=2150\n") != NULL);
    CHECK(strstr(out, "        alarm_bits=0x0005 (silent,under_v) alarm_edges=2\n") != NULL);
    fputs(out, stdout);
}

static void test_render_missing(void)
{
    char out[1024];

    (void)tl_dash_render(NULL, NULL, out, sizeof out);
    CHECK(strstr(out, "LINK    gateway not readable") != NULL);
    CHECK(strstr(out, "HEALTH  no tl_policy status") != NULL);
    CHECK(strstr(out, "GUARD") == NULL);
    /* an older tl_gw line: no guard fields, no rx_restarts */
    (void)tl_dash_render("frames_ok=10 seq_lost=0 alarms=0 pid=5\n", "", out, sizeof out);
    CHECK(strstr(out, "frames=10 lost=0 unexpected=- errors=- alarms=0") != NULL);
    CHECK(strstr(out, "rx_restarts=-") != NULL);
    CHECK(strstr(out, "GUARD   not reported by this tl_gw") != NULL);
    CHECK(strstr(out, "BATTERY not reported by this tl_gw") != NULL);
}

static void test_render_battery(void)
{
    char out[1024];

    (void)tl_dash_render("frames_ok=1 bat_frames=0 bat_bad=2\n", NULL, out, sizeof out);
    CHECK(strstr(out, "BATTERY synthetic replay from node: no battery frame yet (bad=2)\n") != NULL);
    (void)tl_dash_render("bat_frames=1 bat_alarm_bits=0x0000\n", NULL, out, sizeof out);
    CHECK(strstr(out, "alarm_bits=0x0000 (none)") != NULL);
    (void)tl_dash_render("bat_frames=1 bat_alarm_bits=0x003e\n", NULL, out, sizeof out);
    CHECK(strstr(out, "(over_v,under_v,over_t,under_t,over_i)") != NULL);
    (void)tl_dash_render("bat_frames=1 bat_alarm_bits=0x8001\n", NULL, out, sizeof out);
    CHECK(strstr(out, "(silent,other)") != NULL);
    (void)tl_dash_render("bat_frames=1 bat_alarm_bits=zz\n", NULL, out, sizeof out);
    CHECK(strstr(out, "alarm_bits=zz (-)") != NULL);
    (void)tl_dash_render("bat_frames=1 bat_alarm_bits=0x10000\n", NULL, out, sizeof out);
    CHECK(strstr(out, "(-)") != NULL);
}

static void test_render_small(void)
{
    char out[64];
    size_t n;

    memset(out, 'x', sizeof out);
    n = tl_dash_render(k_gw, k_pol, out, sizeof out);
    CHECK(n == sizeof out - 1u && out[sizeof out - 1u] == '\0' && strlen(out) == n);
    CHECK(tl_dash_render(k_gw, k_pol, out, 0) == 0);
    n = tl_dash_render(k_gw, k_pol, out, 1);
    CHECK(n == 0 && out[0] == '\0');
}

/* tl_watch's output: three alarms. n=1 is the gateway's first alarm (alarms=1): the node went silent. n=2: the board
 * restarted (tl_watch's own text). n=3: a CRC error and two lost frames since n=2. */
static const char k_watch[] =
    "TL_WATCH_ARMED /dev/tl\n"
    "TL_ALARM n=1 frames_ok=100 err_crc=0 seq_lost=0 alarms=1 sender_restarts=1 input_err=0 input_stall=1\n"
    "TL_ALARM n=2 board restarted (cause: pin reset) frames_ok=150 err_crc=0 seq_lost=0 alarms=2 sender_restarts=2 "
    "input_err=0 input_stall=0\n"
    "TL_ALARM n=3 frames_ok=900 err_crc=1 seq_lost=2 alarms=3 sender_restarts=2 input_err=0 input_stall=0\n"
    "TL_ALARM n=4 frames_ok=950 err_crc=1 seq_lost=2 alarms=4 sender_restarts=2 input_"; /* still being written */

static const char k_gwlog[] =
    "tl_gw: ring /tl_ring: created\n"
    "tl_gw: guard proposal op=ping arg=0 verdict=accept (sent)\n"
    "tl_gw: guard proposal op=safe_mode arg=1 verdict=accept (sent)\n"
    "tl_gw: guard proposal op=set_period arg=50 verdict=accept (sent)\n"
    "tl_gw: guard: reboot cmd_seq 7 not resent: the node is no longer silent\n"
    "tl_gw: guard proposal op=reboot arg=45063 verdict=rej_reboot_talking\n"
    "tl_gw: guard proposal op=safe_mode arg=0 verdict=accept (sent)\n";

static const char k_cplog[] =
    "--- question=\"Is the node healthy?\" source=file\n"
    "raw answer: {\"health\":\"ok\"}\n"
    "COPILOT_SUMMARY health=ok model_word=verified verified=99 corrected=0 rejected=0 unchecked=0 source=llm\n" /* old */
    "health: degraded [CORRECTED: the model said ok]\n"
    "COPILOT_VERIFY verified=3 corrected=3 rejected=5 unchecked=1\n"
    "COPILOT_SUMMARY health=degraded model_word=corrected verified=3 corrected=3 rejected=5 unchecked=1 source=file\n";

/* Remove every SGR sequence (ESC [ ... m) in place; returns 0 if any other ESC or control byte is left. */
static int strip_sgr(char *s)
{
    char *w = s;

    for (const char *r = s; *r != '\0';) {
        if (r[0] == '\033' && r[1] == '[') {
            const char *e = r + 2;

            while (*e == ';' || (*e >= '0' && *e <= '9')) {
                e++;
            }
            if (*e != 'm') {
                return 0;
            }
            r = e + 1;
            continue;
        }
        if ((unsigned char)*r < 0x20u && *r != '\n') {
            return 0;
        }
        *w++ = *r++;
    }
    *w = '\0';
    return 1;
}

static void test_operator_view(void)
{
    static char gw[2048], plain[8192], ansi[8192];
    tl_dash_in_t in = {gw, k_pol, k_watch, k_gwlog, k_cplog, 0};

    /* the gateway line of the other tests, with a command in flight */
    (void)snprintf(gw, sizeof gw, "%.*s cmd_inflight=reboot:45063:2\n", (int)(sizeof k_gw - 2u), k_gw);
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    fputs(plain, stdout);
    CHECK(strstr(plain, "STATE   link=ended lost=3 alarms=4 health=DEGRADED guard=on in_flight=reboot\n") != NULL);
    CHECK(strstr(plain, "LINK    frames=11429 lost=3 unexpected=0 errors=3 alarms=4\n") != NULL);
    /* alarms: the unfinished fourth line is ignored; reasons come from tl_watch's text and from what grew */
    CHECK(strstr(plain, "ALARMS  seen_by_tl_watch=3 shown=3 gateway_alarms=4\n") != NULL);
    CHECK(strstr(plain, "        n=1 node silent | frames=100 lost=0 alarms=1\n") != NULL);
    CHECK(strstr(plain, "        n=2 board restarted (cause: pin reset) | frames=150 lost=0 alarms=2\n") != NULL);
    CHECK(strstr(plain, "        n=3 frames lost, decode error | frames=900 lost=2 alarms=3\n") != NULL);
    CHECK(strstr(plain, "n=4") == NULL);
    CHECK(strstr(plain, "        in_flight=reboot cmd_seq=45063 sends=2 (waiting for the node's ack)\n") != NULL);
    /* the last four proposal lines, oldest first; other log lines are not verdicts */
    CHECK(strstr(plain, "        verdicts (last 4, oldest first): safe_mode/1:accept set_period/50:accept "
                        "reboot/45063:rej_reboot_talking safe_mode/0:accept\n") != NULL);
    /* only the LAST line of the copilot log counts: the older summary inside the block is not shown */
    CHECK(strstr(plain, "COPILOT health=degraded model_word=corrected verified=3 corrected=3 rejected=5 unchecked=1 "
                        "source=file\n") != NULL);
    CHECK(strstr(plain, "verified=99") == NULL);
    /* ANSI: the same text once the SGR sequences are removed, and nothing but SGR sequences added */
    in.ansi = 1;
    (void)tl_dash_render_view(&in, ansi, sizeof ansi);
    CHECK(strstr(ansi, "\033[1;36mLINK    \033[0m") != NULL && strstr(ansi, "\033[1;31m3\033[0m") != NULL);
    CHECK(strip_sgr(ansi) == 1);
    CHECK(strcmp(ansi, plain) == 0);
    /* nothing in flight, no alarms yet, no verdict yet */
    in.ansi = 0;
    in.watch_text = "TL_WATCH_ARMED /dev/tl\n";
    in.gwlog_text = "";
    (void)snprintf(gw, sizeof gw, "frames_ok=5 seq_lost=0 alarms=0 input_err=0 input_stall=0 eof=0 guard=on cmd_inflight=none\n");
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    CHECK(strstr(plain, "STATE   link=up lost=0 alarms=0 health=DEGRADED guard=on in_flight=none\n") != NULL);
    CHECK(strstr(plain, "ALARMS  none seen by tl_watch (gateway alarms=0)\n") != NULL);
    CHECK(strstr(plain, "        in_flight=none\n") != NULL);
    CHECK(strstr(plain, "        verdicts: none in tl_gw's log\n") != NULL);
    /* link words */
    in.gw_line = "frames_ok=5 input_err=5 input_stall=1 eof=0\n";
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    CHECK(strstr(plain, "STATE   link=input_error ") != NULL);
    in.gw_line = "frames_ok=5 input_err=0 input_stall=1 eof=0\n";
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    CHECK(strstr(plain, "STATE   link=silent ") != NULL);
    in.gw_line = NULL;
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    CHECK(strstr(plain, "STATE   link=unreadable lost=- alarms=- ") != NULL);
    /* an alarm line whose baseline is unknown (first line of the tail, not the gateway's first alarm): no counter is
     * guessed to have grown; a state the line shows on is named */
    in.watch_text = "TL_ALARM n=7 frames_ok=10 err_crc=4 seq_lost=9 alarms=12 input_stall=0\n";
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    CHECK(strstr(plain, "        n=7 alarm | frames=10 lost=9 alarms=12\n") != NULL);
    in.watch_text = "TL_ALARM n=7 frames_ok=10 err_crc=4 seq_lost=9 alarms=12 input_stall=1\n";
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    CHECK(strstr(plain, "        n=7 node silent | frames=10 lost=9 alarms=12\n") != NULL);
    /* a second alarm in the same silence: nothing grew, the state that is still on is named (not a bare "alarm") */
    in.watch_text = "TL_ALARM n=1 frames_ok=10 err_crc=0 seq_lost=0 alarms=1 input_stall=1\n"
                    "TL_ALARM n=2 frames_ok=10 err_crc=0 seq_lost=0 alarms=2 input_stall=1\n";
    (void)tl_dash_render_view(&in, plain, sizeof plain);
    CHECK(strstr(plain, "        n=1 node silent | frames=10 lost=0 alarms=1\n") != NULL);
    CHECK(strstr(plain, "        n=2 node silent (still) | frames=10 lost=0 alarms=2\n") != NULL);
}

/* Text from other processes' files must not reach the terminal as control bytes, and a copilot log that does not end in a
 * well-formed summary line shows no summary. */
static void test_untrusted_text(void)
{
    static char out[8192];
    tl_dash_in_t in = {"frames_ok=1 seq_lost=0 guard=on cmd_inflight=\033[2Jx:1:1\n", "health=\033[31mOK score=\x07" "1\n", NULL, NULL,
                       NULL, 1};
    static const char *const bad_logs[] = {
        "",                                                                                       /* empty */
        "COPILOT_SUMMARY health=ok model_word=verified verified=1 corrected=0 rejected=0 unchecked=0 source=llm", /* no newline */
        "COPILOT_SUMMARY health=fine model_word=verified verified=1 corrected=0 rejected=0 unchecked=0 source=llm\n",
        "COPILOT_SUMMARY health=ok model_word=sure verified=1 corrected=0 rejected=0 unchecked=0 source=llm\n",
        "COPILOT_SUMMARY health=ok model_word=verified verified=1x corrected=0 rejected=0 unchecked=0 source=llm\n",
        "COPILOT_SUMMARY health=ok model_word=verified verified=1 corrected=0 rejected=0 unchecked=0 source=me\n",
        "COPILOT_SUMMARY health=ok model_word=verified verified=1 corrected=0 rejected=0 source=llm\n", /* a count missing */
        "COPILOT_SUMMARY health=ok model_word=verified verified=1 corrected=0 rejected=0 unchecked=0 source=llm\nraw answer: x\n",
        "raw answer: COPILOT_SUMMARY health=ok model_word=verified verified=1 corrected=0 rejected=0 unchecked=0 source=llm\n",
        /* an entry that is being written: text after the last newline, so the line before it is not the entry's end */
        "raw answer: {\nCOPILOT_SUMMARY health=ok model_word=verified verified=1 corrected=0 rejected=0 unchecked=0 source=llm\n  \"note\"",
    };

    in.watch_text = "TL_ALARM n=\033[5m1 board restarted (cause: \033]0;x\x07 reset) frames_ok=1 seq_lost=0 alarms=1\n";
    in.gwlog_text = "tl_gw: guard proposal op=\033[1mping arg=0 verdict=acc\x1b" "ept\n";
    in.copilot_text = "COPILOT_SUMMARY health=ok\033[0m model_word=verified verified=1 corrected=0 rejected=0 unchecked=0 source=llm\n";
    (void)tl_dash_render_view(&in, out, sizeof out);
    CHECK(strip_sgr(out) == 1); /* only the view's own SGR sequences: every foreign ESC and BEL became '?' */
    CHECK(strchr(out, '\033') == NULL && strchr(out, '\x07') == NULL);
    CHECK(strstr(out, "health=?[31mOK") != NULL);
    CHECK(strstr(out, "COPILOT no verified summary at the end of its log\n") != NULL);
    in.ansi = 0;
    for (size_t i = 0; i < sizeof bad_logs / sizeof bad_logs[0]; i++) {
        in.copilot_text = bad_logs[i];
        (void)tl_dash_render_view(&in, out, sizeof out);
        CHECK(strstr(out, "COPILOT no verified summary at the end of its log\n") != NULL);
    }
    in.copilot_text = NULL;
    (void)tl_dash_render_view(&in, out, sizeof out);
    CHECK(strstr(out, "COPILOT no copilot log given\n") != NULL);
    CHECK(tl_dash_render_view(NULL, out, sizeof out) == 0 && out[0] == '\0');
}

int main(void)
{
    test_operator_view();
    test_untrusted_text();
    test_kv();
    test_render_full();
    test_render_missing();
    test_render_battery();
    test_render_small();
    puts("test_tl_view: all passed");
    return 0;
}
