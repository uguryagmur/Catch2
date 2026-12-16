#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Loopback fidelity tests for the in-process record/replay harness.

Usage:
    testParallelLoopback.py <ParallelLoopbackHarness> <outdir> <case>

Cases: the nine reporters, multi, and EventDump.
"""

import os
import re
import sys
import tempfile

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

# The replay protocol does not carry the lazy expression itself (ReplayEngine
# reconstructs AssertionResultData with LazyExpression(false)), and no real
# reporter reads it.  Only the test EventDump listener prints its presence, so
# it is masked for the dump comparison.
_LAZY_EXPRESSION_RE = re.compile(r'\s+lazy_expression_present=[01]')

BASELINE_ARGS = [
    "--order", "lex",
    "--rng-seed", "1",
    "--colour-mode", "none",
    "-s",
    "-w", "NoAssertions",
]


def _temp_path(outdir, prefix):
    fd, path = tempfile.mkstemp(
        prefix=prefix, suffix=".txt", dir=outdir)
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


def _compare_run(binary, outdir, label, args, reporter_specs, expected_rc):
    direct_paths = []
    loopback_paths = []
    for index, (reporter, suffix) in enumerate(reporter_specs):
        name = suffix or reporter
        direct_paths.append(_temp_path(
            outdir, "loopback-direct-{}-{}".format(index, name)))
        loopback_paths.append(_temp_path(
            outdir, "loopback-loop-{}-{}".format(index, name)))

    direct_args = list(args)
    for (reporter, _), path in zip(reporter_specs, direct_paths):
        direct_args += ["-r", "{}::out={}".format(reporter, path)]
    loopback_args = list(["--loopback"]) + list(args)
    for (reporter, _), path in zip(reporter_specs, loopback_paths):
        loopback_args += ["-r", "{}::out={}".format(reporter, path)]

    try:
        rc_direct, out_direct, err_direct = common.run(
            binary, direct_args, timeout=180)
        rc_loopback, out_loopback, err_loopback = common.run(
            binary, loopback_args, timeout=180)

        if rc_direct != expected_rc:
            raise AssertionError(
                "{}: direct exited {}, expected {}\n"
                "stdout:\n{}\nstderr:\n{}".format(
                    label, rc_direct, expected_rc, out_direct, err_direct))
        if rc_loopback != expected_rc:
            raise AssertionError(
                "{}: loopback exited {}, expected {}\n"
                "stdout:\n{}\nstderr:\n{}".format(
                    label, rc_loopback, expected_rc, out_loopback,
                    err_loopback))

        for (reporter, suffix), direct_path, loopback_path in zip(
                reporter_specs, direct_paths, loopback_paths):
            output_label = suffix or reporter
            direct_raw = _read_file(direct_path)
            loopback_raw = _read_file(loopback_path)
            if not direct_raw.strip():
                raise AssertionError(
                    "{} {} direct output was empty".format(
                        label, output_label))
            if not loopback_raw.strip():
                raise AssertionError(
                    "{} {} loopback output was empty".format(
                        label, output_label))
            direct_text = common.normalize(direct_raw, reporter)
            loopback_text = common.normalize(loopback_raw, reporter)
            common.assert_equal(
                loopback_text, direct_text,
                "{} {} output".format(label, output_label))

        common.assert_equal(
            common.normalize(_combine_streams(out_loopback, err_loopback),
                             "console"),
            common.normalize(_combine_streams(out_direct, err_direct),
                             "console"),
            "{} command streams".format(label))
    finally:
        _remove_quietly(direct_paths)
        _remove_quietly(loopback_paths)


def _strip_lazy_expression(lines):
    return [_LAZY_EXPRESSION_RE.sub("", line) for line in lines]


def _check_event_dump(binary):
    args = ["[fixture]"] + BASELINE_ARGS
    direct_dump = _strip_lazy_expression(
        common.dump_events(binary, args, timeout=180, expected_rc=42))
    if not direct_dump:
        raise AssertionError("EventDump reference dump was empty")
    loopback_dump = _strip_lazy_expression(
        common.dump_events(
            binary, ["--loopback"] + args, timeout=180, expected_rc=42))
    common.assert_equal(loopback_dump, direct_dump, "EventDump")


def main(argv):
    if len(argv) != 3:
        print("Usage: {} <ParallelLoopbackHarness> <outdir> <case>".format(
            sys.argv[0]))
        return 1
    binary = os.path.abspath(argv[0])
    outdir = os.path.abspath(argv[1])
    case_name = argv[2]

    if case_name in REPORTERS:
        _compare_run(
            binary, outdir, case_name,
            ["[fixture]"] + BASELINE_ARGS,
            [(case_name, None)], expected_rc=42)
        if case_name == "xml":
            _compare_run(
                binary, outdir, "xml stdout",
                ["[.stdout]"] + BASELINE_ARGS,
                [("xml", None)], expected_rc=42)
    elif case_name == "multi":
        _compare_run(
            binary, outdir, "multi",
            ["[fixture]"] + BASELINE_ARGS,
            [("console", "console"), ("json", "json")], expected_rc=42)
    elif case_name == "EventDump":
        _check_event_dump(binary)
    else:
        print("Unknown case: {}".format(case_name))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
