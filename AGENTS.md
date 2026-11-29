# AGENTS.md

Operational notes for AI agents working in this repo, distilled from actual
decoder-development sessions. This complements `docs/CONTRIBUTING.md` (the
human-facing contributor guide) with concrete commands, verification
workflow, and design lessons learned directly from maintainer feedback.
Read `docs/CONTRIBUTING.md` first for commit message format and code style;
this file is about *how* to do the work reliably.

## Repo layout

- `src/devices/*.c` — one file per decoder (sometimes several related
  decoders per file, e.g. `schraeder.c` has `schraeder`, `schrader_EG53MA4`,
  `schrader_SMD3MA4`, `schrader_NIS315G3`, `schrader_MRXBC5A4`).
- `include/rtl_433_devices.h` — the `DECL(...)` registration list. New
  decoders go at the very end, before `/* Add new decoders here. */` —
  never insert in the middle, since protocol numbers are assigned by
  position and renumbering breaks existing users' `-R N` scripts.
- `src/CMakeLists.txt` — lists every decoder `.c` file explicitly (no glob).
  A new file must be added here or the build silently won't include it
  (you'll get a link error referencing the missing symbol, not a clear
  "file not compiled" message).
- `conf/*.conf` — standalone flex-decoder configs (no C code), for devices
  simple enough to describe declaratively. See `Hosmart-HS002.conf` for an
  example. These also get a protocol number and appear in
  `rtl_433.example.conf`.
- `maintainer_update.py` — regenerates `README.md`'s protocol list,
  `conf/rtl_433.example.conf`, and man pages from the built binary's `-R`
  help output. **Requires a clean git tree** (it hard-fails otherwise) and
  a built binary at `build/src/rtl_433`. Run it after registering any new
  decoder, as its own follow-up commit if the decoder commit is already
  made, or in the same commit if not yet committed.
- `rtl_433_tests/` (separate git repo, checked out as a subdirectory here
  and gitignored by this repo's `.gitignore`) — real capture files and
  regression fixtures. See below.

## Build

```
cd build && cmake --build . --target rtl_433 -j$(nproc)
```
Rebuild after every source change before testing — there is no
watch/auto-rebuild.

## Decoder file header conventions

- Order at the top of a decoder `.c` file: copyright/license comment block
  first, then `#include "decoder.h"`, then the longer `/** ... */` doc
  comment describing the protocol/packet format. Don't put the `#include`
  after the doc comment.
- Doxygen runs over these doc comments as its own CI job (`doc_check_job`
  / "Build documentation" in `.github/workflows/check.yml`, separate from
  the style-check job), with warnings treated as errors. Any `@word` (e.g.
  a GitHub `@username` mention) is parsed as a Doxygen command and breaks
  the build if it's not one — escape it as `\@word`. Grep the codebase for
  `\\@` to see the existing pattern before assuming a mention needs no
  escaping.

## Running the Doxygen check locally

Run this in the test phase whenever a decoder's doc comment changed
(new/edited `/** ... */` block, especially anything with `@`) — it's
cheap and catches exactly the kind of break `\@` escaping fixes, before
CI does:

```bash
cmake -B /tmp/doxygen_build -DBUILD_DOCUMENTATION=ON -DENABLE_RTLSDR=OFF -DENABLE_SOAPYSDR=OFF
cmake --build /tmp/doxygen_build --target doc_doxygen -- -j$(nproc) 2>&1 | grep -i "warning\|error"
rm -rf /tmp/doxygen_build
```
A clean run only prints the pre-existing, harmless `HTML_TIMESTAMP...
obsolete` warning. Anything else (e.g. `error: Found unknown command
'@word' (warning treated as error, aborting now)`) is a real regression.

## Running the symbolizer check locally

CI's "Check symbol errors" job (`symbolizer_check_job`) parses the decoder
sources for their model names, so it is not covered by `ctest` or the
regression suite. Run it whenever a decoder's `data_make()` or doc comment
changed:

```bash
./tests/symbolizer.py check
```
`::notice` lines are informational; any `::error` line is a regression.
The model key must be a string literal in `data_make()`: a model passed in
a variable (`DATA_STRING, model`) fails with `models not found for <decoder>`.
Use one `DATA_COND` entry per model string instead.

## Adding or changing a decoder: the verification workflow

Don't trust a decoder until you've proven it against real data. The
pattern that has actually caught bugs in this project (channel-order
mistakes, wrong scale factors, off-by-one bit offsets):

1. **Get real data first.** Check the linked GitHub issue for attached
   `.zip`/`.txt` files with captures or raw hex codes — they're very often
   still live years later. `curl -sL -o file.zip <url>` and inspect before
   writing any code.
2. **Cross-check by hand before trusting the C code.** For checksums
   especially, replicate the arithmetic in a throwaway Python snippet
   against the raw bytes and confirm it matches every sample you have,
   *before* wiring it into the decoder. This catches sign/endianness bugs
   much faster than rebuild-and-run cycles.
3. **Verify against ground truth, not just "it decodes something".**
   Cross-reference decoded values against whatever the issue reporter
   independently observed (a display readout, a serial console log, a
   printed device serial number, an annotated bit-bench table) — matching
   digit-for-digit is the bar, not just "checksum passes."
4. **Use `-y` for quick iteration without a capture file:**
   `rtl_433 -y '{55}fe8565...' -F json` feeds a raw demodulated code
   straight to the decoder pipeline, no `.cu8` needed. To get a real
   capture's raw code for reuse this way:
   `rtl_433 -r file.cu8 -vvv -F log 2>&1 | grep "codes"` (look for the
   `pulse_slicer_*` line matching your modulation, not just your own
   `decoder_log_bitrow` output — the former is the full frame including
   preamble, which is what `-y` needs).
5. **Run the existing regression suite before AND after your change** (see
   below) — for any file whose model your change touches, and ideally the
   whole suite. Silence/false-positive warnings from *other* decoders
   pre-exist and are not your problem; a previously-passing record turning
   red is.
6. **`maintainer_update.py` after registering a new decoder**, as its own
   commit if the decoder is already committed.
7. **Run the Doxygen check** (see "Running the Doxygen check locally"
   above) whenever you touched a decoder's `/** ... */` doc comment —
   don't rely on catching `@word` escaping issues by eye.
8. **Run the symbolizer check** (see "Running the symbolizer check
   locally" above) whenever you touched a decoder's `data_make()` or doc
   comment.

## rtl_433_tests conventions

Two fixture styles coexist; pick based on what data you actually have:

**`.cu8` + `.json` pairs** (real IQ captures): `tests/<device>/<NN>/gXXX.cu8`
with a matching `.json` of expected decoded output (one JSON line per
repeated transmission in the capture). Special files recognized by the
test runner, one per directory:
- `protocol` — a bare protocol number (or number as text) to restrict
  `-R` to, when the device collides with something else, or when a
  directory tests one specific decoder among several sharing a wire format.
- `ignore` — presence alone skips the whole directory (signal too
  marginal/broken to be a reliable regression check).
- `samplerate` — overrides the default 250000 assumed sample rate.

**`codes_test.txt` / `codes_test.json`** (dense corpus without full
captures): one `{N}<hex>` demodulated code per line in `.txt` (with a
`#`-commented annotation above each), and matching expected JSON lines in
`.json`. Use this when you have many known-good messages from an issue
thread's text (bit-bench tables, `-vvv` log dumps) but not the underlying
`.cu8` for most of them — much cheaper than trying to reconstruct fake IQ
captures. See `tests/esun_en2053/` or `tests/fineoffset/fineoffset_wh2A/`
for real examples. **This isn't wired into any automated runner** — there's
no script that feeds `codes_test.txt` through `-y` and diffs against
`codes_test.json` automatically. Verify it yourself before committing:

```bash
grep -oP '\{[0-9]+\}[0-9a-f]+' codes_test.txt | while read -r code; do
  rtl_433 -y "$code" -F json
done  # compare line-for-line against codes_test.json by hand/diff
```

**`/` is a row separator, not a repeat marker — and it doesn't do what it
looks like it does when placed between two `{N}...}` groups.** Each `{`
already starts a new row on its own once any row exists; a `/` before it
starts *another* new row first, since `-y`'s parser (`bitbuffer_parse` in
`src/bitbuffer.c`) unconditionally begins a fresh row on `/` and again on
the next `{`, with no check for whether the row the `/` just opened ever
got any bits. So `{30}CODE/{30}CODE/{30}CODE` (meant to look like "3
repeated rows") actually parses as 5 rows: the real code, an empty `{0}`
row, the real code again, another empty row, the real code a third time.
This happens to still work for decoders that use
`bitbuffer_find_repeated_row()` (the empty rows just don't match and are
ignored), which is why it went unnoticed in a committed fixture for a
while — but it's not what the syntax looks like it's doing, and isn't
guaranteed to work for every decoder. To write N literal back-to-back
repeated rows for a `-y` test code, just concatenate the `{N}...}` groups
directly with **no** `/` between them: `{30}CODE{30}CODE{30}CODE`.

Regenerating a device's reference JSON after a decoder change: just re-run
`rtl_433 -r file.cu8 -F json` and overwrite — but check the diff carefully.
If an unrelated decoder false-positives on the same capture (common on
noisy real-world captures — a busy street, multiple sensors in range), its
line does **not** belong in the reference file; the test runner's
first-model-wins filtering will otherwise silently drop it and desync from
what you committed.

Directory layout convention: a top-level `README.md` per device (protocol
notes, checksum, links to the source issue/PR) plus numbered subdirs for
capture batches. When a device needs its own decoder-specific fixtures but
shares a directory with a related device (e.g. two models decoded by
variants of the same protocol), a new numbered subdir with its own
`protocol` file is cheaper than a whole new top-level directory — see
`tests/Schrader_TPMS_SMD3MA4/03/`.

## Testing commands

```bash
# one device directory
python3 bin/run_test.py -I time --first-line \
  -c <path-to-rtl_433-binary> -C <path-to-conf-dir> -t tests/<device>

# whole corpus (takes a few minutes; ~2000 records)
python3 bin/run_test.py -I time --first-line \
  -c <path-to-rtl_433-binary> -C <path-to-conf-dir>
```
Run from the `rtl_433_tests` repo root. `-I time` ignores the `time` field
(always different per run). `--first-line` only compares the first decoded
record per file — the convention used throughout this repo's fixtures.
"N false positive(s) in other decoders" warnings are informational, not
failures — check whether they pre-exist on the unmodified codebase before
assuming your change caused them.

**`-C` must point at the *main* rtl_433 repo's `conf/` directory, not
anything inside `rtl_433_tests`** — that repo has no `conf/` of its own.
Passing a relative `-C conf` while your shell is inside `rtl_433_tests`
silently resolves to a nonexistent directory: it doesn't error, it just
means every fixture that needs a flex-decoder `.conf` file (via the
`protocol` marker pointing at a filename instead of a bare number) fails
to find it and produces no output. This doesn't affect compiled (`-R N`)
decoders, so it can go unnoticed for a long time and get misreported as
"N pre-existing baseline failures" — always pass an absolute path to be
sure, e.g. `-C /path/to/rtl_433/conf`.

## Git workflow

- This repo uses feature branches (`feat-<short-name>`) rather than
  committing directly to `master` for anything beyond small fixes already
  reviewed inline — check `git branch -a` for the live convention in use.
  If you've been working on `master` and need to hand off for review,
  branch off the tip, then `git reset --hard origin/master` to leave
  `master` clean.
- To edit a commit that isn't `HEAD` (e.g. fixing a message, or splitting
  one commit's changes from the next) without `git rebase -i` (disallowed
  — it needs interactive input this environment can't provide): find the
  target commit's parent, `git reset --soft <parent>` (stages every
  change from the target commit *and* everything after it, combined,
  without touching the working tree), then re-stage and re-commit each
  piece in the original order with `git reset HEAD -- <files>` to split
  them back apart. `--soft` never touches the working tree or discards
  object data, so this is safe to redo if you pick the wrong parent.
- Keep a decoder (or a set of changes to one decoder) contained in as few
  logical commits as possible — one commit for "add the decoder", one for
  "fix X in it" — not a separate commit per build-fix, per README
  regeneration, per follow-up tweak made while iterating in the same
  session. Squash those into the commit they belong to before considering
  the work done (see the non-`HEAD` edit technique above); a maintainer
  reviewing history shouldn't have to reconstruct the decoder's final
  state from a trail of "oops" commits.
- Commit message format: see `docs/CONTRIBUTING.md`'s "Commit messages"
  section (`<verb> <decoder_model> <message>` for decoder work).
- Never put `[]` brackets in a commit subject. Write the decoder model
  without them, e.g. `Add Flowis type 2 monthly consumption decoding`,
  not `Add [Flowis] type 2 ...`.
- Keep commit messages and code comments short and concise. State the
  fact or the fix, not the investigation that led to it — leave out
  play-by-play narration, exhaustive evidence, and speculative asides.
  A comment should say what and why in one line where possible; a
  commit body is a few short lines, not several paragraphs.
- Copyright header: attribute to whoever is actually doing the work in
  this session context, not the AI — see `docs/CONTRIBUTING.md`'s code
  style section for the exact header format.
- Don't add a `Co-Authored-By` trailer unless asked.
- Verify build + full test suite pass before considering a change done,
  every time — this project's regression suite is cheap to run (a few
  minutes) and has caught real cross-decoder collisions in this session
  that would otherwise have shipped silently.
