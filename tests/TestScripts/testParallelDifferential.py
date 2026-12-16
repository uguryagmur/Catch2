#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Differential and determinism tests for `--parallel` process workers.

Usage:
    testParallelDifferential.py <ParallelFixtures> <SelfTest> <outdir> <case>

Cases: Reporters, EventDump, ParallelOneIsSerial, Repeated,
FilteredRandomOrder, Orders, RandomGenerators, ShardUnion, OptionsMatrix,
StdoutCaptureXml, StdoutRawConsole, MixedCapture, ListingUnaffected,
SelfTestConsole, SelfTestXml, SelfTestJunit, SelfTestJson, SelfTestMulti.
"""

import os
import re
import sys
import tempfile
import xml.etree.ElementTree as ET

import parallel_test_common as common

REPORTERS = [
    "console",
    "compact",
    "xml",
    "junit",
    "sonarqube",
    "tap",
    "teamcity",
    "automake",
    "json",
]

DETERMINISTIC_ARGS = [
    "--order",
    "lex",
    "--rng-seed",
    "1",
    "--colour-mode",
    "none",
]

BASELINE_ARGS = DETERMINISTIC_ARGS + ["-s", "-w", "NoAssertions"]

SELFTEST_FILTER = "~[!nonportable]~[!benchmark]~[approvals] *"

SELFTEST_REPORTERS = ["console", "xml", "junit", "json"]

# Test cases excluded from the SelfTest differential comparisons.
# Every entry is a (test name, one-line justification) pair. Only
# process-global state that legitimately differs between processes (for
# example, something that records the parent process id) may be listed here.
EXCLUDED_SELFTEST_CASES = [
]

# The replay protocol does not carry the lazy expression itself
# (ReplayEngine reconstructs AssertionResultData with LazyExpression(false)),
# and no real reporter reads it. Only the test EventDump listener prints its
# presence, so it is masked for the dump comparisons.
_LAZY_EXPRESSION_RE = re.compile(r"\s+lazy_expression_present=[01]")

# Benchmark timing values in a structural XML comparison. Only the attributes
# of the XML benchmark elements are masked, so the structure and sample counts
# are still compared.
_BENCHMARK_RESULTS_ATTR_RE = re.compile(
    r'\b(iterations|clockResolution|estimatedDuration)="[^"]*"')
_BENCHMARK_ESTIMATE_ATTR_RE = re.compile(
    r'\b(value|lowerBound|upperBound)="[^"]*"')
_BENCHMARK_OUTLIER_ATTR_RE = re.compile(
    r'\b(variance|lowMild|lowSevere|highMild|highSevere)="[^"]*"')

# Normalization rules ported from tools/scripts/approvalTests.py so that the
# SelfTest output comparison matches the approval test baselines.
_REPO_ROOT = os.path.abspath(
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
_APPROVAL_LANG_FILENAME_RE = re.compile(r'(.+\.[ch]pp)')
_APPROVAL_FILELOC_RE = re.compile(r'''
    (?P<path_prefix>tests/SelfTest/(?:\w+/)*)
    (?P<filename>\w+\.tests\.[ch]pp)
    (?::|\()
    (\d*)
    \)?''', re.VERBOSE)
_APPROVAL_LINE_NUMBER_RE = re.compile(r' line="[0-9]*"')
_APPROVAL_TAP_RE = re.compile(
    r'^((?:not ok)|(?:ok)|(?:warning)|(?:info)) (\d+) -')
_APPROVAL_VERSION_RE = re.compile(
    r'[0-9]+\.[0-9]+\.[0-9]+(-\w*\.[0-9]+)?')
_APPROVAL_NULL_RE = re.compile(r'\b(__null|nullptr)\b')
_APPROVAL_EXE_RE = re.compile(r'\bSelfTest(?:.exe)?\b')
_APPROVAL_HEX_RE = re.compile(r'\b(0[xX][0-9a-fA-F]+)\b')
_APPROVAL_JUNIT_DURATION_RE = re.compile(r' time="[0-9]+\.[0-9]{3}"')
_APPROVAL_DURATION_RE = re.compile(r''' duration=['"][0-9]+['"]''')
_APPROVAL_TIMESTAMP_RE = re.compile(
    r'\d{4}-\d{2}-\d{2}T\d{2}\:\d{2}\:\d{2}Z')
_APPROVAL_SPECIAL_CASE_RE = re.compile(r'file\((\d+)\)')
_APPROVAL_SINCE_EPOCH_RE = re.compile(r'\d+ .+ since epoch')


def _temp_path(outdir, prefix):
    fd, path = tempfile.mkstemp(
        prefix=prefix, suffix=".out", dir=outdir)
    os.close(fd)
    os.remove(path)
    return path


def _read_file(path):
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        return handle.read()


def _remove_quietly(paths):
    for path in paths:
        try:
            os.remove(path)
        except OSError:
            pass


def _combine_streams(stdout, stderr):
    if not stderr:
        return stdout
    if not stdout:
        return "--- stderr ---\n" + stderr
    return stdout + "\n--- stderr ---\n" + stderr


def _normalize_newlines(text):
    return text.replace("\r\n", "\n").replace("\r", "\n")


def _mask_benchmark_xml(text):
    lines = []
    for line in text.splitlines():
        if "<BenchmarkResults" in line:
            line = _BENCHMARK_RESULTS_ATTR_RE.sub(
                lambda match: match.group(1) + '="<duration>"', line)
        elif "<mean " in line or "<standardDeviation " in line:
            line = _BENCHMARK_ESTIMATE_ATTR_RE.sub(
                lambda match: match.group(1) + '="<duration>"', line)
        elif "<outliers " in line:
            line = _BENCHMARK_OUTLIER_ATTR_RE.sub(
                lambda match: match.group(1) + '="<duration>"', line)
        lines.append(line)
    result = "\n".join(lines)
    if text.endswith("\n"):
        result += "\n"
    return result


def _normalize_fixture(text, reporter):
    return _mask_benchmark_xml(common.normalize(text, reporter))


def _run_reporters(binary, args, outdir, reporters, timeout=180):
    paths = []
    try:
        for index in range(len(reporters)):
            paths.append(_temp_path(
                outdir, "diff-{}-{}".format(os.getpid(), index)))
        full_args = list(args)
        for reporter, path in zip(reporters, paths):
            full_args += ["-r", "{}::out={}".format(reporter, path)]
        rc, stdout, stderr = common.run(binary, full_args, timeout=timeout)
        texts = {}
        for reporter, path in zip(reporters, paths):
            texts[reporter] = _read_file(path)
        return rc, stdout, stderr, texts
    finally:
        _remove_quietly(paths)


def _assert_rc(actual, expected, label, stdout, stderr):
    if actual != expected:
        raise AssertionError(
            "{}: exited {}, expected {}\nstdout:\n{}\nstderr:\n{}".format(
                label, actual, expected, stdout, stderr))


def _strip_lazy_expression(lines):
    return [_LAZY_EXPRESSION_RE.sub("", line) for line in lines]


def _dump(binary, args, expected_rc):
    return _strip_lazy_expression(
        common.dump_events(
            binary, args, timeout=180, expected_rc=expected_rc))


def _compare_reporter_runs(binary, outdir, label, base_args, reporters,
                           parallel_counts, timeout=180, expected_rc=None):
    reference_rc, reference_out, reference_err, reference_files = (
        _run_reporters(
            binary, base_args, outdir, reporters, timeout=timeout))
    if expected_rc is not None:
        _assert_rc(
            reference_rc, expected_rc, label + " reference",
            reference_out, reference_err)
    reference_streams = _combine_streams(reference_out, reference_err)
    for reporter in reporters:
        reference_files[reporter] = _normalize_fixture(
            reference_files[reporter], reporter)
    normalized_reference_streams = _normalize_fixture(
        reference_streams, reporters[0])

    for count in parallel_counts:
        parallel_args = list(base_args) + [
            "--parallel", str(count), "--parallel-mode", "processes"]
        rc, out, err, files = _run_reporters(
            binary, parallel_args, outdir, reporters, timeout=timeout)
        parallel_label = "{} N={}".format(label, count)
        _assert_rc(rc, reference_rc, parallel_label, out, err)
        for reporter in reporters:
            common.assert_equal(
                _normalize_fixture(files[reporter], reporter),
                reference_files[reporter],
                "{} {} output".format(parallel_label, reporter))
        common.assert_equal(
            _normalize_fixture(_combine_streams(out, err), reporters[0]),
            normalized_reference_streams,
            "{} command streams".format(parallel_label))


def _case_reporters(binary, outdir):
    base = ["[fixture]"] + BASELINE_ARGS
    for reporter in REPORTERS:
        _compare_reporter_runs(
            binary, outdir, "Reporters {}".format(reporter),
            base, [reporter], [2, 4, 64], timeout=180, expected_rc=42)
    _compare_reporter_runs(
        binary, outdir, "Reporters multi",
        base, ["console", "json"], [2, 4, 64], timeout=180,
        expected_rc=42)


def _case_event_dump(binary, outdir):
    del outdir
    args = ["[fixture]"] + BASELINE_ARGS
    reference = _dump(binary, args, 42)
    if not reference:
        raise AssertionError("EventDump reference dump was empty")
    for count in (2, 4):
        actual = _dump(
            binary,
            args + ["--parallel", str(count), "--parallel-mode", "processes"],
            42)
        common.assert_equal(
            actual, reference, "EventDump N={}".format(count))


def _case_parallel_one_is_serial(binary, outdir):
    base = ["[fixture]"] + BASELINE_ARGS
    serial_rc, serial_out, serial_err, serial_files = _run_reporters(
        binary, base, outdir, ["console", "xml"], timeout=180)
    _assert_rc(
        serial_rc, 42, "ParallelOneIsSerial serial",
        serial_out, serial_err)
    parallel_rc, parallel_out, parallel_err, parallel_files = _run_reporters(
        binary,
        base + ["--parallel", "1", "--parallel-mode", "processes"],
        outdir, ["console", "xml"], timeout=180)
    _assert_rc(
        parallel_rc, serial_rc, "ParallelOneIsSerial",
        parallel_out, parallel_err)
    for reporter in ("console", "xml"):
        common.assert_equal(
            _normalize_fixture(parallel_files[reporter], reporter),
            _normalize_fixture(serial_files[reporter], reporter),
            "ParallelOneIsSerial {} output".format(reporter))
    common.assert_equal(
        _normalize_fixture(
            _combine_streams(parallel_out, parallel_err), "console"),
        _normalize_fixture(
            _combine_streams(serial_out, serial_err), "console"),
        "ParallelOneIsSerial command streams")


def _case_repeated(binary, outdir):
    args = ["[fixture]"] + BASELINE_ARGS
    serial_rc, serial_out, serial_err, serial_files = _run_reporters(
        binary, args, outdir, ["xml"], timeout=180)
    _assert_rc(serial_rc, 42, "Repeated serial", serial_out, serial_err)
    serial_xml = _normalize_fixture(serial_files["xml"], "xml")
    serial_streams = _normalize_fixture(
        _combine_streams(serial_out, serial_err), "console")
    serial_dump = _dump(binary, args, 42)
    if not serial_dump:
        raise AssertionError("Repeated reference dump was empty")

    for run in range(5):
        run_args = args + [
            "--parallel", "4", "--parallel-mode", "processes"]
        label = "Repeated run {}".format(run)
        rc, out, err, files = _run_reporters(
            binary, run_args, outdir, ["xml"], timeout=180)
        _assert_rc(rc, serial_rc, label, out, err)
        common.assert_equal(
            _normalize_fixture(files["xml"], "xml"),
            serial_xml, "{} xml output".format(label))
        common.assert_equal(
            _normalize_fixture(_combine_streams(out, err), "console"),
            serial_streams, "{} command streams".format(label))
        common.assert_equal(
            _dump(binary, run_args, 42), serial_dump,
            "{} event dump".format(label))


def _case_filtered_random_order(binary, outdir):
    args = [
        "[order-a],[order-b]",
        "--order", "rand",
        "--rng-seed", "7",
        "--colour-mode", "none",
    ]
    serial_rc, serial_out, serial_err, serial_files = _run_reporters(
        binary, args, outdir, ["xml"], timeout=180)
    _assert_rc(
        serial_rc, 0, "FilteredRandomOrder serial", serial_out, serial_err)
    serial_xml = _normalize_fixture(serial_files["xml"], "xml")
    serial_streams = _normalize_fixture(
        _combine_streams(serial_out, serial_err), "console")
    serial_dump = _dump(binary, args, 0)
    if not serial_dump:
        raise AssertionError("FilteredRandomOrder reference dump was empty")
    for count in (2, 4):
        label = "FilteredRandomOrder N={}".format(count)
        run_args = args + [
            "--parallel", str(count), "--parallel-mode", "processes"]
        rc, out, err, files = _run_reporters(
            binary, run_args, outdir, ["xml"], timeout=180)
        _assert_rc(rc, serial_rc, label, out, err)
        common.assert_equal(
            _normalize_fixture(files["xml"], "xml"),
            serial_xml, "{} xml output".format(label))
        common.assert_equal(
            _normalize_fixture(_combine_streams(out, err), "console"),
            serial_streams, "{} command streams".format(label))
        common.assert_equal(
            _dump(binary, run_args, 0), serial_dump,
            "{} event dump".format(label))


def _case_orders(binary, outdir):
    for order in ("decl", "lex", "rand"):
        for seed in ("1", "42"):
            args = [
                "[fixture]",
                "--order", order,
                "--rng-seed", seed,
                "--colour-mode", "none",
                "-s", "-w", "NoAssertions",
            ]
            _compare_reporter_runs(
                binary, outdir,
                "Orders {} seed={}".format(order, seed),
                args, ["xml"], [2, 4], timeout=180, expected_rc=42)


def _case_random_generators(binary, outdir):
    del outdir
    args = [
        "generators random failing",
    ] + BASELINE_ARGS
    reference = _dump(binary, args, 42)
    if not any("generated value =" in line for line in reference):
        raise AssertionError(
            "RandomGenerators reference dump did not contain generated "
            "values:\n{}".format("\n".join(reference)))
    for count in (2, 4):
        actual = _dump(
            binary,
            args + ["--parallel", str(count), "--parallel-mode", "processes"],
            42)
        common.assert_equal(
            actual, reference, "RandomGenerators N={}".format(count))


def _xml_test_names(text):
    root = ET.fromstring(text)
    return [elem.attrib["name"] for elem in root.findall("./TestCase")]


def _case_shard_union(binary, outdir):
    base = ["[fixture]"] + BASELINE_ARGS
    whole_rc, whole_out, whole_err, whole_files = _run_reporters(
        binary, base, outdir, ["xml"], timeout=180)
    _assert_rc(whole_rc, 42, "ShardUnion whole", whole_out, whole_err)
    whole_names = _xml_test_names(whole_files["xml"])
    if not whole_names:
        raise AssertionError("ShardUnion whole run matched no test cases")

    shard_names = []
    for index in range(3):
        shard_args = base + [
            "--shard-count", "3", "--shard-index", str(index),
        ]
        serial_rc, serial_out, serial_err, serial_files = _run_reporters(
            binary, shard_args, outdir, ["xml"], timeout=180)
        serial_xml = _normalize_fixture(serial_files["xml"], "xml")
        serial_streams = _normalize_fixture(
            _combine_streams(serial_out, serial_err), "console")
        names = _xml_test_names(serial_files["xml"])
        shard_names.extend(names)

        label = "ShardUnion shard {}".format(index)
        parallel_args = shard_args + [
            "--parallel", "2", "--parallel-mode", "processes"]
        rc, out, err, files = _run_reporters(
            binary, parallel_args, outdir, ["xml"], timeout=180)
        _assert_rc(rc, serial_rc, label, out, err)
        common.assert_equal(
            _normalize_fixture(files["xml"], "xml"),
            serial_xml, "{} xml output".format(label))
        common.assert_equal(
            _normalize_fixture(_combine_streams(out, err), "console"),
            serial_streams, "{} command streams".format(label))
        common.assert_equal(
            _xml_test_names(files["xml"]), names,
            "{} executed names".format(label))

    common.assert_equal(
        sorted(shard_names), sorted(whole_names),
        "ShardUnion union equals whole")


def _case_options_matrix(binary, outdir):
    base = DETERMINISTIC_ARGS
    option_cases = [
        ("section", ["[fixture]", "-c", "outer one"], 42),
        ("filenames-as-tags", ["[fixture]", "-#"], 42),
        ("nothrow", ["[fixture]", "-e"], 42),
        ("warn-noassertions", ["[fixture]", "--warn", "NoAssertions"], 42),
        ("success", ["[fixture]", "-s"], 42),
        ("skip-benchmarks", ["benchmark: tiny", "--skip-benchmarks"], 0),
        ("benchmark-xml", [
            "benchmark: tiny",
            "--benchmark-samples", "2",
            "--benchmark-no-analysis",
        ], 0),
    ]
    for name, args, expected_rc in option_cases:
        _compare_reporter_runs(
            binary, outdir, "OptionsMatrix {}".format(name),
            list(args) + base, ["xml"], [2, 4], timeout=180,
            expected_rc=expected_rc)


def _case_stdout_capture_xml(binary, outdir):
    args = ["[.stdout]"] + BASELINE_ARGS
    _compare_reporter_runs(
        binary, outdir, "StdoutCaptureXml",
        args, ["xml"], [2, 4], timeout=180, expected_rc=42)


def _case_stdout_raw_console(binary, outdir):
    args = ["[.stdout]"] + BASELINE_ARGS
    serial_rc, serial_out, serial_err, serial_files = _run_reporters(
        binary, args, outdir, ["console"], timeout=180)
    _assert_rc(
        serial_rc, 42, "StdoutRawConsole serial", serial_out, serial_err)
    serial_report = _normalize_fixture(serial_files["console"], "console")
    serial_raw_out = _normalize_newlines(serial_out)
    serial_raw_err = _normalize_newlines(serial_err)

    for count in (2, 4):
        label = "StdoutRawConsole N={}".format(count)
        rc, out, err, files = _run_reporters(
            binary,
            args + ["--parallel", str(count), "--parallel-mode", "processes"],
            outdir, ["console"], timeout=180)
        _assert_rc(rc, serial_rc, label, out, err)
        common.assert_equal(
            _normalize_fixture(files["console"], "console"),
            serial_report, "{} reporter file".format(label))
        common.assert_equal(
            _normalize_newlines(out), serial_raw_out,
            "{} process stdout".format(label))
        common.assert_equal(
            _normalize_newlines(err), serial_raw_err,
            "{} process stderr".format(label))


def _run_mixed_capture(binary, args, outdir, timeout=180):
    path = _temp_path(outdir, "diff-mixed-{}".format(os.getpid()))
    try:
        full_args = list(args) + ["-r", "console", "-r", "xml::out=" + path]
        rc, out, err = common.run(binary, full_args, timeout=timeout)
        return rc, out, err, _read_file(path)
    finally:
        _remove_quietly([path])


def _case_mixed_capture(binary, outdir):
    args = ["[fixture]"] + BASELINE_ARGS
    serial_rc, serial_out, serial_err, serial_xml = _run_mixed_capture(
        binary, args, outdir)
    _assert_rc(
        serial_rc, 42, "MixedCapture serial", serial_out, serial_err)
    expected_xml = _normalize_fixture(serial_xml, "xml")
    expected_streams = _normalize_fixture(
        _combine_streams(serial_out, serial_err), "console")
    for count in (2, 4):
        label = "MixedCapture N={}".format(count)
        rc, out, err, xml_text = _run_mixed_capture(
            binary,
            args + ["--parallel", str(count), "--parallel-mode", "processes"],
            outdir)
        _assert_rc(rc, serial_rc, label, out, err)
        common.assert_equal(
            _normalize_fixture(xml_text, "xml"),
            expected_xml, "{} xml output".format(label))
        common.assert_equal(
            _normalize_fixture(_combine_streams(out, err), "console"),
            expected_streams, "{} command streams".format(label))


def _case_listing_unaffected(binary, outdir):
    del outdir
    base = list(DETERMINISTIC_ARGS) + ["[fixture]"]
    for flag in ("--list-tests", "--list-tags", "--list-reporters"):
        args = [flag] + base
        rc_ref, out_ref, err_ref = common.run(binary, args, timeout=60)
        if rc_ref != 0:
            raise AssertionError(
                "{} reference exited {}\nstderr:\n{}".format(
                    flag, rc_ref, err_ref))
        rc_parallel, out_parallel, err_parallel = common.run(
            binary,
            args + ["--parallel", "4", "--parallel-mode", "processes"],
            timeout=60)
        if rc_parallel != 0:
            raise AssertionError(
                "{} with --parallel 4 exited {}\nstderr:\n{}".format(
                    flag, rc_parallel, err_parallel))
        common.assert_equal(
            common.normalize(
                _combine_streams(out_parallel, err_parallel), "console"),
            common.normalize(_combine_streams(out_ref, err_ref), "console"),
            "ListingUnaffected {}".format(flag))


def _selftest_exclusion_args():
    args = []
    for name, justification in EXCLUDED_SELFTEST_CASES:
        if not justification or not justification.strip():
            raise AssertionError(
                "EXCLUDED_SELFTEST_CASES entry {!r} needs a one-line "
                "justification".format(name))
        escaped = (name.replace("\\", "\\\\")
                       .replace('"', '\\"')
                       .replace(",", "\\,"))
        args.append('~"' + escaped + '"')
    return args


def _normalize_selftest_line(line):
    forward_root = _REPO_ROOT.replace("\\", "/")
    if forward_root in line:
        line = line.replace(forward_root + "/", "")
    backward_root = _REPO_ROOT.replace("/", "\\")
    if backward_root in line:
        line = line.replace(backward_root + "\\", "")

    match = _APPROVAL_LANG_FILENAME_RE.match(line)
    if match:
        filepath = match.group(0).replace("\\", "/").replace("../", "")
        line = line[:match.start()] + filepath + line[match.end():]

    line = _APPROVAL_FILELOC_RE.sub(
        r'\g<filename>:<line number>', line)
    line = _APPROVAL_LINE_NUMBER_RE.sub(" ", line)
    line = _APPROVAL_TAP_RE.sub(r"\g<1> {test-number} -", line)
    line = _APPROVAL_VERSION_RE.sub("<version>", line)
    line = _APPROVAL_NULL_RE.sub("0", line)
    line = _APPROVAL_EXE_RE.sub("<exe-name>", line)
    line = _APPROVAL_HEX_RE.sub("0x<hex digits>", line)
    line = _APPROVAL_JUNIT_DURATION_RE.sub(' time="{duration}"', line)
    line = _APPROVAL_DURATION_RE.sub(' duration="{duration}"', line)
    line = _APPROVAL_TIMESTAMP_RE.sub("{iso8601-timestamp}", line)
    line = _APPROVAL_SPECIAL_CASE_RE.sub(r"file:\g<1>", line)
    line = _APPROVAL_SINCE_EPOCH_RE.sub("{since-epoch-report}", line)
    return line


def _normalize_selftest_text(text):
    text = _normalize_newlines(text)
    lines = [_normalize_selftest_line(line).rstrip()
             for line in text.splitlines()]
    if not lines:
        return ""
    return "\n".join(lines) + "\n"


def _selftest_args():
    return (
        [SELFTEST_FILTER]
        + BASELINE_ARGS
        + _selftest_exclusion_args()
    )


def _case_selftest(binary, outdir, reporters):
    args = _selftest_args()
    serial_rc, serial_out, serial_err, serial_files = _run_reporters(
        binary, args, outdir, reporters, timeout=180)
    serial_xml = {
        reporter: _normalize_selftest_text(serial_files[reporter])
        for reporter in reporters
    }
    serial_streams = _normalize_selftest_text(
        _combine_streams(serial_out, serial_err))

    parallel_rc, parallel_out, parallel_err, parallel_files = (
        _run_reporters(
            binary,
            args + ["--parallel", "4", "--parallel-mode", "processes"],
            outdir, reporters, timeout=180))
    label = "SelfTest {}".format("+".join(reporters))
    _assert_rc(
        parallel_rc, serial_rc, label, parallel_out, parallel_err)
    for reporter in reporters:
        common.assert_equal(
            _normalize_selftest_text(parallel_files[reporter]),
            serial_xml[reporter],
            "{} {} output".format(label, reporter))
    common.assert_equal(
        _normalize_selftest_text(
            _combine_streams(parallel_out, parallel_err)),
        serial_streams,
        "{} command streams".format(label))


def main(argv):
    if len(argv) != 4:
        print(
            "Usage: {} <ParallelFixtures> <SelfTest> <outdir> <case>"
            .format(sys.argv[0]))
        return 1
    binary = os.path.abspath(argv[0])
    selftest = os.path.abspath(argv[1])
    outdir = os.path.abspath(argv[2])
    case_name = argv[3]

    if case_name == "Reporters":
        _case_reporters(binary, outdir)
    elif case_name == "EventDump":
        _case_event_dump(binary, outdir)
    elif case_name == "ParallelOneIsSerial":
        _case_parallel_one_is_serial(binary, outdir)
    elif case_name == "Repeated":
        _case_repeated(binary, outdir)
    elif case_name == "FilteredRandomOrder":
        _case_filtered_random_order(binary, outdir)
    elif case_name == "Orders":
        _case_orders(binary, outdir)
    elif case_name == "RandomGenerators":
        _case_random_generators(binary, outdir)
    elif case_name == "ShardUnion":
        _case_shard_union(binary, outdir)
    elif case_name == "OptionsMatrix":
        _case_options_matrix(binary, outdir)
    elif case_name == "StdoutCaptureXml":
        _case_stdout_capture_xml(binary, outdir)
    elif case_name == "StdoutRawConsole":
        _case_stdout_raw_console(binary, outdir)
    elif case_name == "MixedCapture":
        _case_mixed_capture(binary, outdir)
    elif case_name == "ListingUnaffected":
        _case_listing_unaffected(binary, outdir)
    elif case_name == "SelfTestConsole":
        _case_selftest(selftest, outdir, ["console"])
    elif case_name == "SelfTestXml":
        _case_selftest(selftest, outdir, ["xml"])
    elif case_name == "SelfTestJunit":
        _case_selftest(selftest, outdir, ["junit"])
    elif case_name == "SelfTestJson":
        _case_selftest(selftest, outdir, ["json"])
    elif case_name == "SelfTestMulti":
        _case_selftest(selftest, outdir, SELFTEST_REPORTERS)
    else:
        print("Unknown case: {}".format(case_name))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
