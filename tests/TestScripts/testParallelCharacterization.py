#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Characterization tests for the serial Catch2 runner.

Usage:
    testParallelCharacterization.py <ParallelFixtures> <outdir> <case> [--approve]

Cases: ExitCodes, ListOrderEqualsExecutionOrder, Goldens, FatalSerial,
ExceptionEscapesSerial.
"""

import os
import re
import signal
import sys
import tempfile
import xml.etree.ElementTree as ET

import parallel_test_common as common

# (args, expected exit code, expected stderr substring(s))
# This table is intentionally self-contained so that other scripts can reuse it.
EXIT_CODE_CASES = [
    (["[passing]"], 0, None),
    (["[fixture]"], 42, None),
    (["no such test"], 2, None),
    (["no such test", "-w", "UnmatchedTestSpec"], 3, None),
    (["[skipping]"], 4, None),
    (["[aa,a]"], 5, None),
    (["[tag"], 2, None),
    (["-r", "nonexistent", "[passing]"], 1, "Unrecognized reporter"),
    (["-r", "throwing", "[passing]"], 6,
     ("Error when creating reporter", "throwing reporter ctor")),
    (["--shard-count", "2", "--shard-index", "3"], 1, None),
]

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

BASELINE_ARGS = [
    "--order", "lex",
    "--rng-seed", "1",
    "--colour-mode", "none",
    "-s",
    "-w", "NoAssertions",
]


def _combine_streams(stdout, stderr):
    if not stderr:
        return stdout
    if not stdout:
        return "--- stderr ---\n" + stderr
    return stdout + "\n--- stderr ---\n" + stderr


def _check_exit_codes(binary):
    for args, expected_code, stderr_substrings in EXIT_CODE_CASES:
        rc, stdout, stderr = common.run(binary, args, timeout=120)
        if rc != expected_code:
            raise AssertionError(
                "Command {} returned {}, expected {}.\nstdout:\n{}\nstderr:\n{}"
                .format(args, rc, expected_code, stdout, stderr))
        if stderr_substrings is None:
            continue
        if isinstance(stderr_substrings, str):
            stderr_substrings = (stderr_substrings,)
        for substring in stderr_substrings:
            if substring not in stderr:
                raise AssertionError(
                    "Command {} stderr did not contain {!r}.\nstderr:\n{}"
                    .format(args, substring, stderr))


def _list_order_equals_execution_order(binary):
    base_args = [
        "--order", "rand",
        "--rng-seed", "7",
        "[order-a],[order-b]",
    ]
    list_args = ["--list-tests", "-r", "xml"] + base_args
    rc, list_stdout, list_stderr = common.run(binary, list_args, timeout=60)
    if rc != 0:
        raise AssertionError(
            "Listing failed with exit code {}.\nstderr:\n{}"
            .format(rc, list_stderr))
    list_root = ET.fromstring(list_stdout)
    listed_names = [
        elem.text for elem in list_root.findall("./TestCase/Name")
    ]

    run_args = ["-r", "xml"] + base_args
    rc, run_stdout, run_stderr = common.run(binary, run_args, timeout=60)
    if rc != 0:
        raise AssertionError(
            "Run failed with exit code {}.\nstderr:\n{}"
            .format(rc, run_stderr))
    run_root = ET.fromstring(run_stdout)
    executed_names = [
        elem.attrib["name"] for elem in run_root.findall("./TestCase")
    ]

    if not listed_names:
        raise AssertionError("No tests were listed for [order-a],[order-b]")
    common.assert_equal(
        executed_names, listed_names, "List order equals execution order")


def _run_checked(binary, args, expected_rc, label, timeout=180):
    rc, stdout, stderr = common.run(binary, args, timeout=timeout)
    if rc != expected_rc:
        raise AssertionError(
            "{}: command {} exited {}, expected {}\n"
            "stdout:\n{}\nstderr:\n{}".format(
                label, args, rc, expected_rc, stdout, stderr))
    return stdout, stderr


def _collect_golden_outputs(binary, outdir):
    outputs = {}

    base = ["[fixture]"] + BASELINE_ARGS
    for reporter in REPORTERS:
        stdout, stderr = _run_checked(
            binary, base + ["-r", reporter], 42,
            "Golden {}".format(reporter))
        outputs[reporter] = common.normalize(
            _combine_streams(stdout, stderr), reporter)

    # Multi reporter: console to stdout, json captured into a file.
    fd, json_path = tempfile.mkstemp(
        prefix="multi-golden-", suffix=".json", dir=outdir)
    os.close(fd)
    os.remove(json_path)
    stdout, stderr = _run_checked(
        binary,
        base + ["-r", "console", "-r", "json::out=" + json_path],
        42, "Golden multi")
    json_text = ""
    if os.path.exists(json_path):
        with open(json_path, "r", encoding="utf-8", errors="replace") as handle:
            json_text = handle.read()
        os.remove(json_path)
    multi_text = (
        "===== console =====\n"
        + common.normalize(stdout, "console")
        + "\n===== json =====\n"
        + common.normalize(json_text, "json")
    )
    if stderr:
        multi_text += (
            "\n===== stderr =====\n" + common.normalize(stderr, "console"))
    outputs["multi"] = multi_text

    # console.abort golden (-x 1)
    stdout, stderr = _run_checked(
        binary, base + ["-r", "console", "-x", "1"], 42,
        "Golden console.abort")
    outputs["console.abort"] = common.normalize(
        _combine_streams(stdout, stderr), "console")

    # Raw/captured stdout tests
    stdout_base = ["[.stdout]"] + BASELINE_ARGS
    for reporter, name in (("console", "console.stdout"),
                           ("xml", "xml.stdout")):
        stdout, stderr = _run_checked(
            binary, stdout_base + ["-r", reporter], 42,
            "Golden {}".format(name))
        outputs[name] = common.normalize(
            _combine_streams(stdout, stderr), reporter)

    # Listing goldens
    listing_base = [
        "--colour-mode", "none", "--order", "lex", "--rng-seed", "1",
        "[fixture]",
    ]
    stdout, stderr = _run_checked(
        binary, ["--list-tests"] + listing_base, 0,
        "Golden list-tests", timeout=60)
    outputs["list-tests"] = common.normalize(
        _combine_streams(stdout, stderr), "console")
    stdout, stderr = _run_checked(
        binary, ["--list-tags"] + listing_base, 0,
        "Golden list-tags", timeout=60)
    outputs["list-tags"] = common.normalize(
        _combine_streams(stdout, stderr), "console")

    return outputs


def _check_goldens(binary, outdir, approve):
    outputs = _collect_golden_outputs(binary, outdir)
    script_dir = os.path.dirname(os.path.abspath(__file__))
    baselines_dir = os.path.normpath(
        os.path.join(script_dir, "..", "ParallelTests", "Baselines"))
    if approve:
        os.makedirs(baselines_dir, exist_ok=True)

    for name in sorted(outputs):
        if not outputs[name]:
            raise AssertionError(
                "Golden {} output was empty".format(name))
        baseline_path = os.path.join(
            baselines_dir, name + ".approved.txt")
        if approve:
            with open(baseline_path, "w", encoding="utf-8", newline="\n") as handle:
                handle.write(outputs[name])
            print("Approved golden: {}".format(name))
            continue
        if not os.path.exists(baseline_path):
            raise AssertionError(
                "Missing golden file {} (run with --approve to create it)"
                .format(baseline_path))
        with open(baseline_path, "r", encoding="utf-8", newline="") as handle:
            expected = handle.read().replace("\r\n", "\n").replace("\r", "\n")
        common.assert_equal(outputs[name], expected, "Golden " + name)


def _asan_took_over(rc, combined):
    # If a sanitizer runtime still intercepts the signal, it exits with its
    # own status (1 for ASan, 66 for TSan) and emits a sanitizer report.
    return rc in (1, 66) and "Sanitizer" in combined


def _fatal_serial(binary):
    expected_code = -int(signal.SIGSEGV)
    crash_env = common.crash_signal_env()
    junit_args = [
        "crash: raise SIGSEGV in section", "-r", "junit",
    ]
    rc, stdout, stderr = common.run(
        binary, junit_args, env=crash_env, timeout=60)
    combined = stdout + stderr
    if _asan_took_over(rc, combined):
        print("FatalSerial skipped: ASan/UBSan handles SIGSEGV itself")
        return
    if rc != expected_code:
        raise AssertionError(
            "JUnit crash run returned {}, expected {}\n{}"
            .format(rc, expected_code, combined))
    for expected_fragment in ("</testsuites>", "SIGSEGV", "crash section"):
        if expected_fragment not in combined:
            raise AssertionError(
                "JUnit crash output did not contain {!r}\n{}"
                .format(expected_fragment, combined))

    console_args = [
        "crash: raise SIGSEGV in section", "-r", "console",
    ]
    rc, stdout, stderr = common.run(
        binary, console_args, env=crash_env, timeout=60)
    combined = stdout + stderr
    if _asan_took_over(rc, combined):
        print("FatalSerial skipped: ASan/UBSan handles SIGSEGV itself")
        return
    if rc != expected_code:
        raise AssertionError(
            "Console crash run returned {}, expected {}\n{}"
            .format(rc, expected_code, combined))
    if "SIGSEGV - Segmentation violation signal" not in combined:
        raise AssertionError(
            "Console crash output did not contain the SIGSEGV message\n{}"
            .format(combined))


def _exception_escapes_serial(binary):
    args = ["exception: persistent fixture ctor throws"]
    rc, stdout, stderr = common.run(binary, args, timeout=60)
    if rc != 1:
        raise AssertionError(
            "Throwing persistent fixture returned {}, expected 1\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))
    if "fixture boom" not in stderr:
        raise AssertionError(
            "stderr did not contain 'fixture boom'\nstderr:\n{}"
            .format(stderr))


def main(argv):
    approve = "--approve" in argv
    positional = [arg for arg in argv if arg != "--approve"]
    if len(positional) != 3:
        print("Usage: {} <ParallelFixtures> <outdir> <case> [--approve]"
              .format(sys.argv[0]))
        return 1
    binary = os.path.abspath(positional[0])
    outdir = os.path.abspath(positional[1])
    case_name = positional[2]

    if case_name == "ExitCodes":
        _check_exit_codes(binary)
    elif case_name == "ListOrderEqualsExecutionOrder":
        _list_order_equals_execution_order(binary)
    elif case_name == "Goldens":
        _check_goldens(binary, outdir, approve)
    elif case_name == "FatalSerial":
        _fatal_serial(binary)
    elif case_name == "ExceptionEscapesSerial":
        _exception_escapes_serial(binary)
    else:
        print("Unknown case: {}".format(case_name))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
