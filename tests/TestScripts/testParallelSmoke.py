#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Session-level smoke tests for `--parallel` process workers.

Usage:
    testParallelSmoke.py <ParallelFixtures> <outdir> <case>

Cases: Basic, Passing, ParallelOne, Abort, ListBeforeValidation.
"""

import os
import sys

import parallel_test_common as common

DETERMINISTIC_ARGS = [
    "--order", "lex",
    "--rng-seed", "1",
    "--colour-mode", "none",
]

ABORT_MESSAGE = (
    "--abort/--abortx cannot be combined with --parallel greater than 1")


def _combine_streams(stdout, stderr):
    if not stderr:
        return stdout
    if not stdout:
        return "--- stderr ---\n" + stderr
    return stdout + "\n--- stderr ---\n" + stderr


def _case_basic(binary):
    base = ["[fixture]"] + DETERMINISTIC_ARGS
    serial_args = base + ["-r", "xml"]
    parallel_args = (
        ["[fixture]", "--parallel", "2", "--parallel-mode", "processes"]
        + DETERMINISTIC_ARGS + ["-r", "xml"])
    rc_serial, out_serial, err_serial = common.run(
        binary, serial_args, timeout=180)
    rc_parallel, out_parallel, err_parallel = common.run(
        binary, parallel_args, timeout=180)
    if rc_serial != 42:
        raise AssertionError(
            "Serial reference exited {}, expected 42\nstderr:\n{}".format(
                rc_serial, err_serial))
    if rc_parallel != 42:
        raise AssertionError(
            "Parallel run exited {}, expected 42\nstdout:\n{}\nstderr:\n{}"
            .format(rc_parallel, out_parallel, err_parallel))
    common.assert_equal(
        common.normalize(
            _combine_streams(out_parallel, err_parallel), "xml"),
        common.normalize(_combine_streams(out_serial, err_serial), "xml"),
        "Basic xml output")


def _case_passing(binary):
    rc, out, err = common.run(
        binary,
        ["[passing]", "--parallel", "3", "--parallel-mode", "processes"],
        timeout=180)
    if rc != 0:
        raise AssertionError(
            "Parallel passing run exited {}, expected 0\nstdout:\n{}\n"
            "stderr:\n{}".format(rc, out, err))


def _case_parallel_one(binary):
    base = ["[fixture]"] + DETERMINISTIC_ARGS
    parallel_args = (
        ["[fixture]", "--parallel", "1", "--parallel-mode", "processes"]
        + DETERMINISTIC_ARGS)
    rc_serial, out_serial, err_serial = common.run(
        binary, base, timeout=180)
    rc_parallel, out_parallel, err_parallel = common.run(
        binary, parallel_args, timeout=180)
    if rc_serial != 42:
        raise AssertionError(
            "Serial reference exited {}, expected 42\nstderr:\n{}".format(
                rc_serial, err_serial))
    if rc_parallel != 42:
        raise AssertionError(
            "Parallel one exited {}, expected 42\nstdout:\n{}\n"
            "stderr:\n{}".format(rc_parallel, out_parallel, err_parallel))
    common.assert_equal(
        common.normalize(
            _combine_streams(out_parallel, err_parallel), "console"),
        common.normalize(_combine_streams(out_serial, err_serial), "console"),
        "ParallelOne output")


def _case_abort(binary):
    args = ["[fixture]", "-x", "1", "--parallel", "2",
            "--parallel-mode", "processes"]
    rc, out, err = common.run(binary, args, timeout=60)
    if rc != 1:
        raise AssertionError(
            "Abort run returned {}, expected 1\nstdout:\n{}\nstderr:\n{}"
            .format(rc, out, err))
    if out != "":
        raise AssertionError(
            "Abort run printed to stdout:\n{}".format(out))
    if ABORT_MESSAGE not in err:
        raise AssertionError(
            "Abort stderr did not contain {!r}\nstderr:\n{}".format(
                ABORT_MESSAGE, err))


def _case_list_before_validation(binary):
    list_base = [
        "--list-tests",
        "--order", "lex",
        "--rng-seed", "1",
        "--colour-mode", "none",
    ]
    rc_ref, out_ref, err_ref = common.run(binary, list_base, timeout=60)
    rc_list, out_list, err_list = common.run(
        binary,
        ["--list-tests", "-x", "2", "--parallel", "2",
         "--parallel-mode", "processes"]
        + ["--order", "lex", "--rng-seed", "1", "--colour-mode", "none"],
        timeout=60)
    if rc_ref != 0:
        raise AssertionError(
            "Reference list exited {}\nstderr:\n{}".format(rc_ref, err_ref))
    if rc_list != 0:
        raise AssertionError(
            "Parallel list exited {}\nstderr:\n{}".format(rc_list, err_list))
    common.assert_equal(
        common.normalize(out_list, "console"),
        common.normalize(out_ref, "console"),
        "ListBeforeValidation list output")

    rc_invalid, out_invalid, err_invalid = common.run(
        binary,
        ["[aa,a]", "-x", "2", "--parallel", "2",
         "--parallel-mode", "processes"],
        timeout=60)
    if rc_invalid != 5:
        raise AssertionError(
            "Invalid spec with parallel options exited {}, expected 5\n"
            "stdout:\n{}\nstderr:\n{}".format(
                rc_invalid, out_invalid, err_invalid))


def main(argv):
    if len(argv) != 3:
        print("Usage: {} <ParallelFixtures> <outdir> <case>".format(
            sys.argv[0]))
        return 1
    binary = os.path.abspath(argv[0])
    # argv[1] is outdir, accepted for consistency with the other scripts.
    case_name = argv[2]

    if case_name == "Basic":
        _case_basic(binary)
    elif case_name == "Passing":
        _case_passing(binary)
    elif case_name == "ParallelOne":
        _case_parallel_one(binary)
    elif case_name == "Abort":
        _case_abort(binary)
    elif case_name == "ListBeforeValidation":
        _case_list_before_validation(binary)
    else:
        print("Unknown case: {}".format(case_name))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
