# Test data

`board-2026-12-06-110s.bin`: 110 s of raw tl-proto v1 bytes from the NUCLEO-H753ZI running zephyr-canfd-node
(firmware at node commit e40d4c7 or later; USART3 via the ST-LINK VCP, 115200 8N1), read in WSL from `/dev/ttyACM0`
with `stty raw` and `cat` in an attended run on 2026-12-06 03:20.
194 310 bytes, SHA-256 `83a121853c33a145bd8024c73d03473d05f2f0794c7150af3fb608ead61700d9`.
Decoded by `lib/tl_proto.c` at `aa19fe1` on the host: 11 430 frames, all type 0x02 (sensor), 0 CRC, COBS, short,
oversize, version or length errors, 0 sequence gaps. Use it to replay a real stream without the board (M3).

`restart-splice.bin`, `restart-nohello.bin`: recorded frames spliced with a synthetic board restart (lone `0x00`, hello,
boot frame; the second with the hello's CRC broken), for the sender-restart cases (`docs/evidence.md` results 16-18).
SHA-256 `5e49ad1449449776e49db0d535017789a461e381e139478f6973abdb03387571` and
`55289138ae7ac9b2371bdb6ab6dd4adec012b4f21d2936285821519828aa6454`.

`degrade.bin`: synthetic, written by `scripts/make-degrade-capture.py` (deterministic). A lone `0x00`, then 6000 sensor
frames; 30 frames in the middle have a flipped type byte. Expected through the gateway: `frames_ok=5970 err_crc=30
seq_lost=30 sync_discarded=1`. Used by the VM health case (`vm/post_start.supervisor`, HEALTH).
102 001 bytes, SHA-256 `7d59e092f1cf597471d9828e23cbe2432ce2dafac181cab105b179db12ddd787`.

`model-demo-ticks.bin`: synthetic tick file (format `TLTK1`), written by `scripts/model/make_demo.py`: one held-out
`degrade_stall` scenario (seed 1100000, 114 ticks), replayed by `tl_fakenode -t` in the VM model case
(`vm/post_start.supervisor`, MODEL). It checks that the QNX build reproduces the host result on one stream; how often the
model is right is `docs/model-eval.md`, not this file.
89 748 bytes, SHA-256 `20ee503249cd356e336f0192f85b0cadfe1ace7b4d4e86d4a205b7f1ecb52dcc`.
