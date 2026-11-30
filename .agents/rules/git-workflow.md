## Git Workflow and Repository Awareness

### Repository Detection Protocol

Use the session's branch, remote, and status checks; inspect their roles rather
than assuming `origin` is a fork or that an `upstream` remote exists.

### Git Operation Rules

- Integration and PR comparisons target `develop`, not `master` or remote HEAD.
- Authorization follows [human ownership](../../AGENTS.md#human-ownership).
  Before an explicitly requested push, recheck remotes and use the destination
  specified by the human. Otherwise prefer the personal-fork remote (`fork`
  when present); verify its URL rather than assuming a name establishes its role.
  Ask if the destination is unclear.
- No assistant co-author or generated-by trailers.
- When adapting/superseding another person's PR, verify the original human
  author and credit them with `Co-Authored-By`; skip bot authors.

### dangerhuss fork workflow

Apply this workflow when `origin` is the `dangerhuss/crosspoint-reader` fork.
Verify that `upstream` points to `crosspoint-reader/crosspoint-reader` before
using its refs. Refresh the relevant remote-tracking refs before selecting a base.

1. Create one focused task branch in an isolated Git worktree. Use
   `upstream/develop` as the base when the change can be developed there and its
   PR comparison against `origin/develop` stays focused. If the fork is behind
   and upstream commits would appear in the PR, a separately authorized fork
   sync can bring them into `origin/develop` before the task PR. Refresh the fork
   ref after the sync. Use `origin/develop` when the change depends on fork-only
   work, the upstream branch is unavailable, or the upstream base would still
   include unrelated commits or changes in the PR. Leave existing checkouts
   and their edits intact. Keep task commits off `main`.
2. Use implementation subagents as described in
   [human ownership](../../AGENTS.md#human-ownership). Commit creation and
   amendment require explicit human approval. Before pushing, verify that
   the comparison against `origin/develop` shows one task commit and only
   the intended changes.
3. With explicit authorization to push, publish the task branch to `origin`.
   Target the fork's `develop` branch. The human opens and merges the PR by
   default and may explicitly authorize the agent to perform either action.
4. After a firmware PR merges, verify the merged change on `origin/develop`
   and verify the firmware built from that revision for the intended devices.
   Deploy it promptly to all available devices covered by the user's
   authorization, without waiting for unrelated work. Confirm each device's
   identity and compatible firmware target before writing, then verify the
   installation using the applicable device procedure.
5. After the PR is merged and the merged changes are verified on
   `origin/develop`, check the task worktree for uncommitted or untracked work.
   Preserve that work and any commits that still need to be retained. Remove
   the clean task worktree and verify that its path is absent and Git no longer
   lists it.

### Branch Naming Convention

Use `<type>/<short-description>`, where type is `feat`, `fix`, `refactor`,
`docs`, `test`, `chore`, or `perf`, matching PR title prefixes.

### Commit Message Format

Use `<type>: <short summary>` (summary at most 50 characters), with an optional
body containing relevant facts and verification. Types match branch prefixes.

### When to Commit

A local commit requires explicit human approval, completed requested work,
relevant passing checks, and [firmware-handoff](../skills/firmware-handoff/SKILL.md)
for firmware/build changes. A pure refactor preserves behavior. Do not commit
experiments, failed builds, build warnings, or ignored outputs; inspect status
and `.gitignore` before staging. Exclude unrelated user work. Ask if commit
authorization is unclear.

Hardware testing is required before a PR, not before an approved local commit.
The human owns hardware results and PR prose. PR publication follows
[human ownership](../../AGENTS.md#human-ownership).
