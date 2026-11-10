# 0001 — replace root AGENTS.md with project guidance

Upstream AGENTS.md (NVIDIA repo-workflow tips) preserved verbatim at
AGENTS.nvidia.md. Root AGENTS.md now carries the mainstream agent contract
(packet discipline, CI gates, clean-room rules, native dev loop), plus the
canonical NVIDIA/AMD Python-example setup pointer.
Owner: A8. Reason: every agent session must auto-load project context.
Regenerate diff: `diff -u AGENTS.nvidia.md AGENTS.md`
