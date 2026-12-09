# DDC-006b 2026-12-10 re-check (still blocked)

- dev: UDP 44100/44101/44102/44110 all free (bind ok).
- dev listens on UDP 44110; seat sends from UDP 44100 to 106.14.216.177:44110 -> no packet in 15s (TIMEOUT).
- dev has no aliyun CLI / credentials; ECS metadata endpoints unreachable (region-id not retrievable).
- Conclusion: security group still closed; only the user can open it in the Aliyun console.
