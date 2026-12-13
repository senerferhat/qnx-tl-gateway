#if defined(OPT_ARCH_x86_64)
#undef __DEVC_OPTS__
#define __DEVC_OPTS__ 3f8,4 -b 115200 -E -F -I 16384 2f8,3
#endif

/* procnto -P 11: the unprivileged priority range becomes 1..10 (default -P 64: 1..63), so every priority from 11 up needs
 * PROCMGR_AID_PRIORITY. tl_policy keeps that ability only for its own subrange (1..12, locked; src/tl_policy.c), so it can
 * no longer reach the drivers (devc-ser8250 24; devb-eide, io-sock, pci-server 21) or the critical path (70).
 * Checked in the VM before this change (pidin abilities): devb-eide (uid 20), io-sock (uid 33), pipe (uid 24), slogger2
 * (uid 21) hold the priority ability in the non-root domain; random (uid 22, no such ability) runs at 10; root processes
 * hold it by default. Side effect: a non-root server WITHOUT that ability is boosted by priority inheritance only up to
 * 10 (sys_arch ipc_Priority_inheritance_messages.md); the supervisor case lists such processes (ISO_NOPRIO) and fails if
 * devc-ser8250, devb-eide or io-sock is one of them (tl_rx and tl_gw run as root). procnto -P: com.qnx.doc.neutrino.utilities/topic/p/procnto.md. __EXTRA_PROC_OPTIONS__ is the
 * mkqnximage hook at the end of the procnto line (host/common/mkqnximage/snippets/boot.builtin in the SDP). */
#undef __EXTRA_PROC_OPTIONS__
#define __EXTRA_PROC_OPTIONS__ -P 11
