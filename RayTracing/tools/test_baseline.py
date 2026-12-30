"""The offline tests' outputs against a baseline (docs/plan.md, "Code health before stage 5" (11)).

  test_baseline.py save   keep build/test_output, a complete run of tools/run_tests.sh with every test passed, as the
                          baseline of its mode (with --gbv or without: GPU-based validation moves the fake frames'
                          counts) in build/test_baseline/<mode>/
  test_baseline.py repeat RUN1 RUN2 [RUN3 ...]  compare completed run folders without changing the baseline.
                          Report the observed range of each varying decimal field. Any difference still fails.
  test_baseline.py diff   compare build/test_output with the baseline of its mode, test by test: the same lines but
                          the measured times (a number with ms or us, the timed blocks' count, every number on the
                          lines that report a run's times), else the lines that differ
A run that was cut short (tools/run_tests.sh writes run.txt only at its end) is refused either way.
Exit code 0 when saved, or when the run passed and every test prints what its baseline printed.

Lines that differ from run to run of one build (a difference within these is not a change):
- probes: two bounce-cache lines, +-0.001 at a percentile, +-0.03% on tiles.
- probes_rr: three lines, +-0.02 at a percentile, +-0.03 at the darkest tenth's median and +-0.3% in the stretch's
  tiles with build 61's rule (three runs of one build on 2026-12-09, five of two on 2026-12-10). A build whose
  path-traced base pass compiles anew can move the stretch's tiles beyond that: 4.1-4.5% over three runs of R4's
  build against 3.7-3.75% over two of R0's, the percentiles within their spread (2026-12-10); 3.0-3.3% over two runs
  of the learned colours' build against 3.9% (2026-12-12).
- pt_reference: ours against the reference up to +-0.02 at a percentile (+-0.03 at the 90th of the third rough
  dielectrics' specular line, three runs on 2026-12-10), +-0.04 on the characters' 49 tiles (two runs of one build
  and the baseline, 2026-12-09).
- albedo: the learned colours against the G-buffer at the median 0.0230-0.0257 (four runs of one build, 2026-12-13),
  0.0241-0.0295 (four runs of 79040f7's, 2026-12-13; the 90th percentile 0.0604-0.0629).
  Session 116, four runs (one full, three alone): 0.0237-0.0241 at the median, 0.0628-0.0659 at the 90th.
  Session 117, four runs (one full, three alone) gave medians of 0.0239-0.0256 and 0.0605-0.0663 at the 90th.
"""

import difflib
import hashlib
import pathlib
import re
import shutil
import sys
import tempfile
from decimal import Decimal

INVENTORY = pathlib.Path(__file__).with_name("gpu_cases.txt")
ROOT = pathlib.Path(__file__).resolve().parent.parent
OUTPUT = ROOT / "build" / "test_output"
BASELINES = ROOT / "build" / "test_baseline"
TIME = re.compile(r"\d+(?:\.\d+)?\s?(?:ms|us)\b")
BLOCKS = re.compile(r"\(\d+ blocks timed\)")
# Lines that report a run's times (probes_test's cost lines name the unit once for two times: "1.000 and 0.977 ms").
TIMED_LINE = re.compile(
    r"GPU time of our work|GPU time on Kalm's scene|CPU under the capture's lock|the manager's calls|"
    r"the cost \(the mean of 16 frames"
)
# The add-on's log windows in the manager test ("frame N: ...") and the sun test's whole-run counters: when a readback
# comes back moves their numbers from one frame to the next, so only their wording is compared (the tests' own checks
# and result lines hold the numbers that must not move). So too the keep test's phase E (build 61): which instances the
# fit judgement names turns with the frame count, which the phases before it reach after waits of varying length.
RUN_LINE = re.compile(r"^frame \d+: |^  over the whole run: |^E[1-6], |^  named per chain|^  of the \d+ groups only")


def normal(line):
    if RUN_LINE.search(line):
        return re.sub(r"\d+(?:\.\d+)?", "N", line)
    line = BLOCKS.sub("(N blocks timed)", line)
    # How many frames a group took to build moves with the readbacks too (the group tests check its bounds).
    line = re.sub(r"after \d+ frames", "after N frames", line)
    # So does how the albedo test's rounds split between the capture and the 400 frames after it (2026-11-23: 8 and 94
    # in the baseline, 6 and 96 in a run of the same code; the test checks at least 4 later rounds).
    line = re.sub(r"^albedo: \d+ rounds", "albedo: N rounds", line)
    # The masks' rounds alike (2026-11-23: 4 in the baseline, 5 in a run with the masks' code untouched; what they
    # claim and mask is still compared).
    line = re.sub(r"^masks: \d+ rounds", "masks: N rounds", line)
    line = re.sub(r"^the pool after \d+ later rounds", "the pool after N later rounds", line)
    if TIMED_LINE.search(line):
        line = re.sub(r"\d+\.\d+", "T", line)
    return TIME.sub("T ms", line)


def normal_lines(text):
    """A test's output normalized line by line, each run of consecutive log window lines ("frame N: ...") sorted: when
    a readback comes back can move a line within its window too (2026-11-21: the manager test's "Batches" and "Albedo"
    lines once came after the line that had followed them, then matched again in three runs in a row)."""
    lines = [normal(l) for l in text.splitlines()]
    out, run = [], []
    for line in lines:
        if line.startswith("frame N: "):
            run.append(line)
            continue
        out.extend(sorted(run))
        run = []
        out.append(line)
    out.extend(sorted(run))
    return out


def kept(path):
    """A test's output a baseline holds: not the run's summary, nor run_perf_tests.sh's timings (perf_*.txt, written
    into the same folder: a save after the perf tests kept them once, and every later diff found them missing)."""
    return path.name != "run.txt" and not path.name.startswith("perf_")


def run_of(folder):
    """The run's mode and failures from its run.txt; None when the run did not finish."""
    path = folder / "run.txt"
    if not path.exists():
        return None
    fields = {}
    for line in path.read_text().splitlines():
        key, _, value = line.partition(" ")
        if key in fields:
            return None
        fields[key] = value
    if fields.get("mode") not in ("plain", "gbv") or not fields.get("failed", "").isdecimal():
        return None
    return fields["mode"], int(fields["failed"])


def validate_inventory(folder, *, require_hashes=False, executables=None):
    cases = [line.split() for line in INVENTORY.read_text().splitlines() if line.strip()]
    required = {row[0] for row in cases if row[1] == "required"}
    names = (folder / "executed.list").read_text().splitlines()
    ran = set(names)
    if not ran or len(names) != len(ran) or not required <= ran <= {row[0] for row in cases}:
        raise ValueError(f"invalid executed.list (missing required tests: {sorted(required - ran)})")
    actual = {p.stem for p in folder.glob("*.txt") if kept(p)}
    if ran != actual:
        raise ValueError(f"outputs disagree with executed.list: {sorted(ran ^ actual)}")

    # Older baselines predate fingerprints. Every new full run records both
    # the executable used and the exact bytes produced for each case.
    lines = (folder / "run.txt").read_text().splitlines()
    receipts = [line.split() for line in lines if line.startswith("case.")]
    sealed = "reports sha256" in lines
    if require_hashes or sealed or receipts or any(line.startswith("reports ") for line in lines):
        if not sealed or len(receipts) != len(ran) or {r[0][5:] for r in receipts} != ran:
            raise ValueError("incomplete GPU report fingerprints")
        for row in receipts:
            if len(row) != 3 or not all(re.fullmatch("[0-9a-f]{64}", value) for value in row[1:]):
                raise ValueError(f"invalid fingerprint for {row[0]}")
    hashes = {row[0][5:]: row[2] for row in receipts}
    if executables is not None:
        executables.update({row[0][5:]: row[1] for row in receipts})
    for name in sorted(ran):
        data = (folder / f"{name}.txt").read_bytes()
        if not data.strip():
            raise ValueError(f"empty GPU report: {name}")
        if sealed and hashlib.sha256(data).hexdigest() != hashes[name]:
            raise ValueError(f"GPU report changed after execution: {name}")
    return ran


def coverage(ran):
    return f"Required GPU cases run: {len(ran)}"


def save_baseline(baseline, outputs):
    report = coverage(validate_inventory(OUTPUT, require_hashes=True))
    previous = baseline.with_suffix(".previous")
    BASELINES.mkdir(parents=True, exist_ok=True)
    if previous.exists():
        if baseline.exists():
            raise ValueError(f"review the previous baseline in {previous} before saving again")
        previous.rename(baseline)
    with tempfile.TemporaryDirectory(dir=BASELINES) as tmp:
        staged = pathlib.Path(tmp) / "new"
        staged.mkdir()
        files = [OUTPUT / "run.txt", OUTPUT / "executed.list", *outputs]
        for source in files:
            shutil.copyfile(source, staged / source.name)
        validate_inventory(staged, require_hashes=True)
        if run_of(staged) != (baseline.name, 0) or any(
            source.read_bytes() != (staged / source.name).read_bytes() for source in reversed(files)
        ):
            raise ValueError("test results changed during save")
        had_baseline = baseline.exists()
        if had_baseline:
            baseline.rename(previous)
        try:
            staged.rename(baseline)
        except BaseException:
            if had_baseline and not baseline.exists():
                previous.rename(baseline)
            raise
        if had_baseline:
            shutil.rmtree(previous)
    return report


# Decimal measurements only. Integral counters, labels and structural changes
# stay visible as text differences, never as a numeric noise allowance.
MEASUREMENT = re.compile(r"[-+]?\d+(?:\.\d+(?:[eE][+-]?\d+)?|[eE][+-]?\d+)")


def repeat_report(folders):
    if len(folders) < 2 or len({p.resolve() for p in folders}) != len(folders):
        raise ValueError("supply at least two distinct finished run directories")
    run = run_of(folders[0])
    names = None
    reference = {}
    for folder in folders:
        if run is None or run[1] or run_of(folder) != run:
            raise ValueError(f"need successful runs of the same mode: {folder}")
        binaries = {}
        cases = validate_inventory(folder, executables=binaries)
        if names is None:
            print(coverage(cases))
            reference = binaries
            if not reference:
                print("Legacy runs: executable identity cannot be verified.")
        if names is not None and cases != names:
            raise ValueError(f"case lists differ: {sorted(cases ^ names)}")
        if bool(reference) != bool(binaries):
            raise ValueError("cannot mix legacy and fingerprinted repeats")
        if binaries != reference:
            changed = sorted(name for name in cases if binaries[name] != reference[name])
            raise ValueError(f"executable changed between repeats: {changed}")
        names = cases
    assert names is not None
    different = 0
    for name in sorted(names):
        runs = [normal_lines((folder / f"{name}.txt").read_text()) for folder in folders]
        if all(lines == runs[0] for lines in runs[1:]):
            continue
        different += 1
        if len({len(lines) for lines in runs}) != 1:
            print(f"{name}: line counts changed")
            continue
        for row, lines in enumerate(zip(*runs, strict=True), 1):
            if len(set(lines)) == 1:
                continue
            label = f"{name}:{row}"
            if len({MEASUREMENT.sub("#", line) for line in lines}) > 1:
                print(f"{label} changed text or counters: {lines!r}")
                continue
            values = [MEASUREMENT.findall(line) for line in lines]
            for column, field in enumerate(zip(*values, strict=True), 1):
                if len(set(field)) == 1:
                    continue
                low, high = min(map(Decimal, field)), max(map(Decimal, field))
                print(f"{label} decimal {column}: {low}..{high} (spread {high - low})")
    print(f"{len(folders)} runs: {len(names) - different}/{len(names)} normalized outputs identical")
    return int(bool(different))


def main():
    if sys.argv[1:2] == ["repeat"]:
        try:
            return repeat_report([pathlib.Path(p) for p in sys.argv[2:]])
        except (OSError, ValueError) as error:
            print(f"invalid repeats: {error}")
            return 2
    if len(sys.argv) != 2 or sys.argv[1] not in ("save", "diff"):
        print(__doc__)
        return 2
    run = run_of(OUTPUT)
    if run is None:
        print(f"{OUTPUT} holds no finished run of tools/run_tests.sh")
        return 2
    mode, failed = run
    baseline = BASELINES / mode
    outputs = sorted(p for p in OUTPUT.glob("*.txt") if kept(p))
    if sys.argv[1] == "save":
        if failed != 0:
            print(f"the run has {failed} failed tests: not kept as a baseline")
            return 1
        try:
            print(save_baseline(baseline, outputs))
        except (OSError, ValueError) as error:
            print(f"baseline save failed: {error}")
            return 1
        print(f"kept {len(outputs)} tests' outputs as the {mode} baseline")
        return 0
    if run_of(baseline) is None:
        print(f"no {mode} baseline in {baseline}: test_baseline.py save after a run")
        return 2
    try:
        if run_of(baseline) != (mode, 0):
            raise ValueError(f"expected a successful {mode} baseline")
        validate_inventory(baseline)
        print(coverage(validate_inventory(OUTPUT)))
    except (OSError, ValueError) as error:
        print(f"invalid comparison: {error}")
        return 1
    differ = 0
    names = sorted({p.name for p in outputs} | {p.name for p in baseline.glob("*.txt") if kept(p)})
    for name in names:
        ours, theirs = OUTPUT / name, baseline / name
        if not ours.exists() or not theirs.exists():
            print(f"{name}: only in {'the baseline' if theirs.exists() else 'this run'}")
            differ += 1
            continue
        a = normal_lines(theirs.read_text(errors="replace"))
        b = normal_lines(ours.read_text(errors="replace"))
        if a == b:
            print(f"{name}: as the baseline")
            continue
        differ += 1
        lines = list(difflib.unified_diff(a, b, "baseline", "this run", n=0, lineterm=""))
        print(f"{name}: differs ({sum(1 for l in lines if l[:1] in '+-' and l[:3] not in ('+++', '---'))} lines)")
        for line in lines[2:22]:
            print("  " + line[:300])
        if len(lines) > 22:
            print(f"  ... {len(lines) - 22} more")
    print(f"{mode}: {len(names) - differ} of {len(names)} tests print what the baseline printed")
    if failed:
        print(f"the run has {failed} failed tests")
    return 1 if failed or differ else 0


if __name__ == "__main__":  # importable for its normal_lines (a whole test's diff)
    sys.exit(main())
