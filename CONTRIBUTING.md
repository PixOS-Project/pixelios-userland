# Contributing

Thanks for looking. This is hardware bring-up, so a few rules keep it safe and honest.

- **Safety first.** Read [docs/SAFETY.md](https://github.com/PixOS-Project/pixelios-kernel/blob/main/docs/SAFETY.md). Code that runs before the kernel
  (`shim/`) must stay read-only toward storage unless a change is reviewed as a hardware writer.
  `tools/test-bluejay-boot.py` audits the built objects and fails the build when a write path
  appears; do not weaken it to make a change pass.
- **Observations vs. guesses.** Notes and PRs say what was seen on a device and what is inferred.
  Include the build/commit under test.
- **Never commit private data.** No device serials, IMEI, partition dumps, Apple firmware,
  keys or `.env` files. `tools/validate-repo.py` (in pixelios-kernel) and the `.gitignore` help, they do not replace care.
- **Tests.** Host tests live next to the code: `tools/test_*.py` here; `shim/*_host_test.c` and `tools/test_*.py` in pixelios-kernel,
  where `tools/check-all.sh` runs them (this repository has no gate script of its own). New logic gets one.
- **New devices** go in their own tree (`tools/pix new-device`, see [docs/PORTING.md](https://github.com/PixOS-Project/pixelios-site/blob/main/docs/PORTING.md)); do not
  add per-phone conditionals to the shared shim. A port is several PRs, starting with an issue: see "Large work and new boards" below.
- **Hardware you do not own.** Please do not open "works on my device" PRs for other phones
  without logs; say which board and bootloader you used.

**AI assistance is part of how this project works.** You may use it too: you are responsible for what you
submit, say which parts were generated and what you tested on hardware, and never feed secrets, serials or
firmware into prompts or commits. See [docs/AI_DEVELOPMENT.md](docs/AI_DEVELOPMENT.md).

## Getting started

1. Read [README.md](README.md), [docs/STATUS.md](https://github.com/PixOS-Project/pixelios-site/blob/main/docs/STATUS.md) and [ROADMAP.md](ROADMAP.md) to see what exists and what is wanted.
2. Set up: the build steps in [docs/BUILD.md](https://github.com/PixOS-Project/pixelios-kernel/blob/main/docs/BUILD.md). For a kernel change run pixelios-kernel's `tools/check-all.sh` before you push; it must print `GATE PASS`. Here, run the `tools/test_*.py` host tests.
3. Kernel changes are numbered patches in `xnu/patches/` (contiguous, applied in order on xnu-8796). Never edit the fetched upstream tree; add or regenerate a patch.
   `tools/stack-apply` checks that the stack applies on pristine xnu-8796.
4. Prefer changing a table (`soc/*/soc.json`, `device/*/*/board.json`) over copying constants into code, and cite the source of every hardware constant
   (Linux driver at a commit, bootloader decompile, or a measured register dump). Do not invent values.

## Pull requests

- One concern per PR, small commits, a short description of what changed and why. A PR over about 1500 added lines of code
  (Markdown does not count) or 40 files is too large to review: split it (see below).
- Say what you tested: host tests, CI, or a real device (board, bootloader version, build id). Attach the log, with serials and IMEI removed.
- Tag claims in docs: *observed on hardware*, *read from source* or *guess*. "Works" needs a device result.
- Anything that writes to a partition other than `userdata` needs a prior discussion in an issue.
- **No prebuilt binaries.** Commit the source and build it in the root/image step; a binary cannot be reviewed, and it ends up on a phone.
- **Root tweaks are gated on the board.** A change for one phone is keyed on `PIXOS_BOARD` and leaves every other board's root
  unchanged; say in the PR how you checked that (the `tools/test_*.py` host tests, or the build log's job/tweak counts before and after).
- **A draft is fine; "ready for review" means the `tools/test_*.py` host tests pass**, with the output pasted in the PR.
  Kernel-side changes follow pixelios-kernel's CONTRIBUTING.md (`tools/check-all.sh` there must print `GATE PASS`).

The `pr-rules` check (`.github/scripts/pr_rules.py`) enforces the size, binary and CI rules on every PR. When a rule fails it prints
why and what to do instead. A maintainer can set the `maintainer-approved` label after the change was agreed in an issue; binaries
have no override.

## Large work and new boards

A port to another phone is welcome, and it is the kind of work that most needs splitting.

1. **Open an issue first** (here or in pixelios-kernel) with the board, what already runs, and a split plan. Wait for a maintainer to
   agree the plan.
2. **Shared changes go first, alone** (build-script fixes, new tweak hooks, refactors), and leave the Pixel 6a (bluejay) root unchanged.
3. **Then the board's parts** in PRs of one subsystem each (root build, GPU/Mesa, EAGL shim, diagnostics).
4. Maintainers only run Pixel 6a hardware; say plainly which results come from which phone.

## How a PR lands

The public `main` branch is published from the maintainers' working tree in release commits. An accepted PR is applied there, tested
and, where it changes the bluejay root, booted on a Pixel 6a; it reaches `main` in the next release, credited with a `Co-authored-by:`
line, and the PR is closed with a link to that release. That is why a PR is not merged with the GitHub button, and why small, separate
PRs land much sooner than one large branch.

## Reporting a hardware result or a bug

Use the issue templates. Include: phone model and codename, bootloader version, the exact command, the log (USB log or QR capture), and what you expected.
Security or bricking risks: see [SECURITY.md](SECURITY.md). Conduct: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

Small, focused PRs with a clear description are easiest to review.
