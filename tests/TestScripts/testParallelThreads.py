#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Thread-backend tests for `--parallel-mode threads` and auto selection.

Usage:
    testParallelThreads.py <ParallelThreadsFixtures> <ThreadSafetyTests> <outdir> <case>

Cases: DifferentialConsole, DifferentialCompact, DifferentialTap,
DifferentialAutomake, EventDump, RandomGenerators, AutoPicksThreads,
AutoFallsBackToProcessesForCapture, AutoFallsBackToProcessesForTimeout,
ExplicitThreadsWithCaptureFails, ExplicitThreadsWithTimeoutFails,
CrashTerminatesRun, X94StyleNeedsProcesses, ReplayThrowJoinsThreads,
InterruptSigint, InterruptSigterm.
"""

import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

import parallel_test_common as common

DETERMINISTIC_ARGS = [
    "--order", "lex",
    "--rng-seed", "1",
    "--colour-mode", "none",
]

BASELINE_ARGS = DETERMINISTIC_ARGS + ["-s", "-w", "NoAssertions"]

# The replay protocol does not carry the lazy expression itself
# (ReplayEngine reconstructs AssertionResultData with LazyExpression(false)),
# and no real reporter reads it. Only the test EventDump listener prints its
# presence, so it is masked for the dump comparisons.
_LAZY_EXPRESSION_RE = re.compile(r"\s+lazy_expression_present=[01]")

THREAD_CAPTURE_ERROR = (
    "--parallel-mode threads cannot be used with reporters or listeners that "
    "capture stdout/stderr (for example XML, JSON, JUnit, SonarQube, "
    "TeamCity); use --parallel-mode processes"
)

THREAD_TIMEOUT_ERROR = (
    "--parallel-timeout is not supported with --parallel-mode threads"
)


def _temp_path(outdir, prefix):
    fd, path = tempfile.mkstemp(prefix=prefix, suffix=".out", dir=outdir)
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


def _dump(binary, args, expected_rc):
    return [
        _LAZY_EXPRESSION_RE.sub("", line)
        for line in common.dump_events(
            binary, args, timeout=180, expected_rc=expected_rc)
    ]


def _case_differential(binary, outdir, reporter):
    base = ["[fixture]"] + BASELINE_ARGS
    serial_path = _temp_path(outdir, "threads-serial-")
    try:
        rc_serial, out_serial, err_serial = common.run(
            binary,
            base + ["-r", reporter + "::out=" + serial_path],
            timeout=180)
        if rc_serial != 42:
            raise AssertionError(
                "Serial reference exited {}, expected 42\nstderr:\n{}".format(
                    rc_serial, err_serial))
        serial_report = common.normalize(
            _read_file(serial_path), reporter)
        serial_streams = common.normalize(
            _combine_streams(out_serial, err_serial), reporter)
        for count in (2, 4):
            parallel_path = _temp_path(outdir, "threads-parallel-")
            try:
                parallel_args = (
                    base
                    + ["--parallel", str(count), "--parallel-mode", "threads"]
                    + ["-r", reporter + "::out=" + parallel_path])
                rc, out, err = common.run(
                    binary, parallel_args, timeout=180)
                label = "Differential{} N={}".format(
                    reporter, count)
                if rc != rc_serial:
                    raise AssertionError(
                        "{} exited {}, serial exited {}\nstdout:\n{}\n"
                        "stderr:\n{}".format(
                            label, rc, rc_serial, out, err))
                common.assert_equal(
                    common.normalize(
                        _read_file(parallel_path), reporter),
                    serial_report,
                    "{} {} output".format(label, reporter))
                common.assert_equal(
                    common.normalize(
                        _combine_streams(out, err), reporter),
                    serial_streams,
                    "{} command streams".format(label))
            finally:
                _remove_quietly([parallel_path])
    finally:
        _remove_quietly([serial_path])


def _case_event_dump(binary, outdir):
    del outdir
    args = ["[fixture]"] + BASELINE_ARGS
    reference = _dump(binary, args, 42)
    if not reference:
        raise AssertionError("EventDump reference dump was empty")
    for count in (2, 4):
        actual = _dump(
            binary,
            args + ["--parallel", str(count),
                    "--parallel-mode", "threads"],
            42)
        common.assert_equal(
            actual, reference, "EventDump N={}".format(count))


def _case_random_generators(binary, outdir):
    del outdir
    args = ["generators random failing"] + BASELINE_ARGS
    reference = _dump(binary, args, 42)
    if not any("generated value =" in line for line in reference):
        raise AssertionError(
            "RandomGenerators reference dump did not contain generated "
            "values:\n{}".format("\n".join(reference)))
    for count in (2, 4):
        actual = _dump(
            binary,
            args + ["--parallel", str(count),
                    "--parallel-mode", "threads"],
            42)
        common.assert_equal(
            actual, reference, "RandomGenerators N={}".format(count))


def _case_auto_picks_threads(binary, outdir):
    del outdir
    args = (
        ["[passing]", "--parallel", "2", "-v", "high"]
        + DETERMINISTIC_ARGS)
    rc, out, err = common.run(binary, args, timeout=60)
    if rc != 0:
        raise AssertionError(
            "AutoPicksThreads exited {}, expected 0\nstdout:\n{}\n"
            "stderr:\n{}".format(rc, out, err))
    if "worker threads" not in err:
        raise AssertionError(
            "AutoPicksThreads stderr did not contain 'worker threads'\n"
            "stderr:\n{}".format(err))
    if "worker processes" in err:
        raise AssertionError(
            "AutoPicksThreads stderr unexpectedly reported worker "
            "processes\nstderr:\n{}".format(err))


def _case_auto_falls_back_to_processes_for_capture(binary, outdir):
    base = ["[fixture]"] + BASELINE_ARGS
    serial_path = _temp_path(outdir, "threads-auto-capture-serial-")
    parallel_path = _temp_path(outdir, "threads-auto-capture-parallel-")
    try:
        rc_serial, out_serial, err_serial = common.run(
            binary,
            base + ["-r", "xml::out=" + serial_path],
            timeout=180)
        if rc_serial != 42:
            raise AssertionError(
                "AutoFallsBackToProcessesForCapture serial exited {}, "
                "expected 42\nstderr:\n{}".format(rc_serial, err_serial))
        rc, out, err = common.run(
            binary,
            base
            + ["--parallel", "2", "-v", "high",
               "-r", "xml::out=" + parallel_path],
            timeout=180)
        if rc != rc_serial:
            raise AssertionError(
                "AutoFallsBackToProcessesForCapture exited {}, expected "
                "{}\nstdout:\n{}\nstderr:\n{}".format(
                    rc, rc_serial, out, err))
        if "worker processes" not in err:
            raise AssertionError(
                "AutoFallsBackToProcessesForCapture stderr did not contain "
                "'worker processes'\nstderr:\n{}".format(err))
        if "worker threads" in err:
            raise AssertionError(
                "AutoFallsBackToProcessesForCapture stderr unexpectedly "
                "reported worker threads\nstderr:\n{}".format(err))
        common.assert_equal(
            common.normalize(_read_file(parallel_path), "xml"),
            common.normalize(_read_file(serial_path), "xml"),
            "AutoFallsBackToProcessesForCapture xml output")
    finally:
        _remove_quietly([serial_path, parallel_path])


def _case_auto_falls_back_to_processes_for_timeout(binary, outdir):
    del outdir
    args = (
        ["[passing]", "--parallel", "2", "--parallel-timeout", "5",
         "-v", "high"]
        + DETERMINISTIC_ARGS)
    rc, out, err = common.run(binary, args, timeout=60)
    if rc != 0:
        raise AssertionError(
            "AutoFallsBackToProcessesForTimeout exited {}, expected 0\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, out, err))
    if "worker processes" not in err:
        raise AssertionError(
            "AutoFallsBackToProcessesForTimeout stderr did not contain "
            "'worker processes'\nstderr:\n{}".format(err))
    if "worker threads" in err:
        raise AssertionError(
            "AutoFallsBackToProcessesForTimeout stderr unexpectedly "
            "reported worker threads\nstderr:\n{}".format(err))


def _case_explicit_threads_with_capture_fails(binary, outdir):
    path = _temp_path(outdir, "threads-capture-fails-")
    try:
        args = (
            ["[passing]", "--parallel", "2",
             "--parallel-mode", "threads"]
            + DETERMINISTIC_ARGS
            + ["-r", "xml::out=" + path])
        rc, out, err = common.run(binary, args, timeout=60)
        if rc != 1:
            raise AssertionError(
                "ExplicitThreadsWithCaptureFails exited {}, expected 1\n"
                "stdout:\n{}\nstderr:\n{}".format(rc, out, err))
        expected_err = "Catch2 --parallel: " + THREAD_CAPTURE_ERROR + "\n"
        if err != expected_err:
            raise AssertionError(
                "ExplicitThreadsWithCaptureFails stderr was {!r}, expected "
                "{!r}\nstdout:\n{}".format(err, expected_err, out))
    finally:
        _remove_quietly([path])


def _case_explicit_threads_with_timeout_fails(binary, outdir):
    args = (
        ["[passing]", "--parallel", "2", "--parallel-mode", "threads",
         "--parallel-timeout", "5"]
        + DETERMINISTIC_ARGS)
    rc, out, err = common.run(binary, args, timeout=60)
    if rc != 1:
        raise AssertionError(
            "ExplicitThreadsWithTimeoutFails exited {}, expected 1\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, out, err))
    expected_err = THREAD_TIMEOUT_ERROR + "\n"
    if err != expected_err:
        raise AssertionError(
            "ExplicitThreadsWithTimeoutFails stderr was {!r}, expected {!r}"
            "\nstdout:\n{}".format(err, expected_err, out))

    # The timeout rejection takes precedence over the capturing-reporter
    # rejection for explicit threads, and still has no runner prefix.
    path = _temp_path(outdir, "threads-timeout-capture-")
    try:
        args = (
            ["[passing]", "--parallel", "2", "--parallel-mode", "threads",
             "--parallel-timeout", "5"]
            + DETERMINISTIC_ARGS
            + ["-r", "xml::out=" + path])
        rc, out, err = common.run(binary, args, timeout=60)
        if rc != 1:
            raise AssertionError(
                "ExplicitThreadsWithTimeoutFails capture run exited {}, "
                "expected 1\nstdout:\n{}\nstderr:\n{}".format(
                    rc, out, err))
        if err != expected_err:
            raise AssertionError(
                "ExplicitThreadsWithTimeoutFails capture stderr was {!r}, "
                "expected {!r}\nstdout:\n{}".format(err, expected_err, out))
    finally:
        _remove_quietly([path])


def _case_crash_terminates_run(binary, outdir):
    del outdir
    args = (
        ["crash: raise SIGSEGV in section", "--parallel", "2",
         "--parallel-mode", "threads"]
        + DETERMINISTIC_ARGS)
    rc, out, err = common.run(
        binary, args, env=common.crash_signal_env(), timeout=60)
    # Thread mode has no crash isolation: the process itself dies with the
    # signal.
    if rc < 0:
        return
    raise AssertionError(
        "CrashTerminatesRun returned {}, expected a signal death\n"
        "stdout:\n{}\nstderr:\n{}".format(rc, out, err))


def _case_replay_throw_joins_threads(binary, outdir):
    del outdir
    args = (
        ["[passing]", "--parallel", "2", "--parallel-mode", "threads",
         "-r", "throw-on-assertion"]
        + DETERMINISTIC_ARGS)
    rc, out, err = common.run(binary, args, timeout=60)
    combined = _combine_streams(out, err)
    if rc != 1:
        raise AssertionError(
            "ReplayThrowJoinsThreads exited {}, expected 1 (a clean error, "
            "not a signal or abort)\nstdout:\n{}\nstderr:\n{}".format(
                rc, out, err))
    if "listener boom" not in combined:
        raise AssertionError(
            "ReplayThrowJoinsThreads output did not contain the exception "
            "message\n{}".format(combined))


def _case_x94_style_needs_processes(compat_binary, outdir):
    del outdir
    cases = [
        ("Failed REQUIRE in the main thread is fine",
         "assertions: 801 | 400 passed | 401 failed as expected"),
        ("Using unscoped messages in sibling threads",
         "assertions: 401 | 401 failed as expected"),
    ]
    for test_name, expected in cases:
        args = (
            [test_name, "-r", "compact",
             "--parallel", "2", "--parallel-mode", "processes"]
            + DETERMINISTIC_ARGS)
        rc, out, err = common.run(compat_binary, args, timeout=120)
        combined = _combine_streams(out, err)
        if rc != 0:
            raise AssertionError(
                "X94StyleNeedsProcesses {!r} exited {}, expected 0\n"
                "stdout:\n{}\nstderr:\n{}".format(
                    test_name, rc, out, err))
        if expected not in combined:
            raise AssertionError(
                "X94StyleNeedsProcesses {!r} output did not contain "
                "{!r}\n{}".format(test_name, expected, combined))


def _interrupt_case(binary, outdir, sig, expected_message):
    case_dir = tempfile.mkdtemp(prefix="threads-interrupt-", dir=outdir)
    proc = None
    try:
        args = (
            ["pidfile: write pid and sleep", "--parallel", "2",
             "--parallel-mode", "threads"]
            + DETERMINISTIC_ARGS
            + ["-r", "console"])
        env = os.environ.copy()
        env["CATCH_PARALLEL_FIXTURE_PIDDIR"] = case_dir
        proc = subprocess.Popen(
            [str(binary)] + args,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
            start_new_session=(os.name == "posix"),
        )
        common.wait_for_pidfile(
            case_dir, "worker-", proc, timeout=15.0,
            label="Thread interrupt {}".format(sig.name))
        start = time.monotonic()
        os.killpg(proc.pid, sig)
        out, err = proc.communicate(timeout=15)
        elapsed = time.monotonic() - start
        if proc.returncode != -int(sig):
            raise AssertionError(
                "Thread interrupt {} exited {}, expected {}\n"
                "stdout:\n{}\nstderr:\n{}".format(
                    sig.name, proc.returncode, -int(sig), out, err))
        if elapsed >= 5.0:
            raise AssertionError(
                "Thread interrupt {} took {:.1f} s to exit, expected < 5 s"
                .format(sig.name, elapsed))
        combined = _combine_streams(out, err)
        if expected_message not in combined:
            raise AssertionError(
                "Thread interrupt {} output did not contain {!r}\n{}".format(
                    sig.name, expected_message, combined))
        if not re.search(r'test cases:\s*\d+', combined):
            raise AssertionError(
                "Thread interrupt {} output did not contain a summary\n{}"
                .format(sig.name, combined))
    finally:
        if proc is not None and proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError, OSError):
                pass
            try:
                proc.communicate(timeout=5)
            except Exception:
                pass
        common.kill_recorded_processes(case_dir)
        shutil.rmtree(case_dir, ignore_errors=True)


def main(argv):
    if len(argv) != 4:
        print(
            "Usage: {} <ParallelThreadsFixtures> <ThreadSafetyTests> "
            "<outdir> <case>".format(sys.argv[0]))
        return 1
    binary = os.path.abspath(argv[0])
    compat_binary = os.path.abspath(argv[1])
    outdir = os.path.abspath(argv[2])
    case_name = argv[3]

    os.makedirs(outdir, exist_ok=True)

    differential_reporters = {
        "DifferentialConsole": "console",
        "DifferentialCompact": "compact",
        "DifferentialTap": "tap",
        "DifferentialAutomake": "automake",
    }
    if case_name in differential_reporters:
        _case_differential(
            binary, outdir, differential_reporters[case_name])
    elif case_name == "EventDump":
        _case_event_dump(binary, outdir)
    elif case_name == "RandomGenerators":
        _case_random_generators(binary, outdir)
    elif case_name == "AutoPicksThreads":
        _case_auto_picks_threads(binary, outdir)
    elif case_name == "AutoFallsBackToProcessesForCapture":
        _case_auto_falls_back_to_processes_for_capture(binary, outdir)
    elif case_name == "AutoFallsBackToProcessesForTimeout":
        _case_auto_falls_back_to_processes_for_timeout(binary, outdir)
    elif case_name == "ExplicitThreadsWithCaptureFails":
        _case_explicit_threads_with_capture_fails(binary, outdir)
    elif case_name == "ExplicitThreadsWithTimeoutFails":
        _case_explicit_threads_with_timeout_fails(binary, outdir)
    elif case_name == "CrashTerminatesRun":
        _case_crash_terminates_run(binary, outdir)
    elif case_name == "X94StyleNeedsProcesses":
        _case_x94_style_needs_processes(compat_binary, outdir)
    elif case_name == "ReplayThrowJoinsThreads":
        _case_replay_throw_joins_threads(binary, outdir)
    elif case_name == "InterruptSigint":
        _interrupt_case(
            binary, outdir, signal.SIGINT,
            "SIGINT - Terminal interrupt signal")
    elif case_name == "InterruptSigterm":
        _interrupt_case(
            binary, outdir, signal.SIGTERM,
            "SIGTERM - Termination request signal")
    else:
        print("Unknown case: {}".format(case_name))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
