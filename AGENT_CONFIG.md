# Agent execution configuration

How many agents may work at once. The rules for the work itself are in [CLAUDE.md](CLAUDE.md). Edit the YAML, or tell the
lead to switch modes; a change applies once the running agents finish or have committed.

```yaml
execution_mode: ULTRA
parallel_agents: true
max_concurrent_agents: 17   # user, 2026-12-22: as many as useful for 1.0, Claude only (no Neon)
parallel_research: true
parallel_implementation: true
parallel_testing: true
independent_code_review: true
continuous_execution: true
require_milestone_approval: false
use_git_worktrees: true
```

| Mode | Concurrent agents | Behaviour |
|---|---:|---|
| SOLO | 0 | Lead performs all work |
| ECONOMY | 1–3 | Delegate only high-value independent tasks |
| PARALLEL | 4–5 | Parallel research, implementation and testing |
| ULTRA | 6–8+ | Maximum productive parallelism |

`parallel_agents: false` disables all delegation regardless of mode.

## How delegation actually runs (tooling facts)
- Children are launched with T3 `delegate_task` (Claude provider), `isolation: worktree`, each on its own
  branch created from `main`. The lead merges branches into `main`.
- Opus for architecture-heavy work (GXM renderer, converter, streaming); Sonnet for well-scoped work.
- Children must commit to their own branch, never touch files outside their ownership list (see
  TASK_GRAPH.md), and report: changes, files, tests, measurements, issues, integration needs, next task.
