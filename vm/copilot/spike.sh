#!/bin/sh
# tl_copilot feasibility spike body (copied verbatim to /data/var/app/copilot/spike.sh; mkqnximage turns '\' line continuations
# inside post_start snippets into '\@', so multi-line commands live here, not in the snippet).
cd /data/var/llm || { echo "SPIKE_RC=1 (no /data/var/llm)"; exit 1; }
export LD_LIBRARY_PATH=/data/var/llm:$LD_LIBRARY_PATH
./llama-completion --version </dev/null 2>&1 | tail -2
./llama-completion -m model.gguf -t 2 -n 40 --temp 0 -no-cnv --no-display-prompt \
  -p "You are an assistant on an industrial gateway. In one sentence, what does a CRC error on a serial link mean?" \
  </dev/null >/tmp/spike.out 2>/tmp/spike.err
rc=$?
echo "SPIKE_LLAMA_EXIT=$rc"
echo "--- stderr (tail)"; tail -25 /tmp/spike.err
echo "--- answer"; cat /tmp/spike.out; echo
echo "--- end answer"
n=$(tr -d ' \n\t' </tmp/spike.out | wc -c)
echo "SPIKE_ANSWER_BYTES=$n"
if [ "$rc" -eq 0 ] && [ "$n" -gt 0 ]; then echo "SPIKE_RC=0"; else echo "SPIKE_RC=1"; fi
