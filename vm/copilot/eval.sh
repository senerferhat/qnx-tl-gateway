#!/bin/sh
# tl_copilot evaluation, run as root at priority 60 by vm/post_start.copilot-eval. ksh (QNX /bin/sh).
# Counts only: no timing figures are printed (the window length below is a prompt parameter, not a measurement).
#
# 1. Record four incident windows. Each is two /dev/tl lines (start and end) from a real tl_rx -> ring -> tl_gw -r stream,
#    the same data path as the gate, saved to /tmp/w_<cat>.start and /tmp/w_<cat>.end (root, 0444):
#      normal  the recorded board stream (tests/data/board-2026-12-06-110s.bin), no fault;
#      crc     vm/copilot/crc-noise.bin: the first 4000 frames of that recording with one byte flipped in 13 frames
#              (scripts/make-noise-capture.py), so the window holds CRC errors and the frames they cost (seq_lost);
#      reset   tests/data/restart-splice.bin: a board reset spliced in (hello + boot frame, cause pin);
#      stall   the board stream with tl_rx stopped (SIGSTOP) inside the window: no byte for longer than tl_gw's default
#              stall threshold (2 s, TL_STALL_DEFAULT_MS), so the end line shows input_stall=1 and one alarm.
#    Every replay is paced with tl_rx -P 5000; the start line is read a fixed number of seconds into the replay and the end
#    line WIN seconds later (sleep), so each window covers the part of the capture where its incident is.
# 2. Ask the fixed question set vm/copilot/eval-questions.txt ("<cat>|<question>", 8 per category, 32 in all) through the
#    copilot on the recorded window of its category: tl_copilot -R <start> -p <end> -w WIN -Q <question>. -R makes it read
#    the recorded start line instead of sleeping, so every question of a category sees exactly the same two lines.
# 3. Print per question EVAL_Q cat= n= exit= verified= corrected= rejected= unchecked= whole_rejected= health_ok=, per
#    category EVAL_SUM, the grand total EVAL_TOTAL, then the copilot log (/tmp/cp_eval.log: raw model output and verifier
#    report per question) between EVAL_LOG_BEGIN and EVAL_LOG_END. EVAL_RC=0 if every question got a model answer that was
#    verified (the counts themselves are the result, not a pass rule).
A=/data/var/app
CP=$A/copilot
WIN=8
OK=1
fail() { echo "EVAL_FAIL $*"; OK=0; }
field_of_line() { # field_of_line <key> <line>
    for kv in $2; do
        case "$kv" in
        "$1"=*) echo "${kv#*=}"; return ;;
        esac
    done
}

# record_window <cat> <capture> <seconds before the start line> [stall]
record_window() {
    cat=$1; cap=$2; pre=$3
    ring=/tl_ring_ev_$cat; dev=/dev/tl_ev_$cat
    # Started directly (not via on -p), so $! is tl_rx itself; no model runs while windows are recorded.
    $A/tl_rx -o $ring -i $cap -P 5000 &
    rxp=$!
    sleep 1
    $A/tl_gw -n $dev -r $ring &
    j=0
    while [ ! -e $dev ] && [ $j -lt 20 ]; do sleep 1; j=$((j + 1)); done
    sleep "$pre"
    cat $dev >/tmp/w_$cat.start
    isrx=0
    pidin -p "$rxp" 2>/dev/null | grep -q tl_rx && isrx=1
    if [ "$4" = stall ]; then
        sleep 1
        if [ $isrx = 1 ]; then
            kill -STOP "$rxp"
        else
            fail "stall: pid $rxp is not tl_rx, not stopped"
        fi
        sleep $((WIN - 1))
    else
        sleep $WIN
    fi
    cat $dev >/tmp/w_$cat.end
    [ "$4" = stall ] && [ $isrx = 1 ] && kill -CONT "$rxp"
    chmod 0444 /tmp/w_$cat.start /tmp/w_$cat.end
    echo "EVAL_WINDOW cat=$cat start: $(cat /tmp/w_$cat.start)"
    echo "EVAL_WINDOW cat=$cat end:   $(cat /tmp/w_$cat.end)"
    slay -s KILL tl_gw </dev/null >/dev/null 2>&1
    [ $isrx = 1 ] && kill -9 "$rxp" 2>/dev/null
    slay -s KILL tl_rx </dev/null >/dev/null 2>&1
    sleep 1
}

echo "EVAL_RECORD"
record_window normal $A/board-2026-12-06-110s.bin 4
record_window crc $CP/crc-noise.bin 1
record_window reset $A/restart-splice.bin 5
record_window stall $A/board-2026-12-06-110s.bin 3 stall

# Sanity of the recordings (the incident must be in the window, or the category is wrong).
# grew <cat> <key>: 0 if the counter grew from the start to the end line. Fields are checked to be digits before any
# arithmetic (an empty recording must give EVAL_FAIL, not a shell syntax error that ends the run without EVAL_END).
grew() {
    a=$(field_of_line "$2" "$(cat /tmp/w_$1.start 2>/dev/null)"); b=$(field_of_line "$2" "$(cat /tmp/w_$1.end 2>/dev/null)")
    case "$a" in ''|*[!0-9]*) return 1 ;; esac
    case "$b" in ''|*[!0-9]*) return 1 ;; esac
    [ "$b" -gt "$a" ]
}
grew crc err_crc || fail "crc window has no CRC error"
grew reset sender_restarts || fail "reset window has no restart"
[ "$(field_of_line input_stall "$(cat /tmp/w_stall.end)")" = 1 ] || fail "stall window does not end stalled"
E=$(cat /tmp/w_normal.end)
for k in err_crc err_cobs seq_lost alarms sender_restarts input_stall input_err; do
    [ "$(field_of_line $k "$E")" = 0 ] || fail "normal window: $k=$(field_of_line $k "$E")"
done
# Every window must end before its capture ran out (eof=0) and, apart from the stall window, without a stall: otherwise a
# slow start would quietly add an end-of-input stall to a crc or reset window (code-review 2026-12-08).
for cat in normal crc reset stall; do
    E=$(cat /tmp/w_$cat.end)
    [ "$(field_of_line eof "$E")" = 0 ] || fail "$cat window: eof=$(field_of_line eof "$E") (window ran past the capture)"
    [ $cat = stall ] || [ "$(field_of_line input_stall "$E")" = 0 ] || fail "$cat window: input_stall=$(field_of_line input_stall "$E")"
done

# chmod 0600 the serial devices as the gate does (the copilot refuses to start if it could write one).
for d in /dev/ser*; do [ -e "$d" ] && chmod 0600 "$d"; done

echo "EVAL_ASK"
rm -f /tmp/cp_eval.log
# No guest memory figure is sampled or printed (counts only).
TQ=0; TA=0; TV=0; TC=0; TR=0; TU=0; TW=0; TH=0
for cat in normal crc reset stall; do
    n=0; A_=0; V=0; C=0; R=0; U=0; W=0; H=0
    grep "^$cat|" $CP/eval-questions.txt >/tmp/eval_q_$cat.txt
    while IFS='|' read -r qc q; do
        n=$((n + 1))
        $A/tl_copilot -R /tmp/w_$cat.start -p /tmp/w_$cat.end -w $WIN -Q "$q" -o /tmp/cp_eval.log >/tmp/eval_out.txt 2>&1 </dev/null
        rc=$?
        vl=$(grep '^COPILOT_VERIFY' /tmp/eval_out.txt)
        v=$(field_of_line verified "$vl"); c=$(field_of_line corrected "$vl"); r=$(field_of_line rejected "$vl")
        u=$(field_of_line unchecked "$vl"); w=$(field_of_line whole_rejected "$vl")
        # Health word: the report line "health: <word> [verified]" or "[CORRECTED: ...]" / "[REJECTED: ...]" (lib/tl_verify.c).
        hl=$(sed -n '/^COPILOT_ANSWER_BEGIN/,/^COPILOT_ANSWER_END/p' /tmp/eval_out.txt | grep '^health: ' | head -1)
        case "$hl" in *verified*) h=1 ;; *) h=0 ;; esac
        echo "EVAL_Q cat=$cat n=$n exit=$rc verified=${v:-x} corrected=${c:-x} rejected=${r:-x} unchecked=${u:-x} whole_rejected=${w:-x} health_ok=$h q=\"$q\""
        numok=1
        for x in "$v" "$c" "$r" "$u" "$w"; do
            case "$x" in ''|*[!0-9]*) numok=0 ;; esac
        done
        if [ $rc = 0 ] && [ -n "$vl" ] && [ $numok = 1 ]; then
            A_=$((A_ + 1)); V=$((V + v)); C=$((C + c)); R=$((R + r)); U=$((U + u)); W=$((W + w)); H=$((H + h))
        else
            fail "cat=$cat n=$n: no verified answer (exit $rc)"; cat /tmp/eval_out.txt
        fi
    done </tmp/eval_q_$cat.txt
    echo "EVAL_SUM cat=$cat questions=$n answered=$A_ verified=$V corrected=$C rejected=$R unchecked=$U whole_rejected=$W health_verified=$H"
    TQ=$((TQ + n)); TA=$((TA + A_)); TV=$((TV + V)); TC=$((TC + C)); TR=$((TR + R)); TU=$((TU + U)); TW=$((TW + W)); TH=$((TH + H))
done
echo "EVAL_TOTAL questions=$TQ answered=$TA verified=$TV corrected=$TC rejected=$TR unchecked=$TU whole_rejected=$TW health_verified=$TH"
[ "$TQ" -ge 30 ] || fail "fewer than 30 questions"
echo "EVAL_MODEL bytes=$(wc -c </data/var/llm/model.gguf | tr -d " ") licence_file=$(ls /data/var/llm | grep LICENSE.qwen)"
echo "EVAL_LOG_BEGIN"
cat /tmp/cp_eval.log
echo "EVAL_LOG_END"
[ $OK = 1 ] && echo "EVAL_RC=0" || echo "EVAL_RC=1"
