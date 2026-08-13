# AGENTS.md

Operational playbooks for agents and contributors working in this repository.

---

## Git push policy (coding agents)

**A coding agent MUST NOT run `git push` without explicit, per-push permission
from the user.** This is a hard rule.

- Committing locally is fine. **Pushing is not** — `git push` (to any branch or
  remote, including force-push and PR branches) requires the user to explicitly
  approve **that** push. Approval for one push does **not** carry over to the next.
- Phrases like "commit and push" or "push it" in the user's message count as
  explicit permission for that single push. A standing instruction to "always
  push" does not — confirm each time.
- **Before every push, run the secret-scanning audit below and confirm it is
  clean.** If any new gitleaks finding or any trufflehog *verified* secret
  appears, **do not push** — stop and report.

Pre-push checklist:

1. Run the [secret-scanning one-shot](#one-shot) → must print `SECRET SCAN CLEAN`.
2. Have explicit user permission for this specific push.
3. Only then `git push`.

---

## Secret-scanning audit (gitleaks + trufflehog)

Run this before **making the repo public**, before **tagging a release**, and
periodically on `main`. It scans both the working tree and the **full git history**
(making a repo public exposes all history, not just the current tree) for leaked
credentials, private keys, and tokens.

Two complementary tools are used:

| Tool | Strength | Binary |
| --- | --- | --- |
| **gitleaks** | Fast regex/entropy rules; scans full git history; config-driven allowlist | `/usr/bin/gitleaks` (on `PATH`) |
| **trufflehog** | Detector-based; **live-verifies** whether a secret is an active credential | `~/local/bin/trufflehog` (v3.96.0) |

If `~/local/bin` is not on your `PATH`, call trufflehog by full path as shown below.

**Version drift:** the documented baseline was measured with trufflehog **v3.95.3**,
but the binary self-updated to **v3.96.0**. v3.96.0 introduced a regression in the
**Lob** detector: it now matches — and falsely "verifies" — any `test_`-prefixed C
identifier (e.g. `test_nanopdf_c_writer_viewer_preferences`), reporting them as
`verified_secrets` when they are plain function names. The one-shot below therefore
runs with `--exclude-detectors=Lob` so the gate stays meaningful. A real Lob key
(`(live|test)_[a-f0-9]{35}`) is still caught by the pattern below as an *unverified*
candidate and triaged by hand; revisit and drop the exclusion once upstream fixes
the detector.

### 1. gitleaks — history + working tree

gitleaks reads `.gitleaks.toml` (committed at the repo root). That config extends
the default ruleset and **allowlists known throwaway test-only key material** (crypto
unit-test vectors + a doc example), so a clean run reports **0 findings** — meaning
any new finding is a real alert.

```bash
# Full git HISTORY (every commit on the current branch)
gitleaks detect --source . --config .gitleaks.toml --redact --no-banner \
  --report-format json --report-path gitleaks-history.json

# Working TREE only (includes uncommitted/untracked files; --no-git ignores history)
gitleaks detect --source . --no-git --config .gitleaks.toml --redact --no-banner \
  --report-format json --report-path gitleaks-tree.json
```

**Pass criteria:** both runs log `no leaks found` (`leaks found: 0`). gitleaks exits
non-zero (1) when leaks are found, 0 when clean — usable directly in CI.

### 2. trufflehog — verification pass

trufflehog tells you whether a candidate secret is an **active, working** credential.
`--no-update` skips the self-update network call; `--only-verified` keeps the signal
to confirmed-live secrets. **`--exclude-detectors=Lob` is mandatory** — see the
version-drift note above: the v3.96.0 Lob detector false-verifies `test_`-prefixed
C identifiers and would otherwise fail every scan.

```bash
# Git history, only live/verified secrets (the must-be-zero signal)
~/local/bin/trufflehog git "file://$(pwd)" --no-update --only-verified --exclude-detectors=Lob --fail

# Working tree incl. untracked files (catches secrets staged before they're committed)
~/local/bin/trufflehog filesystem . --no-update --only-verified --exclude-detectors=Lob --fail

# Deeper pass — also surface UNVERIFIED candidates for manual triage (JSON)
~/local/bin/trufflehog git "file://$(pwd)" --no-update --json > trufflehog-git.json
```

**Pass criteria:** `verified_secrets: 0` in the run summary. With `--fail`, a verified
secret makes trufflehog exit non-zero. Unverified candidates are expected (see baseline)
and are triaged by hand, not auto-failed.

### 3. Interpreting results — known baseline

As of this writing a clean scan looks like:

- **gitleaks:** `0` findings (with `.gitleaks.toml`). Without the allowlist it reports
  the `private-key` rule on these **test-only** files — all safe, all allowlisted:
  `ncrypto/tests/test_rsa.c`, `ncrypto/tests/test_cms.c`,
  `tests/unit/security/test_rsa_pk.cc`, `tests/unit/security/test_asn1_cms.cc`,
  and the doc example in `examples/pdfsign/README.md`.
- **trufflehog:** `verified_secrets: 0` (with the `--exclude-detectors=Lob` workaround
  for the v3.96.0 regression described above). It still flags the crypto unit-test
  fixtures as **unverified** `PrivateKey` candidates — a 1024-bit RSA test key and
  test certificates, not real credentials — and these are triaged by hand, not
  auto-failed.

### 4. Triage rule

- **New gitleaks finding** (anything beyond the allowlisted baseline) → **stop**.
- **Any trufflehog `verified` secret** → **stop, treat as a live leak**.

To remediate a real leak:
1. Remove the secret from the code and **rotate/revoke** it at the provider — assume
   it is already compromised once committed.
2. If it was ever committed, it is in history: rewrite history
   (`git filter-repo` / BFG) and force-push **before** the repo goes public.
3. Only add an entry to `.gitleaks.toml` when you have **confirmed** the match is a
   non-secret (test fixture, documentation example). Never allowlist a real secret.

### One-shot

```bash
gitleaks detect --source . --config .gitleaks.toml --redact --no-banner \
  && gitleaks detect --source . --no-git --config .gitleaks.toml --redact --no-banner \
  && ~/local/bin/trufflehog git "file://$(pwd)" --no-update --only-verified --exclude-detectors=Lob --fail \
  && ~/local/bin/trufflehog filesystem . --no-update --only-verified --exclude-detectors=Lob --fail \
  && echo "SECRET SCAN CLEAN"
```
