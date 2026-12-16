#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Protocol abuse tests for `--parallel` process workers.

Usage:
    testParallelProtocolAbuse.py <ParallelMaliciousTests> <outdir> <case>

Cases: GarbageHeader, BadLength, VersionTwo, ReservedNonzero,
TruncatedPayloadExit, ForgedTestEnd, UnbalancedSectionEnded,
WrongDirectionWelcome, HugeLogicalMessage, ClosedChannel.
"""

import os
import re
import sys
import time
import xml.etree.ElementTree as ET

import parallel_test_common as common

MALICIOUS_ENV = {"CATCH_PARALLEL_FIXTURE_MALICIOUS": "1"}

CRASHED_PREFIX = "Worker process crashed while running this test case"
INVALID_PREFIX = (
    "Worker process sent invalid data while running this test case")
OUTPUT_LIMIT_TEXT = (
    "Test case output exceeded the --parallel per-test limit of 256 MiB")

CASES = {
    "GarbageHeader": {
        "test": "malicious: garbage header",
        "must_contain": [
            INVALID_PREFIX + ": unsupported frame version",
        ],
    },
    "BadLength": {
        "test": "malicious: length 0xFFFFFFFF",
        "must_contain": [
            INVALID_PREFIX + ": frame payload length exceeds maximum",
        ],
    },
    "VersionTwo": {
        "test": "malicious: version 2",
        "must_contain": [
            INVALID_PREFIX + ": unsupported frame version",
        ],
    },
    "ReservedNonzero": {
        "test": "malicious: reserved nonzero",
        "must_contain": [
            INVALID_PREFIX + ": nonzero reserved frame header byte",
        ],
    },
    "TruncatedPayloadExit": {
        "test": "malicious: truncated payload then exit",
        "must_contain": [
            CRASHED_PREFIX,
        ],
        "must_contain_one_of": [
            "exited with code",
            "killed by signal",
        ],
    },
    "ForgedTestEnd": {
        "test": "malicious: forged TestEnd wrong index",
        "must_contain": [
            INVALID_PREFIX + ": TestEnd registry index mismatch",
        ],
    },
    "UnbalancedSectionEnded": {
        "test": "malicious: unbalanced SectionEnded",
        "must_contain": [
            INVALID_PREFIX + ": unbalanced SectionEnded",
        ],
    },
    "WrongDirectionWelcome": {
        "test": "malicious: parent to child Welcome",
        "must_contain": [
            INVALID_PREFIX + ": unexpected control message during test",
        ],
    },
    "HugeLogicalMessage": {
        "test": "malicious: 300 MiB logical message",
        "must_contain": [
            OUTPUT_LIMIT_TEXT,
        ],
        "must_not_contain": [
            "sent invalid data",
        ],
    },
    "ClosedChannel": {
        "test": "malicious: close control fd",
        "must_contain": [
            CRASHED_PREFIX,
        ],
        "must_contain_one_of": [
            "exited with code",
            "killed by signal",
        ],
    },
}


def _passing_test_names(binary):
    rc, out, err = common.run(
        binary,
        [
            "--list-tests",
            "[passing]",
            "--colour-mode",
            "none",
            "-r",
            "xml",
        ],
        timeout=60,
    )
    if rc != 0:
        raise AssertionError(
            "Listing [passing] tests exited {}\nstdout:\n{}\nstderr:\n{}"
            .format(rc, out, err))
    root = ET.fromstring(out)
    names = [elem.text for elem in root.findall("./TestCase/Name")]
    if not names:
        raise AssertionError("No [passing] tests were listed\n" + out)
    return names


def _run_case(binary, case_name, spec):
    args = [
        "[passing]," + spec["test"],
        "--parallel",
        "2",
        "--parallel-mode",
        "processes",
        "--colour-mode",
        "none",
        "-s",
        "--rng-seed",
        "1",
    ]
    start = time.monotonic()
    rc, out, err = common.run(
        binary, args, env=MALICIOUS_ENV, timeout=60)
    elapsed = time.monotonic() - start
    combined = out + err
    normalized = re.sub(r"\s+", " ", combined)

    if rc < 0:
        raise AssertionError(
            "{}: parent was killed by signal {}\nstdout:\n{}\nstderr:\n{}"
            .format(case_name, -rc, out, err))
    if rc != 42:
        raise AssertionError(
            "{}: run exited {}, expected 42\nstdout:\n{}\nstderr:\n{}"
            .format(case_name, rc, out, err))
    if elapsed >= 30:
        raise AssertionError(
            "{}: run took {:.1f} s, expected < 30 s".format(
                case_name, elapsed))

    for fragment in spec.get("must_contain", []):
        if fragment not in normalized:
            raise AssertionError(
                "{}: output did not contain {!r}\nstdout:\n{}\nstderr:\n{}"
                .format(case_name, fragment, out, err))
    one_of = spec.get("must_contain_one_of")
    if one_of and not any(fragment in normalized for fragment in one_of):
        raise AssertionError(
            "{}: output did not contain any of {!r}\nstdout:\n{}\nstderr:\n{}"
            .format(case_name, one_of, out, err))
    for fragment in spec.get("must_not_contain", []):
        if fragment in normalized:
            raise AssertionError(
                "{}: output unexpectedly contained {!r}\nstdout:\n{}\n"
                "stderr:\n{}".format(case_name, fragment, out, err))

    if spec["test"] not in normalized:
        raise AssertionError(
            "{}: malicious test {!r} was not reported\nstdout:\n{}\n"
            "stderr:\n{}".format(case_name, spec["test"], out, err))
    for passing in _passing_test_names(binary):
        if passing not in normalized:
            raise AssertionError(
                "{}: [passing] test {!r} was not reported\nstdout:\n{}\n"
                "stderr:\n{}".format(case_name, passing, out, err))


def main(argv):
    if len(argv) != 3:
        print(
            "Usage: {} <ParallelMaliciousTests> <outdir> <case>".format(
                sys.argv[0]))
        return 1
    binary = os.path.abspath(argv[0])
    # argv[1] is outdir, accepted for consistency with the other scripts.
    case_name = argv[2]

    spec = CASES.get(case_name)
    if spec is None:
        print("Unknown case: {}".format(case_name))
        return 1
    _run_case(binary, case_name, spec)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
