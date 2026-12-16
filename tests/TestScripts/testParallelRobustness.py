#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Robustness tests for session-level `--parallel` process workers.

Usage:
    testParallelRobustness.py <ParallelFixtures> <ParallelManyTests> <outdir> <case>

Cases: CrashRealRecord, CrashSynthetic, CrashSeries, Timeout,
TimeoutKillsGrandchild, HugeOutput, OutputLimitRaw, OutputLimitCaptured,
CrashForkHoldsChannel, InterruptIgnored, ManyTests, Speedup,
InterruptKillsWorkers, InterruptSignals, SecondInterrupt, SigpipeOutput,
OrphanDetection, BenchmarkZeroVariance, EnvHygiene, NoShellMetacharPath,
ExceptionEscapes.
"""

import collections
import json
import os
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

import parallel_test_common as common

DETERMINISTIC_ARGS = [
    "--order", "lex",
    "--rng-seed", "1",
    "--colour-mode", "none",
]

SUMMARY_RE = re.compile(
    r'test cases:\s*(\d+)\s*\|\s*(\d+)\s+passed'
    r'(?:\s*\|\s*(\d+)\s+failed)?')

_BENCHMARK_RESULTS_ATTR_RE = re.compile(
    r'\b(iterations|clockResolution|estimatedDuration)="[^"]*"')
_BENCHMARK_ESTIMATE_ATTR_RE = re.compile(
    r'\b(value|lowerBound|upperBound)="[^"]*"')
_BENCHMARK_OUTLIER_ATTR_RE = re.compile(
    r'\b(variance|lowMild|lowSevere|highMild|highSevere)="[^"]*"')


def _combine_streams(stdout, stderr):
    if not stderr:
        return stdout
    if not stdout:
        return "--- stderr ---\n" + stderr
    return stdout + "\n--- stderr ---\n" + stderr


def _env(pid_dir, extra=None):
    result = {"CATCH_PARALLEL_FIXTURE_PIDDIR": pid_dir}
    if extra:
        result.update(extra)
    return result


def _read_file(path):
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        return handle.read()


def _parallel_args(base, workers=2):
    return ([base[0], "--parallel", str(workers),
             "--parallel-mode", "processes"] + list(base[1:]))


def _fixture_names(binary, selector):
    rc, stdout, stderr = common.run(
        binary, ["--list-tests", "-r", "xml", selector], timeout=60)
    if rc != 0:
        raise AssertionError(
            "Listing {!r} failed with exit code {}\nstderr:\n{}".format(
                selector, rc, stderr))
    root = ET.fromstring(stdout)
    return [element.text or ""
            for element in root.findall("./TestCase/Name")]


def _run_xml_names(root):
    return [element.attrib.get("name", "")
            for element in root.findall("./TestCase")]


def _assert_contains_all(text, names, label):
    missing = sorted(set(name for name in names if name not in text))
    if missing:
        raise AssertionError(
            "{} is missing test names: {}".format(label, missing))


def _assert_counter_equal(actual, expected, label):
    actual_counter = collections.Counter(actual)
    expected_counter = collections.Counter(expected)
    if actual_counter != expected_counter:
        missing = sorted((expected_counter - actual_counter).elements())
        extra = sorted((actual_counter - expected_counter).elements())
        raise AssertionError(
            "{} differs.\nMissing: {}\nExtra: {}".format(
                label, missing, extra))


def _assert_summary_counts(text, total, passed, failed, label):
    match = SUMMARY_RE.search(text)
    if match is None:
        raise AssertionError(
            "{} did not contain a test summary\n{}".format(label, text[-500:]))
    actual_total = int(match.group(1))
    actual_passed = int(match.group(2))
    actual_failed = int(match.group(3) or 0)
    if (actual_total, actual_passed, actual_failed) != (total, passed, failed):
        raise AssertionError(
            "{} summary was total={} passed={} failed={}, expected "
            "total={} passed={} failed={}".format(
                label,
                actual_total,
                actual_passed,
                actual_failed,
                total,
                passed,
                failed))


def _assert_text_equal(actual, expected, label):
    if actual == expected:
        return
    limit = min(len(actual), len(expected))
    mismatch = next(
        (index for index in range(limit) if actual[index] != expected[index]),
        limit)
    start = max(0, mismatch - 40)
    end_actual = min(len(actual), mismatch + 40)
    end_expected = min(len(expected), mismatch + 40)
    raise AssertionError(
        "{} differs (actual {} chars, expected {} chars, first mismatch at "
        "{})\nactual: {!r}\nexpected: {!r}".format(
            label,
            len(actual),
            len(expected),
            mismatch,
            actual[start:end_actual],
            expected[start:end_expected]))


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


def _normalize_benchmark_xml(text):
    return _mask_benchmark_xml(common.normalize(text, "xml"))


def _assert_no_pids_alive(pid_dir, timeout_seconds=15.0):
    deadline = time.monotonic() + timeout_seconds
    while True:
        alive = common.pids_alive(pid_dir)
        if not alive:
            return
        if time.monotonic() >= deadline:
            raise AssertionError(
                "Pids still alive {} s after the run in {}: {}".format(
                    timeout_seconds, pid_dir, alive))
        time.sleep(0.1)


def _kill_process_group(proc):
    try:
        if os.name == "posix":
            os.killpg(proc.pid, signal.SIGKILL)
        else:
            proc.kill()
    except (ProcessLookupError, PermissionError):
        pass


def _run_in_dir(binary, args, cwd, timeout):
    cmd = [str(binary)] + [str(arg) for arg in args]
    proc = subprocess.Popen(
        cmd,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        start_new_session=(os.name == "posix"),
    )
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        _kill_process_group(proc)
        proc.communicate()
        raise
    return proc.returncode, out, err


def _case_crash_real_record(binary, many_binary, case_dir, pid_dir):
    del many_binary, pid_dir
    fixture_names = _fixture_names(binary, "[fixture]")
    if not fixture_names:
        raise AssertionError("No [fixture] tests were listed")
    # Console and JUnit reporters do not emit a record for a test case with no
    # assertions, so it is checked through the console summary total instead.
    reported_fixture_names = [name for name in fixture_names
                              if name != "no assertions"]

    crash_cases = [
        ("crash: raise SIGSEGV in section",
         "SIGSEGV - Segmentation violation signal", "crash section"),
        ("crash: std::abort",
         "SIGABRT - Abort (abnormal termination) signal", None),
    ]
    for index, (crash_name, signal_message, section_fragment) in enumerate(
            crash_cases):
        selector = "[fixture]," + crash_name
        base = [selector, "--parallel", "2", "--parallel-mode", "processes"] \
            + DETERMINISTIC_ARGS

        rc, out, err = common.run(
            binary, base + ["-s"], timeout=180,
            env=common.crash_signal_env())
        combined = _combine_streams(out, err)
        if rc != 42:
            raise AssertionError(
                "Console crash run for {!r} exited {}, expected 42\n{}"
                .format(crash_name, rc, combined))
        if signal_message not in combined:
            raise AssertionError(
                "Console output for {!r} did not contain {!r}\n{}".format(
                    crash_name, signal_message, combined))
        if section_fragment is not None and section_fragment not in combined:
            raise AssertionError(
                "Console output for {!r} did not contain {!r}\n{}".format(
                    crash_name, section_fragment, combined))
        _assert_contains_all(
            combined, reported_fixture_names, "Console crash output")
        summary_match = SUMMARY_RE.search(combined)
        if summary_match is None:
            raise AssertionError(
                "Console crash output did not contain a summary\n{}".format(
                    combined))
        if int(summary_match.group(1)) != len(fixture_names) + 1:
            raise AssertionError(
                "Console crash output reported {} test cases, expected {}"
                .format(int(summary_match.group(1)), len(fixture_names) + 1))

        junit_path = os.path.join(
            case_dir, "crash-real-record-{}.xml".format(index))
        rc, out, err = common.run(
            binary,
            base + ["-r", "junit::out=" + junit_path],
            timeout=180,
            env=common.crash_signal_env())
        if rc != 42:
            raise AssertionError(
                "JUnit crash run for {!r} exited {}, expected 42\n{}"
                .format(crash_name, rc, _combine_streams(out, err)))
        junit_text = _read_file(junit_path)
        if signal_message not in junit_text:
            raise AssertionError(
                "JUnit output for {!r} did not contain {!r}\n{}".format(
                    crash_name, signal_message, junit_text))
        if section_fragment is not None and section_fragment not in junit_text:
            raise AssertionError(
                "JUnit output for {!r} did not contain {!r}\n{}".format(
                    crash_name, section_fragment, junit_text))
        root = ET.fromstring(junit_text)
        junit_names = {
            element.attrib.get("name", "")
            for element in root.iter("testcase")
        }
        missing = sorted(set(reported_fixture_names) - junit_names)
        if missing:
            raise AssertionError(
                "JUnit output for {!r} is missing fixture tests: {}".format(
                    crash_name, missing))


def _case_crash_synthetic(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir, pid_dir
    selector = "[passing],crash: _Exit(3),crash: SIGKILL self"
    base = [selector, "--parallel", "2", "--parallel-mode", "processes"] \
        + DETERMINISTIC_ARGS

    rc, out, err = common.run(binary, base + ["-r", "console"], timeout=180)
    if rc != 42:
        raise AssertionError(
            "Console synthetic crash run exited {}, expected 42\nstderr:\n{}"
            .format(rc, err))
    for fragment in ("exited with code 3", "killed by signal 9"):
        if fragment not in out:
            raise AssertionError(
                "Console output did not contain {!r}\n{}".format(
                    fragment, out))

    rc, out, err = common.run(binary, base + ["-r", "xml"], timeout=180)
    if rc != 42:
        raise AssertionError(
            "XML synthetic crash run exited {}, expected 42\nstderr:\n{}"
            .format(rc, err))
    for fragment in ("exited with code 3", "killed by signal 9"):
        if fragment not in out:
            raise AssertionError(
                "XML output did not contain {!r}\n{}".format(fragment, out))
    ET.fromstring(out)

    rc, out, err = common.run(binary, base + ["-r", "json"], timeout=180)
    if rc != 42:
        raise AssertionError(
            "JSON synthetic crash run exited {}, expected 42\nstderr:\n{}"
            .format(rc, err))
    json.loads(out)


def _case_crash_series(binary, many_binary, case_dir, pid_dir):
    del many_binary, pid_dir
    selector = (
        "[passing],crash: raise SIGSEGV in section,crash: std::abort,"
        "crash: _Exit(3),crash: SIGKILL self,crash: std::terminate")
    expected = _fixture_names(binary, selector)
    crash_names = [
        "crash: raise SIGSEGV in section",
        "crash: std::abort",
        "crash: _Exit(3)",
        "crash: SIGKILL self",
        "crash: std::terminate",
    ]
    for crash_name in crash_names:
        if crash_name not in expected:
            raise AssertionError(
                "Crash test {!r} was not listed".format(crash_name))

    xml_path = os.path.join(case_dir, "crash-series.xml")
    args = [selector, "--parallel", "2", "--parallel-mode", "processes"] \
        + DETERMINISTIC_ARGS + ["-r", "xml::out=" + xml_path]
    rc, out, err = common.run(
        binary, args, timeout=180, env=common.crash_signal_env())
    if rc != 42:
        raise AssertionError(
            "Crash series run exited {}, expected 42\nstdout:\n{}\n"
            "stderr:\n{}".format(rc, out, err))
    if "Catch2 --parallel:" in err:
        raise AssertionError(
            "Crash series reported a fatal parallel error:\n{}".format(err))
    xml_text = _read_file(xml_path)
    root = ET.fromstring(xml_text)
    _assert_counter_equal(
        _run_xml_names(root), expected, "CrashSeries reported test cases")


def _case_timeout(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir, pid_dir
    selector = "[passing],hang: sleep 60s"
    passing_names = _fixture_names(binary, "[passing]")
    args = [selector, "--parallel", "2", "--parallel-mode", "processes",
            "--parallel-timeout", "2"] + DETERMINISTIC_ARGS + ["-s"]
    start = time.monotonic()
    rc, out, err = common.run(binary, args, timeout=30)
    elapsed = time.monotonic() - start
    combined = _combine_streams(out, err)
    if rc != 42:
        raise AssertionError(
            "Timeout run exited {}, expected 42\n{}".format(rc, combined))
    if elapsed >= 15:
        raise AssertionError(
            "Timeout run took {:.1f} s, expected < 15 s".format(elapsed))
    if "timed out after 2 s" not in combined:
        raise AssertionError(
            "Timeout output did not contain 'timed out after 2 s'\n{}".format(
                combined))
    if "hang: sleep 60s" not in combined:
        raise AssertionError(
            "Timeout output did not report the timed out test\n{}".format(
                combined))
    _assert_contains_all(combined, passing_names, "Timeout output")


def _case_timeout_kills_grandchild(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir
    args = [
        "hang: with grandchild",
        "--parallel", "2",
        "--parallel-mode", "processes",
        "--parallel-timeout", "2",
    ] + DETERMINISTIC_ARGS
    start = time.monotonic()
    rc, out, err = common.run(
        binary, args, env=_env(pid_dir), timeout=30)
    elapsed = time.monotonic() - start
    combined = _combine_streams(out, err)
    if rc != 42:
        raise AssertionError(
            "Grandchild timeout run exited {}, expected 42\n{}".format(
                rc, combined))
    if elapsed >= 15:
        raise AssertionError(
            "Grandchild timeout run took {:.1f} s, expected < 15 s".format(
                elapsed))
    if "timed out after 2 s" not in combined:
        raise AssertionError(
            "Grandchild timeout output did not contain "
            "'timed out after 2 s'\n{}".format(combined))
    grandchild_files = [
        name for name in os.listdir(pid_dir)
        if name.startswith("grandchild-")
    ]
    if not grandchild_files:
        raise AssertionError(
            "The grandchild fixture did not record its pid in {}".format(
                pid_dir))
    _assert_no_pids_alive(pid_dir, timeout_seconds=15.0)


def _case_huge_output(binary, many_binary, case_dir, pid_dir):
    del many_binary, pid_dir

    # Captured stdout (20 MiB) through the XML reporter.
    serial_xml = os.path.join(case_dir, "huge-captured-serial.xml")
    parallel_xml = os.path.join(case_dir, "huge-captured-parallel.xml")
    captured_base = ["[.huge][captured]"] + DETERMINISTIC_ARGS
    rc_serial, _, err_serial = common.run(
        binary, captured_base + ["-r", "xml::out=" + serial_xml], timeout=180)
    rc_parallel, _, err_parallel = common.run(
        binary,
        _parallel_args(captured_base)
        + ["-r", "xml::out=" + parallel_xml],
        timeout=180)
    if rc_serial != 0 or rc_parallel != 0:
        raise AssertionError(
            "Huge captured run exited serial={} parallel={}\n"
            "serial stderr:\n{}\nparallel stderr:\n{}".format(
                rc_serial, rc_parallel, err_serial, err_parallel))
    _assert_text_equal(
        _read_file(parallel_xml),
        _read_file(serial_xml),
        "HugeOutput captured xml output")

    # Raw stdout (4 MiB) with the reporter redirected to a file.
    serial_console = os.path.join(case_dir, "huge-raw-serial.txt")
    parallel_console = os.path.join(case_dir, "huge-raw-parallel.txt")
    raw_base = ["[.huge][raw]"] + DETERMINISTIC_ARGS
    rc_serial, out_serial, err_serial = common.run(
        binary,
        raw_base + ["-r", "console::out=" + serial_console],
        timeout=120)
    rc_parallel, out_parallel, err_parallel = common.run(
        binary,
        _parallel_args(raw_base)
        + ["-r", "console::out=" + parallel_console],
        timeout=120)
    if rc_serial != 0 or rc_parallel != 0:
        raise AssertionError(
            "Huge raw run exited serial={} parallel={}\n"
            "serial stderr:\n{}\nparallel stderr:\n{}".format(
                rc_serial, rc_parallel, err_serial, err_parallel))
    _assert_text_equal(
        out_parallel, out_serial, "HugeOutput raw stdout stream")
    _assert_text_equal(
        _read_file(parallel_console),
        _read_file(serial_console),
        "HugeOutput raw console reporter output")

    # Large assertion expansion (two 3 MiB strings).
    message_base = ["[.huge][message]"] + DETERMINISTIC_ARGS
    rc_serial, out_serial, err_serial = common.run(
        binary, message_base, timeout=120)
    rc_parallel, out_parallel, err_parallel = common.run(
        binary, _parallel_args(message_base), timeout=120)
    if rc_serial != 42 or rc_parallel != 42:
        raise AssertionError(
            "Huge message run exited serial={} parallel={}, expected 42\n"
            "serial stderr:\n{}\nparallel stderr:\n{}".format(
                rc_serial, rc_parallel, err_serial, err_parallel))
    _assert_text_equal(
        _combine_streams(out_parallel, err_parallel),
        _combine_streams(out_serial, err_serial),
        "HugeOutput message expansion")


def _case_output_limit_raw(binary, many_binary, case_dir, pid_dir):
    del many_binary, pid_dir
    report_path = os.path.join(case_dir, "output-limit-raw.txt")
    selector = "[passing],[.huge][limit]"
    expected_total = len(_fixture_names(binary, "[passing]")) + 1
    args = [selector, "--parallel", "2", "--parallel-mode", "processes"] \
        + DETERMINISTIC_ARGS + ["-r", "console::out=" + report_path]
    start = time.monotonic()
    rc, out, err = common.run(binary, args, timeout=120)
    elapsed = time.monotonic() - start
    del out
    if rc != 42:
        raise AssertionError(
            "OutputLimitRaw exited {}, expected 42\nstderr:\n{}".format(
                rc, err))
    if elapsed >= 60:
        raise AssertionError(
            "OutputLimitRaw took {:.1f} s, expected < 60 s".format(elapsed))
    report = _read_file(report_path)
    if "per-test limit of 256 MiB" not in report:
        raise AssertionError(
            "OutputLimitRaw did not report the per-test limit failure\n{}"
            .format(report))
    if "sent invalid data" in report:
        raise AssertionError(
            "OutputLimitRaw was misclassified as invalid data\n{}".format(
                report))
    if "failure messages" not in report or "warning message" not in report:
        raise AssertionError(
            "OutputLimitRaw did not report the other selected tests\n{}"
            .format(report))
    _assert_summary_counts(
        report,
        expected_total,
        expected_total - 1,
        1,
        "OutputLimitRaw")


def _case_output_limit_captured(binary, many_binary, case_dir, pid_dir):
    del many_binary, pid_dir
    report_path = os.path.join(case_dir, "output-limit-captured.xml")
    selector = "[passing],[.huge][limit]"
    expected_names = _fixture_names(binary, "[passing]") + ["huge: limit"]
    args = [selector, "--parallel", "2", "--parallel-mode", "processes"] \
        + DETERMINISTIC_ARGS + ["-r", "xml::out=" + report_path]
    start = time.monotonic()
    rc, out, err = common.run(binary, args, timeout=120)
    elapsed = time.monotonic() - start
    del out
    if rc != 42:
        raise AssertionError(
            "OutputLimitCaptured exited {}, expected 42\nstderr:\n{}".format(
                rc, err))
    if elapsed >= 60:
        raise AssertionError(
            "OutputLimitCaptured took {:.1f} s, expected < 60 s".format(
                elapsed))
    report = _read_file(report_path)
    if "per-test limit of 256 MiB" not in report:
        raise AssertionError(
            "OutputLimitCaptured did not report the per-test limit failure\n{}"
            .format(report))
    if "sent invalid data" in report:
        raise AssertionError(
            "OutputLimitCaptured was misclassified as invalid data\n{}"
            .format(report))
    root = ET.fromstring(report)
    _assert_counter_equal(
        _run_xml_names(root),
        expected_names,
        "OutputLimitCaptured reported test cases")


def _case_crash_fork_holds_channel(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir
    passing_names = _fixture_names(binary, "[passing]")
    args = [
        "[passing],crash: forked child holds channel",
        "--parallel", "2",
        "--parallel-mode", "processes",
    ] + DETERMINISTIC_ARGS + ["-s"]
    start = time.monotonic()
    rc, out, err = common.run(
        binary, args, env=_env(pid_dir), timeout=30)
    elapsed = time.monotonic() - start
    combined = _combine_streams(out, err)
    if rc != 42:
        raise AssertionError(
            "CrashForkHoldsChannel exited {}, expected 42\n{}".format(
                rc, combined))
    if elapsed >= 15:
        raise AssertionError(
            "CrashForkHoldsChannel took {:.1f} s, expected < 15 s".format(
                elapsed))
    if "exited with code 4" not in combined:
        raise AssertionError(
            "CrashForkHoldsChannel output did not contain "
            "'exited with code 4'\n{}".format(combined))
    fork_files = [
        name for name in os.listdir(pid_dir)
        if name.startswith("forkchild-")
    ]
    if not fork_files:
        raise AssertionError(
            "The forked child fixture did not record its pid in {}".format(
                pid_dir))
    _assert_contains_all(combined, passing_names, "CrashForkHoldsChannel")
    _assert_no_pids_alive(pid_dir, timeout_seconds=15.0)


def _case_interrupt_ignored(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir
    selector = "[passing],ready: write marker and sleep"
    serial_args = [selector] + DETERMINISTIC_ARGS
    rc_serial, out_serial, err_serial = common.run(
        binary, serial_args,
        env={"CATCH_PARALLEL_FIXTURE_PIDDIR": ""}, timeout=60)
    if rc_serial != 0:
        raise AssertionError(
            "InterruptIgnored serial reference exited {}, expected 0\n"
            "stderr:\n{}".format(rc_serial, err_serial))

    args = [
        selector, "--parallel", "2", "--parallel-mode", "processes"
    ] + DETERMINISTIC_ARGS
    run_env = os.environ.copy()
    run_env["CATCH_PARALLEL_FIXTURE_PIDDIR"] = pid_dir

    def ignore_sigint():
        signal.signal(signal.SIGINT, signal.SIG_IGN)

    proc = subprocess.Popen(
        [str(binary)] + args,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=run_env,
        preexec_fn=ignore_sigint,
        start_new_session=(os.name == "posix"),
    )
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline:
        if any(name.startswith("ready-") for name in os.listdir(pid_dir)):
            break
        if proc.poll() is not None:
            out, err = proc.communicate()
            raise AssertionError(
                "InterruptIgnored process exited before recording readiness "
                "(return code {})\nstdout:\n{}\nstderr:\n{}".format(
                    proc.returncode, out, err))
        time.sleep(0.05)
    else:
        _kill_process_group(proc)
        out, err = proc.communicate()
        raise AssertionError(
            "InterruptIgnored did not observe the readiness marker within "
            "15 s\nstdout:\n{}\nstderr:\n{}".format(out, err))
    if proc.poll() is not None:
        out, err = proc.communicate()
        raise AssertionError(
            "InterruptIgnored process exited before SIGINT could be sent "
            "(return code {})\nstdout:\n{}\nstderr:\n{}".format(
                proc.returncode, out, err))
    try:
        os.kill(proc.pid, signal.SIGINT)
    except ProcessLookupError:
        out, err = proc.communicate()
        raise AssertionError(
            "InterruptIgnored process disappeared before SIGINT could be "
            "sent\nstdout:\n{}\nstderr:\n{}".format(out, err))
    try:
        out, err = proc.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        _kill_process_group(proc)
        proc.communicate()
        raise AssertionError(
            "InterruptIgnored process did not finish within 15 s")
    if proc.returncode != 0:
        raise AssertionError(
            "InterruptIgnored exited {}, expected 0\nstdout:\n{}\n"
            "stderr:\n{}".format(proc.returncode, out, err))
    serial_norm = common.normalize(
        _combine_streams(out_serial, err_serial), "console")
    parallel_norm = common.normalize(
        _combine_streams(out, err), "console")
    missing_lines = [
        line for line in serial_norm.splitlines()
        if line and line not in parallel_norm
    ]
    if missing_lines:
        raise AssertionError(
            "InterruptIgnored output is missing lines from the serial "
            "reference: {}\nserial:\n{}\nparallel:\n{}".format(
                missing_lines, serial_norm, parallel_norm))


def _case_many_tests(binary, many_binary, case_dir, pid_dir):
    del binary, case_dir, pid_dir
    base_args = DETERMINISTIC_ARGS + ["-r", "compact"]
    rc_serial, out_serial, err_serial = common.run(
        many_binary, base_args, timeout=120)
    if rc_serial != 42:
        raise AssertionError(
            "ManyTests serial run exited {}, expected 42\nstderr:\n{}"
            .format(rc_serial, err_serial))
    start_parallel = time.monotonic()
    rc_parallel, out_parallel, err_parallel = common.run(
        many_binary,
        ["--parallel", "8", "--parallel-mode", "processes"] + base_args,
        timeout=120)
    elapsed = time.monotonic() - start_parallel
    if rc_parallel != 42:
        raise AssertionError(
            "ManyTests parallel run exited {}, expected 42\nstderr:\n{}"
            .format(rc_parallel, err_parallel))
    if elapsed >= 60:
        raise AssertionError(
            "ManyTests parallel run took {:.1f} s, expected < 60 s".format(
                elapsed))
    serial_text = common.normalize(
        _combine_streams(out_serial, err_serial), "compact")
    parallel_text = common.normalize(
        _combine_streams(out_parallel, err_parallel), "compact")
    common.assert_equal(parallel_text, serial_text, "ManyTests compact output")
    _assert_summary_counts(parallel_text, 2001, 2000, 1, "ManyTests")


def _case_speedup(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir, pid_dir
    base = ["[.slow]"] + DETERMINISTIC_ARGS
    start = time.monotonic()
    rc_serial, out_serial, err_serial = common.run(
        binary, base, timeout=60)
    elapsed_serial = time.monotonic() - start
    if rc_serial != 0:
        raise AssertionError(
            "Speedup serial run exited {}, expected 0\nstderr:\n{}"
            .format(rc_serial, err_serial))
    start = time.monotonic()
    rc_parallel, out_parallel, err_parallel = common.run(
        binary, _parallel_args(base, 8), timeout=60)
    elapsed_parallel = time.monotonic() - start
    if rc_parallel != 0:
        raise AssertionError(
            "Speedup parallel run exited {}, expected 0\nstderr:\n{}"
            .format(rc_parallel, err_parallel))
    if elapsed_parallel >= 0.6 * elapsed_serial:
        raise AssertionError(
            "Speedup parallel run took {:.2f} s, expected < 0.6 * serial "
            "({:.2f} s = {:.2f} s)".format(
                elapsed_parallel, elapsed_serial, 0.6 * elapsed_serial))
    common.assert_equal(
        common.normalize(
            _combine_streams(out_parallel, err_parallel), "console"),
        common.normalize(
            _combine_streams(out_serial, err_serial), "console"),
        "Speedup output")


def _case_interrupt_kills_workers(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir
    selector = "pidfile: write pid and sleep,slow 01,slow 02,slow 03,slow 04"
    args = [selector, "--parallel", "3", "--parallel-mode", "processes"] \
        + DETERMINISTIC_ARGS
    proc = subprocess.Popen(
        [str(binary)] + args,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=_env(pid_dir),
        start_new_session=(os.name == "posix"),
    )
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline:
        if any(name.startswith("worker-") for name in os.listdir(pid_dir)):
            break
        if proc.poll() is not None:
            break
        time.sleep(0.05)
    else:
        _kill_process_group(proc)
        out, err = proc.communicate()
        raise AssertionError(
            "InterruptKillsWorkers did not observe a worker pidfile within "
            "15 s\nstdout:\n{}\nstderr:\n{}".format(out, err))
    if proc.poll() is not None:
        out, err = proc.communicate()
        raise AssertionError(
            "InterruptKillsWorkers process exited before SIGINT could be sent "
            "(return code {})\nstdout:\n{}\nstderr:\n{}".format(
                proc.returncode, out, err))
    if not any(name.startswith("worker-") for name in os.listdir(pid_dir)):
        _kill_process_group(proc)
        out, err = proc.communicate()
        raise AssertionError(
            "InterruptKillsWorkers process exited before recording a worker "
            "pid\nstdout:\n{}\nstderr:\n{}".format(out, err))

    signal_time = time.monotonic()
    os.kill(proc.pid, signal.SIGINT)
    try:
        out, err = proc.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        _kill_process_group(proc)
        proc.communicate()
        raise AssertionError(
            "InterruptKillsWorkers parent did not exit within 15 s after "
            "SIGINT")
    elapsed = time.monotonic() - signal_time
    if proc.returncode != -int(signal.SIGINT):
        raise AssertionError(
            "InterruptKillsWorkers parent returncode was {}, expected {}\n"
            "stdout:\n{}\nstderr:\n{}".format(
                proc.returncode, -int(signal.SIGINT), out, err))
    if elapsed >= 15.0:
        raise AssertionError(
            "InterruptKillsWorkers parent took {:.1f} s to exit after SIGINT"
            .format(elapsed))
    _assert_no_pids_alive(pid_dir, timeout_seconds=15.0)


def _case_env_hygiene(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir, pid_dir
    args = [
        "envcheck: worker environment hygiene",
        "--parallel", "2",
        "--parallel-mode", "processes",
    ] + DETERMINISTIC_ARGS
    rc, out, err = common.run(binary, args, timeout=60)
    combined = _combine_streams(out, err)
    if rc != 0:
        raise AssertionError(
            "EnvHygiene exited {}, expected 0\n{}".format(rc, combined))
    if "FAILED" in combined:
        raise AssertionError(
            "EnvHygiene reported a failed check\n{}".format(combined))


def _case_no_shell_metachar_path(binary, many_binary, case_dir, pid_dir):
    del many_binary, pid_dir
    weird_dir = os.path.join(
        case_dir, "dir with space;$(touch pwned)'\"")
    os.makedirs(weird_dir, exist_ok=True)
    weird_binary = os.path.join(weird_dir, "fixtures")
    shutil.copy2(binary, weird_binary)
    os.chmod(weird_binary, 0o755)

    def assert_no_pwned(label):
        pwned = os.path.join(case_dir, "pwned")
        if os.path.exists(pwned):
            raise AssertionError(
                "{}: shell metacharacter in path or argument created {}"
                .format(label, pwned))

    valid_base = ["[passing]"] + DETERMINISTIC_ARGS
    rc, out, err = _run_in_dir(
        weird_binary, _parallel_args(valid_base), case_dir, 120)
    if rc != 0:
        raise AssertionError(
            "NoShellMetacharPath run from metachar path exited {}, expected 0"
            "\nstdout:\n{}\nstderr:\n{}".format(rc, out, err))
    assert_no_pwned("metachar path")

    meta_arg = "name with ; | & $() *"
    serial_args = ["[passing]"] + DETERMINISTIC_ARGS + [meta_arg]
    parallel_args = (
        ["[passing]", "--parallel", "2", "--parallel-mode", "processes"]
        + DETERMINISTIC_ARGS + [meta_arg])
    rc_ref, out_ref, err_ref = _run_in_dir(
        weird_binary, serial_args, case_dir, 120)
    rc_par, out_par, err_par = _run_in_dir(
        weird_binary, parallel_args, case_dir, 120)
    if rc_par != rc_ref:
        raise AssertionError(
            "NoShellMetacharPath metachar argument exited {}, serial "
            "reference exited {}\nparallel stdout:\n{}\nparallel stderr:\n{}"
            "\nserial stdout:\n{}\nserial stderr:\n{}".format(
                rc_par, rc_ref, out_par, err_par, out_ref, err_ref))
    common.assert_equal(
        common.normalize(_combine_streams(out_par, err_par), "console"),
        common.normalize(_combine_streams(out_ref, err_ref), "console"),
        "NoShellMetacharPath metachar argument output")
    assert_no_pwned("metachar argument")


def _case_exception_escapes(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir, pid_dir
    args = [
        "exception: persistent fixture ctor throws",
        "--parallel", "2",
        "--parallel-mode", "processes",
    ] + DETERMINISTIC_ARGS
    rc, out, err = common.run(binary, args, timeout=60)
    if rc != 1:
        raise AssertionError(
            "ExceptionEscapes exited {}, expected 1\nstdout:\n{}\nstderr:\n{}"
            .format(rc, out, err))
    if "fixture boom" not in err:
        raise AssertionError(
            "ExceptionEscapes stderr did not contain 'fixture boom'\n"
            "stderr:\n{}".format(err))


def _case_interrupt_signals(binary, many_binary, case_dir, pid_dir):
    del many_binary
    selector = "pidfile: write pid and sleep"
    signals = [
        (signal.SIGINT, "SIGINT - Terminal interrupt signal"),
        (signal.SIGTERM, "SIGTERM - Termination request signal"),
        (signal.SIGHUP, "SIGHUP - Hangup signal"),
        (signal.SIGQUIT, "SIGQUIT - Quit signal"),
    ]
    for sig, message in signals:
        for mode in ("console", "xml"):
            run_pid_dir = os.path.join(
                pid_dir, "{}-{}".format(sig.name.lower(), mode))
            os.makedirs(run_pid_dir)
            args = ([selector, "--parallel", "2",
                     "--parallel-mode", "processes"]
                    + DETERMINISTIC_ARGS)
            xml_path = None
            if mode == "xml":
                xml_path = os.path.join(
                    case_dir, "interrupt-{}.xml".format(sig.name.lower()))
                args += ["-r", "xml::out=" + xml_path]
            label = "InterruptSignals {}/{}".format(sig.name, mode)
            proc = subprocess.Popen(
                [str(binary)] + args,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=_env(run_pid_dir),
                start_new_session=(os.name == "posix"),
            )
            try:
                common.wait_for_pidfile(
                    run_pid_dir, "worker-", proc, timeout=15.0, label=label)
                os.killpg(proc.pid, sig)
                out, err = proc.communicate(timeout=15)
                if proc.returncode != -int(sig):
                    raise AssertionError(
                        "{} exited {}, expected {}\nstdout:\n{}\n"
                        "stderr:\n{}".format(
                            label, proc.returncode, -int(sig), out, err))
                combined = _combine_streams(out, err)
                if mode == "console":
                    if message not in combined:
                        raise AssertionError(
                            "{} output did not contain {!r}\n{}".format(
                                label, message, combined))
                    if re.search(r'test cases:\s*\d+\s*\|',
                                 combined) is None:
                        raise AssertionError(
                            "{} output did not contain a summary line\n{}"
                            .format(label, combined))
                else:
                    xml_text = _read_file(xml_path)
                    if "</Catch2TestRun>" not in xml_text:
                        raise AssertionError(
                            "{} XML did not contain the closing root tag\n{}"
                            .format(label, xml_text[-1000:]))
                    root = ET.fromstring(xml_text)
                    names = _run_xml_names(root)
                    if selector not in names:
                        raise AssertionError(
                            "{} XML did not contain the interrupted test "
                            "case {!r}: {}".format(label, selector, names))
                _assert_no_pids_alive(run_pid_dir, timeout_seconds=15.0)
            finally:
                if proc.poll() is None:
                    _kill_process_group(proc)
                    try:
                        proc.communicate(timeout=5)
                    except Exception:
                        pass
                common.kill_recorded_processes(run_pid_dir)


def _case_second_interrupt(binary, many_binary, case_dir, pid_dir):
    del many_binary
    selector = "pipehugesleep: raw output then sleep"
    run_pid_dir = os.path.join(pid_dir, "second-interrupt")
    os.makedirs(run_pid_dir)
    args = ([selector, "--parallel", "2",
             "--parallel-mode", "processes"] + DETERMINISTIC_ARGS)
    proc = subprocess.Popen(
        [str(binary)] + args,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=_env(run_pid_dir),
        start_new_session=(os.name == "posix"),
    )
    try:
        common.wait_for_pidfile(
            run_pid_dir, "pipehugeout-", proc, timeout=15.0,
            label="SecondInterrupt output start")
        common.wait_for_pidfile(
            run_pid_dir, "pipehugedone-", proc, timeout=15.0,
            label="SecondInterrupt output done")
        os.killpg(proc.pid, signal.SIGINT)
        readable, _, _ = select.select([proc.stdout], [], [], 15)
        if not readable:
            if proc.poll() is not None:
                out, err = proc.communicate()
                raise AssertionError(
                    "SecondInterrupt exited after the first SIGINT with code "
                    "{}\nstdout:\n{}\nstderr:\n{}".format(
                        proc.returncode, out, err))
            raise AssertionError(
                "SecondInterrupt coordinator did not start replaying the "
                "blocked output after the first SIGINT")
        if proc.poll() is not None:
            out, err = proc.communicate()
            raise AssertionError(
                "SecondInterrupt exited after the first SIGINT before the "
                "second signal (code {})\nstdout:\n{}\nstderr:\n{}".format(
                    proc.returncode, out, err))
        os.killpg(proc.pid, signal.SIGINT)
        out, err = proc.communicate(timeout=10)
        if proc.returncode != -int(signal.SIGINT):
            raise AssertionError(
                "SecondInterrupt exited {}, expected {}\nstdout:\n{}\n"
                "stderr:\n{}".format(
                    proc.returncode, -int(signal.SIGINT), out, err))
        _assert_no_pids_alive(run_pid_dir, timeout_seconds=15.0)
    finally:
        if proc.poll() is None:
            _kill_process_group(proc)
            try:
                proc.communicate(timeout=5)
            except Exception:
                pass
        common.kill_recorded_processes(run_pid_dir)


def _case_sigpipe_output(binary, many_binary, case_dir, pid_dir):
    del many_binary
    selector = "pipehuge: marker then raw output"
    run_pid_dir = os.path.join(pid_dir, "sigpipe")
    os.makedirs(run_pid_dir)
    args = ([selector, "--parallel", "2",
             "--parallel-mode", "processes"] + DETERMINISTIC_ARGS)
    read_fd, write_fd = os.pipe()
    proc = subprocess.Popen(
        [str(binary)] + args,
        stdout=write_fd,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=_env(run_pid_dir),
        start_new_session=(os.name == "posix"),
    )
    os.close(write_fd)
    write_fd = -1
    try:
        common.wait_for_pidfile(
            run_pid_dir, "pipehuge-", proc, timeout=15.0,
            label="SigpipeOutput")
        readable, _, _ = select.select([read_fd], [], [], 15)
        if not readable:
            if proc.poll() is not None:
                _, err = proc.communicate()
                raise AssertionError(
                    "SigpipeOutput exited before replaying output (code {})"
                    "\nstderr:\n{}".format(proc.returncode, err))
            raise AssertionError(
                "SigpipeOutput coordinator did not start writing output")
        os.close(read_fd)
        read_fd = -1
        _, err = proc.communicate(timeout=15)
        if proc.returncode != -int(signal.SIGPIPE):
            raise AssertionError(
                "SigpipeOutput exited {}, expected {}\nstderr:\n{}".format(
                    proc.returncode, -int(signal.SIGPIPE), err))
        _assert_no_pids_alive(run_pid_dir, timeout_seconds=15.0)
    finally:
        if read_fd >= 0:
            os.close(read_fd)
        if write_fd >= 0:
            os.close(write_fd)
        if proc.poll() is None:
            _kill_process_group(proc)
            try:
                proc.communicate(timeout=5)
            except Exception:
                pass
        common.kill_recorded_processes(run_pid_dir)


def _case_orphan_detection(binary, many_binary, case_dir, pid_dir):
    del many_binary, case_dir, pid_dir
    orphan_line = (
        "Catch2 --parallel: worker process is orphaned (its coordinator is "
        "no longer running)")
    dead = subprocess.Popen(
        [sys.executable, "-c", "pass"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    dead.wait()
    dead_pid = dead.pid

    env = {"CATCH2_INTERNAL_PARALLEL_WORKER": "1:{}".format(dead_pid)}
    rc, out, err = common.run(
        binary, ["[passing]", "--colour-mode", "none"], env=env, timeout=30)
    if rc != 1:
        raise AssertionError(
            "OrphanDetection exited {}, expected 1\nstdout:\n{}\nstderr:\n{}"
            .format(rc, out, err))
    if out != "":
        raise AssertionError(
            "OrphanDetection ran tests or wrote to stdout:\n{}".format(out))
    if err != orphan_line + "\n":
        raise AssertionError(
            "OrphanDetection stderr was {!r}, expected {!r}".format(
                err, orphan_line + "\n"))

    # With stderr connected to a pipe whose read end is closed, the worker
    # must still exit with status 1 instead of dying by SIGPIPE.
    read_fd, write_fd = os.pipe()
    os.close(read_fd)
    proc = subprocess.Popen(
        [str(binary), "[passing]", "--colour-mode", "none"],
        stdout=subprocess.DEVNULL,
        stderr=write_fd,
        env={**os.environ, **env},
        start_new_session=(os.name == "posix"),
    )
    os.close(write_fd)
    try:
        rc_closed = proc.wait(timeout=15)
    finally:
        if proc.poll() is None:
            _kill_process_group(proc)
            proc.wait()
    if rc_closed != 1:
        raise AssertionError(
            "OrphanDetection with closed stderr exited {}, expected 1".format(
                rc_closed))

    # A live pid that is not the parent falls back to a normal run.
    helper = subprocess.Popen(
        ["/bin/sleep", "60"], stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL)
    try:
        live_env = {
            "CATCH2_INTERNAL_PARALLEL_WORKER": "1:{}".format(helper.pid)}
        rc_live, out_live, err_live = common.run(
            binary, ["[passing]", "--colour-mode", "none"],
            env=live_env, timeout=60)
        if rc_live != 0:
            raise AssertionError(
                "OrphanDetection live non-parent pid exited {}, expected 0\n"
                "stdout:\n{}\nstderr:\n{}".format(
                    rc_live, out_live, err_live))
        if "orphaned" in err_live:
            raise AssertionError(
                "OrphanDetection live non-parent pid reported orphaned\n{}"
                .format(err_live))
    finally:
        helper.kill()
        helper.wait()


def _case_benchmark_zero_variance(binary, many_binary, case_dir, pid_dir):
    del many_binary, pid_dir
    selector = "[.benchmarkzero]"
    base = ([selector, "--benchmark-samples", "1",
             "--benchmark-resamples", "1", "--benchmark-warmup-time", "1"]
            + DETERMINISTIC_ARGS)
    serial_xml = os.path.join(case_dir, "benchmarkzero-serial.xml")
    parallel_xml = os.path.join(case_dir, "benchmarkzero-parallel.xml")
    rc_serial, out_serial, err_serial = common.run(
        binary, base + ["-r", "xml::out=" + serial_xml], timeout=60)
    rc_parallel, out_parallel, err_parallel = common.run(
        binary, _parallel_args(base) + ["-r", "xml::out=" + parallel_xml],
        timeout=60)
    if rc_serial != rc_parallel:
        raise AssertionError(
            "BenchmarkZeroVariance exited serial={} parallel={}\n"
            "serial stderr:\n{}\nparallel stderr:\n{}".format(
                rc_serial, rc_parallel, err_serial, err_parallel))
    if rc_serial != 0:
        raise AssertionError(
            "BenchmarkZeroVariance serial exited {}, expected 0\n"
            "stdout:\n{}\nstderr:\n{}".format(
                rc_serial, out_serial, err_serial))
    serial_text = _read_file(serial_xml)
    parallel_text = _read_file(parallel_xml)
    ET.fromstring(serial_text)
    ET.fromstring(parallel_text)
    variance_re = re.compile(r'\bvariance="([^"]*)"')
    serial_variances = variance_re.findall(serial_text)
    parallel_variances = variance_re.findall(parallel_text)
    if not serial_variances:
        raise AssertionError(
            "BenchmarkZeroVariance serial XML did not report outlier variance"
            "\n{}".format(serial_text))
    if serial_variances != parallel_variances:
        raise AssertionError(
            "BenchmarkZeroVariance variance differs: serial={} parallel={}"
            .format(serial_variances, parallel_variances))
    if "nan" not in serial_variances[-1].lower():
        raise AssertionError(
            "BenchmarkZeroVariance serial variance was {!r}, expected NaN"
            .format(serial_variances[-1]))
    common.assert_equal(
        _normalize_benchmark_xml(parallel_text),
        _normalize_benchmark_xml(serial_text),
        "BenchmarkZeroVariance xml output")


_CASES = {
    "CrashRealRecord": _case_crash_real_record,
    "CrashSynthetic": _case_crash_synthetic,
    "CrashSeries": _case_crash_series,
    "Timeout": _case_timeout,
    "TimeoutKillsGrandchild": _case_timeout_kills_grandchild,
    "HugeOutput": _case_huge_output,
    "OutputLimitRaw": _case_output_limit_raw,
    "OutputLimitCaptured": _case_output_limit_captured,
    "CrashForkHoldsChannel": _case_crash_fork_holds_channel,
    "InterruptIgnored": _case_interrupt_ignored,
    "ManyTests": _case_many_tests,
    "Speedup": _case_speedup,
    "InterruptKillsWorkers": _case_interrupt_kills_workers,
    "InterruptSignals": _case_interrupt_signals,
    "SecondInterrupt": _case_second_interrupt,
    "SigpipeOutput": _case_sigpipe_output,
    "OrphanDetection": _case_orphan_detection,
    "BenchmarkZeroVariance": _case_benchmark_zero_variance,
    "EnvHygiene": _case_env_hygiene,
    "NoShellMetacharPath": _case_no_shell_metachar_path,
    "ExceptionEscapes": _case_exception_escapes,
}


def main(argv):
    if len(argv) != 4:
        print(
            "Usage: {} <ParallelFixtures> <ParallelManyTests> <outdir> "
            "<case>".format(sys.argv[0]))
        return 1
    binary = os.path.abspath(argv[0])
    many_binary = os.path.abspath(argv[1])
    outdir = os.path.abspath(argv[2])
    case_name = argv[3]

    case_func = _CASES.get(case_name)
    if case_func is None:
        print("Unknown case: {}".format(case_name))
        return 1

    os.makedirs(outdir, exist_ok=True)
    case_dir = tempfile.mkdtemp(
        prefix="robustness-{}-".format(case_name), dir=outdir)
    pid_dir = os.path.join(case_dir, "pids")
    os.makedirs(pid_dir)
    try:
        case_func(binary, many_binary, case_dir, pid_dir)
        _assert_no_pids_alive(pid_dir, timeout_seconds=15.0)
    finally:
        common.kill_recorded_processes(pid_dir)
        shutil.rmtree(case_dir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
