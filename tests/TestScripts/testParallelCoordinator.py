#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Process coordinator tests for the parallel harness.

Usage:
    testParallelCoordinator.py <ParallelCoordinatorHarness> <outdir> <case>

Cases: Basic, Passing, MoreWorkersThanTests, Stdout, Crash, CrashSynthetic,
Timeout, WorkerDeathWithForkedChild, HelloDeadline, NoHandshake.
"""

import os
import re
import shutil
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

BASELINE_ARGS = DETERMINISTIC_ARGS + [
    "-s",
    "-w", "NoAssertions",
]

# The replay protocol does not carry the lazy expression itself (ReplayEngine
# reconstructs AssertionResultData with LazyExpression(false)), and no real
# reporter reads it.  Only the test EventDump listener prints its presence, so
# it is masked for the dump comparison.
_LAZY_EXPRESSION_RE = re.compile(r'\s+lazy_expression_present=[01]')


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


def _combine_streams(stdout, stderr):
    if not stderr:
        return stdout
    if not stdout:
        return "--- stderr ---\n" + stderr
    return stdout + "\n--- stderr ---\n" + stderr


def _strip_lazy_expression(lines):
    return [_LAZY_EXPRESSION_RE.sub("", line) for line in lines]


def _coordinator_args(base_args, parallel, extra_before=(), extra_after=()):
    args = ["--coordinator"]
    if base_args:
        args.append(base_args[0])
    args += ["--parallel", str(parallel), "--parallel-mode", "processes"]
    args += list(extra_before)
    args += list(base_args[1:])
    args += list(extra_after)
    return args


def _case_basic(binary, case_dir, pid_dir):
    serial_xml = os.path.join(case_dir, "serial.xml")
    coord_xml = os.path.join(case_dir, "coordinator.xml")
    base = ["[fixture]"] + BASELINE_ARGS
    serial_args = base + ["-r", "xml::out=" + serial_xml]
    coord_args = _coordinator_args(
        base, 2, extra_after=["-r", "xml::out=" + coord_xml])

    rc_serial, out_serial, err_serial = common.run(
        binary, serial_args, env=_env(pid_dir), timeout=180)
    rc_coord, out_coord, err_coord = common.run(
        binary, coord_args, env=_env(pid_dir), timeout=180)
    if rc_serial != 42:
        raise AssertionError(
            "Serial reference exited {}, expected 42\nstderr:\n{}".format(
                rc_serial, err_serial))
    if rc_coord != 42:
        raise AssertionError(
            "Coordinator exited {}, expected 42\nstderr:\n{}".format(
                rc_coord, err_coord))

    common.assert_equal(
        common.normalize(_read_file(coord_xml), "xml"),
        common.normalize(_read_file(serial_xml), "xml"),
        "Basic xml output")

    serial_dump = _strip_lazy_expression(
        common.dump_events(
            binary, serial_args, env=_env(pid_dir), timeout=180,
            expected_rc=42))
    coord_dump = _strip_lazy_expression(
        common.dump_events(
            binary, coord_args, env=_env(pid_dir), timeout=180,
            expected_rc=42))
    if not serial_dump:
        raise AssertionError("Serial reference produced no event dump")
    common.assert_equal(coord_dump, serial_dump, "Basic event dump")


def _case_passing(binary, case_dir, pid_dir):
    del case_dir
    rc, out, err = common.run(
        binary,
        ["--coordinator", "[passing]", "--parallel", "3",
         "--parallel-mode", "processes"],
        env=_env(pid_dir),
        timeout=180)
    if rc != 0:
        raise AssertionError(
            "Coordinator exited {}, expected 0\nstdout:\n{}\nstderr:\n{}"
            .format(rc, out, err))


def _case_more_workers_than_tests(binary, case_dir, pid_dir):
    del case_dir
    base = ["[passing]"] + DETERMINISTIC_ARGS
    coord_args = _coordinator_args(base, 64)
    rc_serial, out_serial, err_serial = common.run(
        binary, base, env=_env(pid_dir), timeout=180)
    rc_coord, out_coord, err_coord = common.run(
        binary, coord_args, env=_env(pid_dir), timeout=180)
    if rc_coord != 0:
        raise AssertionError(
            "Coordinator exited {}, expected 0\nstderr:\n{}".format(
                rc_coord, err_coord))
    if rc_serial != 0:
        raise AssertionError(
            "Serial reference exited {}, expected 0\nstderr:\n{}".format(
                rc_serial, err_serial))
    common.assert_equal(
        common.normalize(_combine_streams(out_coord, err_coord), "console"),
        common.normalize(_combine_streams(out_serial, err_serial), "console"),
        "MoreWorkersThanTests output")


def _case_stdout(binary, case_dir, pid_dir):
    base = ["[.stdout]"] + DETERMINISTIC_ARGS

    serial_xml = os.path.join(case_dir, "serial.xml")
    coord_xml = os.path.join(case_dir, "coordinator.xml")
    serial_xml_args = base + ["-r", "xml::out=" + serial_xml]
    coord_xml_args = _coordinator_args(
        base, 2, extra_after=["-r", "xml::out=" + coord_xml])
    rc_serial, _, err_serial = common.run(
        binary, serial_xml_args, env=_env(pid_dir), timeout=180)
    rc_coord, _, err_coord = common.run(
        binary, coord_xml_args, env=_env(pid_dir), timeout=180)
    if rc_serial != rc_coord:
        raise AssertionError(
            "Stdout xml: serial exited {}, coordinator exited {}\n"
            "serial stderr:\n{}\ncoordinator stderr:\n{}".format(
                rc_serial, rc_coord, err_serial, err_coord))
    common.assert_equal(
        common.normalize(_read_file(coord_xml), "xml"),
        common.normalize(_read_file(serial_xml), "xml"),
        "Stdout xml output")

    serial_console = os.path.join(case_dir, "serial-console.txt")
    coord_console = os.path.join(case_dir, "coordinator-console.txt")
    serial_console_args = base + ["-r", "console::out=" + serial_console]
    coord_console_args = _coordinator_args(
        base, 2, extra_after=["-r", "console::out=" + coord_console])
    rc_serial, out_serial, err_serial = common.run(
        binary, serial_console_args, env=_env(pid_dir), timeout=180)
    rc_coord, out_coord, err_coord = common.run(
        binary, coord_console_args, env=_env(pid_dir), timeout=180)
    if rc_serial != rc_coord:
        raise AssertionError(
            "Stdout console: serial exited {}, coordinator exited {}\n"
            "serial stderr:\n{}\ncoordinator stderr:\n{}".format(
                rc_serial, rc_coord, err_serial, err_coord))
    common.assert_equal(
        out_coord, out_serial, "Stdout console raw stdout stream")


def _junit_testcase_names(path):
    root = ET.fromstring(_read_file(path))
    return [element.attrib.get("name", "")
            for element in root.iter("testcase")]


def _case_crash(binary, case_dir, pid_dir):
    serial_junit = os.path.join(case_dir, "serial-junit.xml")
    coord_junit = os.path.join(case_dir, "coordinator-junit.xml")

    serial_args = [
        "[fixture]",
    ] + DETERMINISTIC_ARGS + ["-r", "junit::out=" + serial_junit]
    rc_serial, _, err_serial = common.run(
        binary, serial_args, env=_env(pid_dir), timeout=180)
    if rc_serial != 42:
        raise AssertionError(
            "Serial fixture run exited {}, expected 42\nstderr:\n{}".format(
                rc_serial, err_serial))

    coord_args = [
        "--coordinator",
        "[fixture],crash: raise SIGSEGV in section",
        "--parallel", "2", "--parallel-mode", "processes",
    ] + DETERMINISTIC_ARGS + ["-r", "junit::out=" + coord_junit]
    rc_coord, out_coord, err_coord = common.run(
        binary, coord_args,
        env=common.crash_signal_env(_env(pid_dir)), timeout=180)
    if rc_coord != 42:
        raise AssertionError(
            "Coordinator crash run exited {}, expected 42\n"
            "stdout:\n{}\nstderr:\n{}".format(
                rc_coord, out_coord, err_coord))

    junit_text = _read_file(coord_junit)
    for fragment in ("SIGSEGV", "crash section"):
        if fragment not in junit_text:
            raise AssertionError(
                "Coordinator JUnit output did not contain {!r}\n{}".format(
                    fragment, junit_text))

    coord_names = set(_junit_testcase_names(coord_junit))
    serial_names = set(_junit_testcase_names(serial_junit))
    missing = sorted(serial_names - coord_names)
    if missing:
        raise AssertionError(
            "Coordinator JUnit output is missing fixture tests: {}".format(
                missing))
    if "crash: raise SIGSEGV in section" not in coord_names:
        raise AssertionError(
            "Coordinator JUnit output is missing the crash test case")


def _case_crash_synthetic(binary, case_dir, pid_dir):
    del case_dir
    args = [
        "--coordinator",
        "[passing],crash: _Exit(3)",
        "--parallel", "2", "--parallel-mode", "processes",
        "--colour-mode", "none",
    ]
    rc, out, err = common.run(
        binary, args, env=_env(pid_dir), timeout=60)
    combined = out + err
    if rc != 42:
        raise AssertionError(
            "Coordinator crash run exited {}, expected 42\n{}".format(
                rc, combined))
    if "exited with code 3" not in combined:
        raise AssertionError(
            "Coordinator output did not contain 'exited with code 3'\n{}"
            .format(combined))


def _case_timeout(binary, case_dir, pid_dir):
    del case_dir
    args = [
        "--coordinator",
        "[passing],hang: sleep 60s",
        "--parallel", "2", "--parallel-mode", "processes",
        "--parallel-timeout", "2",
        "--colour-mode", "none",
    ]
    start = time.monotonic()
    rc, out, err = common.run(
        binary, args, env=_env(pid_dir), timeout=30)
    elapsed = time.monotonic() - start
    combined = out + err
    if rc != 42:
        raise AssertionError(
            "Coordinator timeout run exited {}, expected 42\n{}".format(
                rc, combined))
    if elapsed >= 15:
        raise AssertionError(
            "Coordinator timeout run took {:.1f} s, expected < 15 s".format(
                elapsed))
    if "timed out after 2 s" not in combined:
        raise AssertionError(
            "Coordinator output did not contain 'timed out after 2 s'\n{}"
            .format(combined))


def _case_worker_death_with_forked_child(binary, case_dir, pid_dir):
    del case_dir
    args = [
        "--coordinator",
        "[passing],crash: forked child holds channel",
        "--parallel", "2", "--parallel-mode", "processes",
        "--colour-mode", "none",
    ]
    start = time.monotonic()
    rc, out, err = common.run(
        binary, args, env=_env(pid_dir), timeout=30)
    elapsed = time.monotonic() - start
    combined = out + err
    if rc != 42:
        raise AssertionError(
            "Coordinator forked-child run exited {}, expected 42\n{}".format(
                rc, combined))
    if elapsed >= 15:
        raise AssertionError(
            "Coordinator forked-child run took {:.1f} s, expected < 15 s"
            .format(elapsed))
    if "exited with code 4" not in combined:
        raise AssertionError(
            "Coordinator output did not contain 'exited with code 4'\n{}"
            .format(combined))
    fork_pid_files = [
        name for name in os.listdir(pid_dir) if name.startswith("forkchild-")
    ]
    if not fork_pid_files:
        raise AssertionError(
            "The forked child fixture did not record its pid in {}".format(
                pid_dir))


def _case_hello_deadline(binary, case_dir, pid_dir):
    del case_dir
    args = [
        "--coordinator",
        "[passing]",
        "--parallel", "2", "--parallel-mode", "processes",
        "--colour-mode", "none",
    ]
    start = time.monotonic()
    rc, out, err = common.run(
        binary,
        args,
        env=_env(pid_dir, {"PARALLEL_HARNESS_WORKER_MODE": "hang"}),
        timeout=30)
    elapsed = time.monotonic() - start
    if rc != 1:
        raise AssertionError(
            "Coordinator hello-deadline run exited {}, expected 1\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, out, err))
    if elapsed >= 20:
        raise AssertionError(
            "Coordinator hello-deadline run took {:.1f} s, expected < 20 s"
            .format(elapsed))
    if "did not complete the handshake within 10 s" not in err:
        raise AssertionError(
            "Coordinator stderr did not contain the handshake deadline "
            "message\nstderr:\n{}".format(err))


def _case_no_handshake(binary, case_dir, pid_dir):
    del case_dir
    args = [
        "--coordinator",
        "[passing]",
        "--parallel", "2", "--parallel-mode", "processes",
        "--colour-mode", "none",
    ]
    rc, out, err = common.run(
        binary,
        args,
        env=_env(pid_dir, {"PARALLEL_HARNESS_WORKER_MODE": "exit"}),
        timeout=30)
    if rc != 1:
        raise AssertionError(
            "Coordinator no-handshake run exited {}, expected 1\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, out, err))
    if "exited before the handshake" not in err:
        raise AssertionError(
            "Coordinator stderr did not contain the missing-handshake "
            "message\nstderr:\n{}".format(err))


_CASES = {
    "Basic": _case_basic,
    "Passing": _case_passing,
    "MoreWorkersThanTests": _case_more_workers_than_tests,
    "Stdout": _case_stdout,
    "Crash": _case_crash,
    "CrashSynthetic": _case_crash_synthetic,
    "Timeout": _case_timeout,
    "WorkerDeathWithForkedChild": _case_worker_death_with_forked_child,
    "HelloDeadline": _case_hello_deadline,
    "NoHandshake": _case_no_handshake,
}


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


def main(argv):
    if len(argv) != 3:
        print("Usage: {} <ParallelCoordinatorHarness> <outdir> <case>".format(
            sys.argv[0]))
        return 1
    binary = os.path.abspath(argv[0])
    outdir = os.path.abspath(argv[1])
    case_name = argv[2]

    case_func = _CASES.get(case_name)
    if case_func is None:
        print("Unknown case: {}".format(case_name))
        return 1

    case_dir = tempfile.mkdtemp(
        prefix="coordinator-{}-".format(case_name), dir=outdir)
    pid_dir = os.path.join(case_dir, "pids")
    os.makedirs(pid_dir)
    try:
        case_func(binary, case_dir, pid_dir)
        _assert_no_pids_alive(pid_dir)
    finally:
        common.kill_recorded_processes(pid_dir)
        shutil.rmtree(case_dir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
