#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Edge-case tests for `--parallel`.

Usage:
    testParallelEdgeCases.py <ParallelFixtures> <ParallelCustomMain> <outdir> <case>
    testParallelEdgeCases.py <ParallelFixturesForcedStub> <outdir> ForcedStub

Cases: ExitCodes, AbortRejected, ListingWithRejectedOptions, GuardFile,
FdLimitClamp, HelpAndIdentify, ZeroTests, ThreadsUnavailable, BazelEnv,
CustomMainArgv, CustomMainProgrammatic, CustomMainNoRun,
CustomMainHangBeforeRun, CustomMainMismatch, CustomMainSideEffect,
FilenamesAsTagsWorkers, ForcedStub.
"""

import os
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

# (args, expected exit code, expected stderr substring(s))
# Copied from testParallelCharacterization.py.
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

ABORT_MESSAGE = (
    "--abort/--abortx cannot be combined with --parallel greater than 1")


def _temp_path(outdir, prefix, suffix=""):
    fd, path = tempfile.mkstemp(prefix=prefix, suffix=suffix, dir=outdir)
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


def _check_exit_codes(binary):
    for args, expected_code, stderr_substrings in EXIT_CODE_CASES:
        run_args = list(args) + [
            "--parallel", "3", "--parallel-mode", "processes"]
        rc, stdout, stderr = common.run(binary, run_args, timeout=120)
        if rc != expected_code:
            raise AssertionError(
                "Command {} returned {}, expected {}.\nstdout:\n{}\nstderr:\n{}"
                .format(run_args, rc, expected_code, stdout, stderr))
        if stderr_substrings is None:
            continue
        if isinstance(stderr_substrings, str):
            stderr_substrings = (stderr_substrings,)
        for substring in stderr_substrings:
            if substring not in stderr:
                raise AssertionError(
                    "Command {} stderr did not contain {!r}.\nstderr:\n{}"
                    .format(run_args, substring, stderr))


def _check_abort_rejected(binary):
    for args in (
            ["[passing]", "-a", "--parallel", "2",
             "--parallel-mode", "processes"],
            ["[passing]", "-x", "2", "--parallel", "2",
             "--parallel-mode", "processes"]):
        rc, stdout, stderr = common.run(binary, args, timeout=60)
        if rc != 1:
            raise AssertionError(
                "Command {} returned {}, expected 1.\nstdout:\n{}\nstderr:\n{}"
                .format(args, rc, stdout, stderr))
        if stdout != "":
            raise AssertionError(
                "Command {} printed to stdout:\n{}".format(args, stdout))
        if stderr != ABORT_MESSAGE + "\n":
            raise AssertionError(
                "Command {} stderr was {!r}, expected {!r}."
                .format(args, stderr, ABORT_MESSAGE + "\n"))


def _check_listing_with_rejected_options(binary):
    cases = [
        (["--list-tests"],
         ["--list-tests", "-x", "2", "--parallel", "2",
          "--parallel-mode", "processes"]),
        (["--list-tags"],
         ["--list-tags", "-a", "--parallel", "2",
          "--parallel-mode", "processes"]),
        (["--list-tests"],
         ["--list-tests", "--parallel", "2",
          "--parallel-mode", "threads"]),
    ]
    for reference_args, test_args in cases:
        rc_ref, out_ref, err_ref = common.run(
            binary, reference_args + DETERMINISTIC_ARGS, timeout=60)
        rc, out, err = common.run(
            binary, test_args + DETERMINISTIC_ARGS, timeout=60)
        if rc_ref != 0:
            raise AssertionError(
                "Reference listing {} returned {}.\nstderr:\n{}"
                .format(reference_args, rc_ref, err_ref))
        if rc != 0:
            raise AssertionError(
                "Listing {} returned {}.\nstderr:\n{}"
                .format(test_args, rc, err))
        if not out_ref.strip():
            raise AssertionError(
                "Reference listing {} produced no output".format(
                    reference_args))
        common.assert_equal(
            common.normalize(_combine_streams(out, err), "console"),
            common.normalize(_combine_streams(out_ref, err_ref), "console"),
            "ListingWithRejectedOptions {}".format(test_args))


def _check_guard_file(fixtures, custom_main, outdir):
    normal_guard = _temp_path(outdir, "guard-normal-")
    rc, stdout, stderr = common.run(
        fixtures,
        ["[passing]", "--parallel", "2", "--parallel-mode", "processes",
         "--premature-exit-guard-file", normal_guard],
        timeout=120)
    if rc != 0:
        raise AssertionError(
            "GuardFile normal run returned {}.\nstdout:\n{}\nstderr:\n{}"
            .format(rc, stdout, stderr))
    if os.path.exists(normal_guard):
        raise AssertionError(
            "Guard file {} was left behind after a normal parallel run"
            .format(normal_guard))

    rejected_guard = _temp_path(outdir, "guard-rejected-")
    rc, stdout, stderr = common.run(
        fixtures,
        ["[passing]", "-x", "2", "--parallel", "2",
         "--parallel-mode", "processes",
         "--premature-exit-guard-file", rejected_guard],
        timeout=60)
    if rc != 1:
        raise AssertionError(
            "GuardFile rejected run returned {}, expected 1.\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))
    if not os.path.exists(rejected_guard):
        raise AssertionError(
            "Guard file {} was removed by a rejected parallel configuration"
            .format(rejected_guard))
    _remove_quietly([rejected_guard])

    fatal_guard = _temp_path(outdir, "guard-fatal-")
    rc, stdout, stderr = common.run(
        custom_main,
        ["[passing]", "--parallel", "2", "--parallel-mode", "processes",
         "--premature-exit-guard-file", fatal_guard],
        env={"PARALLEL_FIXTURE_MAIN_MODE": "mismatch"},
        timeout=60)
    if rc != 1:
        raise AssertionError(
            "GuardFile fatal run returned {}, expected 1.\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))
    if "registry fingerprint mismatch" not in stderr:
        raise AssertionError(
            "GuardFile fatal run did not report the registry mismatch.\n"
            "stderr:\n{}".format(stderr))
    if not os.path.exists(fatal_guard):
        raise AssertionError(
            "Guard file {} was removed after a fatal parallel error"
            .format(fatal_guard))
    _remove_quietly([fatal_guard])


def _run_with_fd_limit(binary, args, limit, timeout=180):
    import resource
    import signal

    def _set_limit():
        resource.setrlimit(resource.RLIMIT_NOFILE, (limit, limit))

    cmd = [str(binary)] + [str(arg) for arg in args]
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        preexec_fn=_set_limit,
        start_new_session=(os.name == "posix"),
    )
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        try:
            if os.name == "posix":
                os.killpg(proc.pid, signal.SIGKILL)
            else:
                proc.kill()
        except (ProcessLookupError, PermissionError):
            pass
        proc.communicate()
        raise
    return proc.returncode, out, err


def _check_fd_limit_clamp(fixtures, outdir):
    serial_xml = _temp_path(outdir, "fd-serial-", ".xml")
    parallel_xml = _temp_path(outdir, "fd-parallel-", ".xml")
    base = ["[fixture]"] + DETERMINISTIC_ARGS + ["-v", "high", "-r"]
    try:
        rc_serial, out_serial, err_serial = common.run(
            fixtures, base + ["xml::out=" + serial_xml], timeout=180)
        if rc_serial != 42:
            raise AssertionError(
                "FdLimitClamp serial reference returned {}, expected 42.\n"
                "stderr:\n{}".format(rc_serial, err_serial))
        rc_parallel, out_parallel, err_parallel = _run_with_fd_limit(
            fixtures,
            base + ["xml::out=" + parallel_xml, "--parallel", "64",
                    "--parallel-mode", "processes"],
            64,
            timeout=180)
        if rc_parallel != 42:
            raise AssertionError(
                "FdLimitClamp parallel run returned {}, expected 42.\n"
                "stdout:\n{}\nstderr:\n{}".format(
                    rc_parallel, out_parallel, err_parallel))
        common.assert_equal(
            common.normalize(_read_file(parallel_xml), "xml"),
            common.normalize(_read_file(serial_xml), "xml"),
            "FdLimitClamp xml output")
        common.assert_equal(
            common.normalize(out_parallel, "console"),
            common.normalize(out_serial, "console"),
            "FdLimitClamp stdout")
        if "on 10 worker processes" not in err_parallel:
            raise AssertionError(
                "FdLimitClamp stderr did not report 'on 10 worker processes'."
                "\nstderr:\n{}".format(err_parallel))
    finally:
        _remove_quietly([serial_xml, parallel_xml])


def _check_help_and_identify(binary):
    for args in (["-h"], ["--libidentify"]):
        parallel_args = args + [
            "--parallel", "2", "--parallel-mode", "processes"]
        rc_ref, out_ref, err_ref = common.run(binary, args, timeout=60)
        rc, out, err = common.run(binary, parallel_args, timeout=60)
        if rc_ref != 0:
            raise AssertionError(
                "Reference command {} returned {}.\nstderr:\n{}"
                .format(args, rc_ref, err_ref))
        if rc != 0:
            raise AssertionError(
                "Command {} returned {}.\nstderr:\n{}"
                .format(parallel_args, rc, err))
        common.assert_equal(out, out_ref,
                            "HelpAndIdentify stdout {}".format(args))
        common.assert_equal(err, err_ref,
                            "HelpAndIdentify stderr {}".format(args))


def _check_filenames_as_tags_workers(fixtures):
    selector = "[.filenametagcheck]"
    base = ([selector, "--parallel", "2", "--parallel-mode", "processes"]
            + DETERMINISTIC_ARGS + ["-r", "compact"])
    rc, out, err = common.run(
        fixtures, base + ["-#"], timeout=60)
    combined = _combine_streams(out, err)
    if rc != 0:
        raise AssertionError(
            "FilenamesAsTagsWorkers with -# returned {}, expected 0\n{}"
            .format(rc, combined))
    rc_plain, out_plain, err_plain = common.run(
        fixtures, base, timeout=60)
    if rc_plain != 42:
        raise AssertionError(
            "FilenamesAsTagsWorkers without -# returned {}, expected 42 "
            "(the fixture checks its own filename tag)\n{}".format(
                rc_plain, _combine_streams(out_plain, err_plain)))


def _check_zero_tests(binary):
    rc, stdout, stderr = common.run(
        binary,
        ["--allow-running-no-tests", "nothing", "--parallel", "2",
         "--parallel-mode", "processes"],
        timeout=60)
    if rc != 0:
        raise AssertionError(
            "ZeroTests run returned {}, expected 0.\nstdout:\n{}\nstderr:\n{}"
            .format(rc, stdout, stderr))


def _check_threads_unavailable(binary):
    args = ["[passing]", "--parallel", "2", "--parallel-mode", "threads"]
    rc, stdout, stderr = common.run(binary, args, timeout=60)
    if rc != 1:
        raise AssertionError(
            "ThreadsUnavailable run returned {}, expected 1.\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))
    expected = (
        "--parallel-mode threads requires Catch2 to be built with "
        "CATCH_CONFIG_PARALLEL_THREADS and "
        "CATCH_CONFIG_THREAD_SAFE_ASSERTIONS\n")
    if stderr != expected:
        raise AssertionError(
            "ThreadsUnavailable stderr was {!r}, expected {!r}."
            .format(stderr, expected))


def _check_bazel_env(fixtures, outdir):
    serial_status = _temp_path(outdir, "bazel-status-serial-")
    serial_xml = _temp_path(outdir, "bazel-junit-serial-", ".xml")
    parallel_status = _temp_path(outdir, "bazel-status-parallel-")
    parallel_xml = _temp_path(outdir, "bazel-junit-parallel-", ".xml")
    base_env = {
        "BAZEL_TEST": "1",
        "TEST_SHARD_INDEX": "0",
        "TEST_TOTAL_SHARDS": "2",
    }
    serial_env = dict(base_env)
    serial_env["TEST_SHARD_STATUS_FILE"] = serial_status
    serial_env["XML_OUTPUT_FILE"] = serial_xml
    parallel_env = dict(base_env)
    parallel_env["TEST_SHARD_STATUS_FILE"] = parallel_status
    parallel_env["XML_OUTPUT_FILE"] = parallel_xml
    base = ["[fixture]"] + DETERMINISTIC_ARGS
    try:
        rc_serial, out_serial, err_serial = common.run(
            fixtures, base, env=serial_env, timeout=180)
        rc_parallel, out_parallel, err_parallel = common.run(
            fixtures,
            base + ["--parallel", "2", "--parallel-mode", "processes"],
            env=parallel_env, timeout=180)
        if rc_serial != 42:
            raise AssertionError(
                "BazelEnv serial reference exited {}, expected 42.\n"
                "stderr:\n{}".format(rc_serial, err_serial))
        if rc_parallel != 42:
            raise AssertionError(
                "BazelEnv parallel run exited {}, expected 42.\n"
                "stdout:\n{}\nstderr:\n{}".format(
                    rc_parallel, out_parallel, err_parallel))
        if not os.path.exists(parallel_status):
            raise AssertionError(
                "Bazel shard status file {} was not created".format(
                    parallel_status))
        if not _read_file(serial_xml) or not _read_file(parallel_xml):
            raise AssertionError(
                "Bazel JUnit output was empty (serial={!r}, parallel={!r})"
                .format(serial_xml, parallel_xml))
        common.assert_equal(
            common.normalize(_read_file(parallel_xml), "junit"),
            common.normalize(_read_file(serial_xml), "junit"),
            "BazelEnv junit output")
        common.assert_equal(
            common.normalize(out_parallel, "console"),
            common.normalize(out_serial, "console"),
            "BazelEnv stdout")
    finally:
        _remove_quietly([
            serial_status, serial_xml, parallel_status, parallel_xml])


def _check_custom_main_argv(custom_main):
    base = [
        "[passing]", "--order", "lex", "--rng-seed", "99",
        "--colour-mode", "none", "-s", "-r", "xml",
    ]
    env = {"PARALLEL_FIXTURE_MAIN_MODE": "argv"}
    rc_serial, out_serial, err_serial = common.run(
        custom_main, base, env=env, timeout=180)
    rc_parallel, out_parallel, err_parallel = common.run(
        custom_main,
        base + ["--parallel", "2", "--parallel-mode", "processes"],
        env=env, timeout=180)
    if rc_serial != 0:
        raise AssertionError(
            "CustomMainArgv serial run returned {}, expected 0.\n"
            "stderr:\n{}".format(rc_serial, err_serial))
    if rc_parallel != 0:
        raise AssertionError(
            "CustomMainArgv parallel run returned {}, expected 0.\n"
            "stdout:\n{}\nstderr:\n{}".format(
                rc_parallel, out_parallel, err_parallel))
    common.assert_equal(
        common.normalize(_combine_streams(out_parallel, err_parallel), "xml"),
        common.normalize(_combine_streams(out_serial, err_serial), "xml"),
        "CustomMainArgv xml output")
    if 'rng-seed="99"' not in out_parallel:
        raise AssertionError(
            "CustomMainArgv XML metadata did not contain rng-seed 99.\n"
            "stdout:\n{}".format(out_parallel))


def _check_custom_main_programmatic(custom_main):
    serial_args = [
        "[passing]", "--order", "rand", "--rng-seed", "99",
        "-s", "-r", "xml",
    ]
    rc_serial, out_serial, err_serial = common.run(
        custom_main, serial_args,
        env={"PARALLEL_FIXTURE_MAIN_MODE": "argv"}, timeout=180)
    rc_parallel, out_parallel, err_parallel = common.run(
        custom_main, [],
        env={"PARALLEL_FIXTURE_MAIN_MODE": "programmatic"}, timeout=180)
    if rc_serial != 0:
        raise AssertionError(
            "CustomMainProgrammatic serial reference returned {}, expected 0."
            "\nstderr:\n{}".format(rc_serial, err_serial))
    if rc_parallel != 0:
        raise AssertionError(
            "CustomMainProgrammatic parallel run returned {}, expected 0.\n"
            "stdout:\n{}\nstderr:\n{}".format(
                rc_parallel, out_parallel, err_parallel))
    common.assert_equal(
        common.normalize(_combine_streams(out_parallel, err_parallel), "xml"),
        common.normalize(_combine_streams(out_serial, err_serial), "xml"),
        "CustomMainProgrammatic xml output")
    if 'rng-seed="99"' not in out_parallel:
        raise AssertionError(
            "CustomMainProgrammatic XML metadata did not contain rng-seed 99."
            "\nstdout:\n{}".format(out_parallel))


def _check_custom_main_no_run(custom_main):
    rc, stdout, stderr = common.run(
        custom_main,
        ["[passing]", "--parallel", "2", "--parallel-mode", "processes",
         "--colour-mode", "none"],
        env={"PARALLEL_FIXTURE_MAIN_MODE": "no-run"},
        timeout=60)
    if rc != 1:
        raise AssertionError(
            "CustomMainNoRun returned {}, expected 1.\nstdout:\n{}\nstderr:\n{}"
            .format(rc, stdout, stderr))
    if "failed to start" not in stderr:
        raise AssertionError(
            "CustomMainNoRun stderr did not contain 'failed to start'.\n"
            "stderr:\n{}".format(stderr))


def _check_custom_main_hang_before_run(custom_main):
    start = time.monotonic()
    rc, stdout, stderr = common.run(
        custom_main,
        ["[passing]", "--parallel", "2", "--parallel-mode", "processes",
         "--colour-mode", "none"],
        env={"PARALLEL_FIXTURE_MAIN_MODE": "hang-before-run"},
        timeout=30)
    elapsed = time.monotonic() - start
    if rc != 1:
        raise AssertionError(
            "CustomMainHangBeforeRun returned {}, expected 1.\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))
    if elapsed >= 20:
        raise AssertionError(
            "CustomMainHangBeforeRun took {:.1f} s, expected < 20 s".format(
                elapsed))
    if "did not complete the handshake within 10 s" not in stderr:
        raise AssertionError(
            "CustomMainHangBeforeRun stderr did not contain the handshake "
            "deadline message.\nstderr:\n{}".format(stderr))


def _check_custom_main_mismatch(custom_main):
    rc, stdout, stderr = common.run(
        custom_main,
        ["[passing]", "--parallel", "2", "--parallel-mode", "processes",
         "--colour-mode", "none"],
        env={"PARALLEL_FIXTURE_MAIN_MODE": "mismatch"},
        timeout=60)
    if rc != 1:
        raise AssertionError(
            "CustomMainMismatch returned {}, expected 1.\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))
    if "registry fingerprint mismatch" not in stderr:
        raise AssertionError(
            "CustomMainMismatch stderr did not contain the registry mismatch "
            "message.\nstderr:\n{}".format(stderr))


def _check_custom_main_side_effect(custom_main):
    rc, stdout, stderr = common.run(
        custom_main,
        ["[passing]", "--parallel", "2", "--parallel-mode", "processes",
         "--colour-mode", "none"],
        env={"PARALLEL_FIXTURE_MAIN_MODE": "side-effect"},
        timeout=120)
    if rc != 0:
        raise AssertionError(
            "CustomMainSideEffect returned {}, expected 0.\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))
    if "MAIN-SIDE-EFFECT" in stdout:
        raise AssertionError(
            "CustomMainSideEffect printed the side effect to stdout.\n"
            "stdout:\n{}".format(stdout))
    count = stderr.count("MAIN-SIDE-EFFECT")
    if count != 1:
        raise AssertionError(
            "CustomMainSideEffect expected MAIN-SIDE-EFFECT exactly once in "
            "stderr, found {}.\nstderr:\n{}".format(count, stderr))


def _check_forced_stub(stub):
    args = ["[passing]", "--parallel", "2", "--parallel-mode", "processes"]
    rc, stdout, stderr = common.run(stub, args, timeout=60)
    if rc != 1:
        raise AssertionError(
            "ForcedStub command {} returned {}, expected 1.\n"
            "stdout:\n{}\nstderr:\n{}".format(args, rc, stdout, stderr))
    if "not supported on this platform" not in stderr:
        raise AssertionError(
            "ForcedStub command {} stderr did not contain the unsupported "
            "platform message.\nstderr:\n{}".format(args, stderr))
    if stdout != "":
        raise AssertionError(
            "ForcedStub command {} printed to stdout:\n{}".format(
                args, stdout))

    # Auto mode with a timeout cannot name a mode the user did not select,
    # and depends on whether the thread backend is available in this build.
    threads_args = [
        "[passing]", "--parallel", "2", "--parallel-mode", "threads",
        "--parallel-timeout", "5"]
    rc_threads, out_threads, err_threads = common.run(
        stub, threads_args, timeout=60)
    del out_threads
    threads_available = (
        rc_threads == 1
        and "requires Catch2 to be built with" not in err_threads)
    timeout_args = [
        "[passing]", "--parallel", "2", "--parallel-timeout", "5"]
    rc, stdout, stderr = common.run(stub, timeout_args, timeout=60)
    expected = (
        "--parallel-timeout requires worker processes, which are not "
        "supported on this platform\n"
        if threads_available
        else "Parallel test execution is not supported on this platform\n")
    if rc != 1:
        raise AssertionError(
            "ForcedStub auto timeout command {} returned {}, expected 1.\n"
            "stdout:\n{}\nstderr:\n{}".format(
                timeout_args, rc, stdout, stderr))
    if stdout != "":
        raise AssertionError(
            "ForcedStub auto timeout command {} printed to stdout:\n{}"
            .format(timeout_args, stdout))
    if stderr != expected:
        raise AssertionError(
            "ForcedStub auto timeout command {} stderr was {!r}, expected "
            "{!r}".format(timeout_args, stderr, expected))

    rc, stdout, stderr = common.run(
        stub, ["[passing]", "--parallel", "1"], timeout=120)
    if rc != 0:
        raise AssertionError(
            "ForcedStub serial run returned {}, expected 0.\n"
            "stdout:\n{}\nstderr:\n{}".format(rc, stdout, stderr))

    for args in (
            ["--list-tests", "--parallel", "2",
             "--parallel-mode", "processes"],
            ["--list-tests", "-x", "2", "--parallel", "2",
             "--parallel-mode", "processes"]):
        rc, stdout, stderr = common.run(stub, args, timeout=60)
        if rc != 0:
            raise AssertionError(
                "ForcedStub listing {} returned {}, expected 0.\n"
                "stdout:\n{}\nstderr:\n{}".format(args, rc, stdout, stderr))
        if "passing CHECK and REQUIRE" not in stdout:
            raise AssertionError(
                "ForcedStub listing {} did not list the fixture tests.\n"
                "stdout:\n{}".format(args, stdout))


def main(argv):
    if len(argv) == 3:
        binary = os.path.abspath(argv[0])
        outdir = os.path.abspath(argv[1])
        case_name = argv[2]
        if case_name != "ForcedStub":
            print("Usage: {} <ParallelFixtures> <ParallelCustomMain> "
                  "<outdir> <case>".format(sys.argv[0]))
            return 1
        del outdir
        _check_forced_stub(binary)
        return 0

    if len(argv) != 4:
        print("Usage: {} <ParallelFixtures> <ParallelCustomMain> <outdir> "
              "<case>".format(sys.argv[0]))
        return 1

    fixtures = os.path.abspath(argv[0])
    custom_main = os.path.abspath(argv[1])
    outdir = os.path.abspath(argv[2])
    case_name = argv[3]

    cases = {
        "ExitCodes": lambda: _check_exit_codes(fixtures),
        "AbortRejected": lambda: _check_abort_rejected(fixtures),
        "ListingWithRejectedOptions":
            lambda: _check_listing_with_rejected_options(fixtures),
        "GuardFile": lambda: _check_guard_file(fixtures, custom_main, outdir),
        "FdLimitClamp": lambda: _check_fd_limit_clamp(fixtures, outdir),
        "HelpAndIdentify": lambda: _check_help_and_identify(fixtures),
        "ZeroTests": lambda: _check_zero_tests(fixtures),
        "FilenamesAsTagsWorkers":
            lambda: _check_filenames_as_tags_workers(fixtures),
        "ThreadsUnavailable": lambda: _check_threads_unavailable(fixtures),
        "BazelEnv": lambda: _check_bazel_env(fixtures, outdir),
        "CustomMainArgv": lambda: _check_custom_main_argv(custom_main),
        "CustomMainProgrammatic":
            lambda: _check_custom_main_programmatic(custom_main),
        "CustomMainNoRun": lambda: _check_custom_main_no_run(custom_main),
        "CustomMainHangBeforeRun":
            lambda: _check_custom_main_hang_before_run(custom_main),
        "CustomMainMismatch": lambda: _check_custom_main_mismatch(custom_main),
        "CustomMainSideEffect":
            lambda: _check_custom_main_side_effect(custom_main),
    }
    handler = cases.get(case_name)
    if handler is None:
        print("Unknown case: {}".format(case_name))
        return 1
    handler()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
