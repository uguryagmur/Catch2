#!/usr/bin/env python3

#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)

# SPDX-License-Identifier: BSL-1.0

"""Common helpers for the parallel test scripts.

This module is intentionally limited to the Python standard library (Python
3.8+).
"""

import difflib
import os
import re
import subprocess
import tempfile
import time

_LINE_NUMBER_RE = re.compile(r'(\bline=")\d+(")')
_JSON_LINE_NUMBER_RE = re.compile(r'("line"\s*:\s*)\d+')
_SOURCE_LOCATION_RE = re.compile(
    r'(ParallelFixtureTests\.cpp|ParallelEventDumpListener\.cpp):\d+')
_SOURCE_PATH_RE = re.compile(
    r'[^\s"\'<>]*ParallelFixtureTests\.cpp')
_LISTENER_PATH_RE = re.compile(
    r'[^\s"\'<>]*ParallelEventDumpListener\.cpp')
_TIME_ATTR_RE = re.compile(r'(\btime=")[^"]*(")')
_DURATION_ATTR_RE = re.compile(r'(\bduration=)([\'"])[^\'"]*\2')
_TIMESTAMP_RE = re.compile(
    r'\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d+)?Z?')
_HUMAN_DURATION_RE = re.compile(
    r'(?<![\w.])\d+(?:\.\d+)?\s*(?:ns|us|ms|s)\b')
_HEX_RE = re.compile(r'\b0[xX][0-9a-fA-F]+\b')
_SINCE_EPOCH_RE = re.compile(r'\d+ .+ since epoch')
_SEED_RE = re.compile(r'(Randomness seeded to:\s*)\d+')

_DUMP_TIMING_KEYS = (
    r'(?:duration|estimated_duration|clock_resolution|clock_cost|'
    r'outlier_variance|sample\.\d+|'
    r'mean\.(?:point|lower_bound|upper_bound|confidence_interval)|'
    r'standard_deviation\.(?:point|lower_bound|upper_bound|'
    r'confidence_interval))'
)
_DUMP_TIMING_RE = re.compile(r'\b(' + _DUMP_TIMING_KEYS + r')=[^\s]+')
_DUMP_SEQUENCE_RE = re.compile(r'\s*info\.\d+\.sequence=(\d+)')
_DUMP_INFO_FIELD_RE = re.compile(
    r'\binfo\.(\d+)[._]([A-Za-z0-9_]+)='
    r'("(?:\\.|[^"])*"|[^\s]+)')
_EVENT_NAME_RE = re.compile(r'\bevent=([A-Za-z0-9_]+)')


def _line_info_signatures(line):
    """Return (sequence, payload-signature) pairs found in a dump line."""
    fields_by_index = {}
    for match in _DUMP_INFO_FIELD_RE.finditer(line):
        index = int(match.group(1))
        fields_by_index.setdefault(index, {})[match.group(2)] = match.group(3)
    result = []
    for index in sorted(fields_by_index):
        fields = dict(fields_by_index[index])
        sequence = fields.pop('sequence', None)
        if sequence is None or not sequence.isdigit():
            continue
        signature = tuple(sorted(fields.items()))
        result.append((int(sequence), signature))
    return result


def run(binary, args, env=None, timeout=30):
    """Run ``binary`` with ``args`` and return (returncode, stdout, stderr).

    If ``env`` is provided it is overlaid on the current environment.
    """
    cmd = [str(binary)] + [str(arg) for arg in args]
    run_env = None
    if env is not None:
        run_env = os.environ.copy()
        for key, value in env.items():
            run_env[str(key)] = str(value)
    # Own session/process group so that a timeout also kills grandchildren
    # that keep the output pipes open.
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding='utf-8',
        errors='replace',
        env=run_env,
        start_new_session=(os.name == 'posix'),
    )
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        _kill_group(proc)
        proc.communicate()
        raise
    return proc.returncode, out, err


def _kill_group(proc):
    try:
        if os.name == 'posix':
            import signal
            os.killpg(proc.pid, signal.SIGKILL)
        else:
            proc.kill()
    except (ProcessLookupError, PermissionError):
        pass


def wait_for_pidfile(directory, prefix, proc=None, timeout=15.0,
                     label='process'):
    """Wait until a pidfile with ``prefix`` exists in ``directory``.

    Raises AssertionError if ``proc`` exits first or the timeout expires.
    """
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            names = os.listdir(directory)
        except OSError:
            names = []
        if any(name.startswith(prefix) for name in names):
            return
        if proc is not None and proc.poll() is not None:
            try:
                out, err = proc.communicate(timeout=5)
            except Exception:
                out, err = '', ''
            raise AssertionError(
                '{} exited with code {} before writing a {}* pidfile\n'
                'stdout:\n{}\nstderr:\n{}'.format(
                    label, proc.returncode, prefix, out, err))
        time.sleep(0.02)
    if proc is not None:
        _kill_group(proc)
        try:
            out, err = proc.communicate(timeout=5)
        except Exception:
            out, err = '', ''
    else:
        out, err = '', ''
    raise AssertionError(
        '{} did not write a {}* pidfile within {} s\n'
        'stdout:\n{}\nstderr:\n{}'.format(
            label, prefix, timeout, out, err))


def normalize(text, reporter, mask_seed=False):
    """Normalize reporter output so that it is stable across runs."""
    text = text.replace('\r\n', '\n').replace('\r', '\n')

    # The compact reporter prints PASSED/FAILED in upper case on macOS
    # (see catch_reporter_compact.cpp), like tools/scripts/approvalTests.py.
    if reporter == 'compact':
        text = text.replace(': FAILED', ': failed')
        text = text.replace(': PASSED', ': passed')

    text = _SOURCE_PATH_RE.sub(
        'tests/ParallelTests/ParallelFixtureTests.cpp', text)
    text = _LISTENER_PATH_RE.sub(
        'tests/ParallelTests/ParallelEventDumpListener.cpp', text)

    # Masks line numbers in plain, XML and JSON reporter output.
    text = _SOURCE_LOCATION_RE.sub(r'\1:<line>', text)
    text = _LINE_NUMBER_RE.sub(r'\1<line>\2', text)
    text = _JSON_LINE_NUMBER_RE.sub(r'\1<line>', text)

    # Masks durations and timestamps.
    text = _TIME_ATTR_RE.sub(r'\1<duration>\2', text)
    text = _DURATION_ATTR_RE.sub(r'\1\2<duration>\2', text)
    text = _TIMESTAMP_RE.sub('<timestamp>', text)
    text = _HUMAN_DURATION_RE.sub('<duration>', text)
    text = _SINCE_EPOCH_RE.sub('{since-epoch-report}', text)

    # Masks hex addresses.
    text = _HEX_RE.sub('0x<hex digits>', text)

    text = re.sub(r'(Catch2 v|catch2-version["=: ]+\\?")\d+\.\d+\.\d+', r'\1<version>', text)

    if mask_seed:
        text = _SEED_RE.sub(r'\1<seed>', text)

    return text


def dump_events(binary, args, env=None, timeout=60, expected_rc=0):
    """Run ``binary`` and return the normalized event-dump lines.

    Durations/benchmark timings are masked, message sequence values are dropped
    after asserting that they are unique within each test case.  A different
    exit code or unexpected stderr output is reported as an assertion failure.
    """
    fd, path = tempfile.mkstemp(prefix='catch2-events-', suffix='.txt')
    os.close(fd)
    merged_env = {}
    if env is not None:
        merged_env.update(env)
    merged_env['CATCH_PARALLEL_EVENT_DUMP'] = path
    try:
        rc, stdout, stderr = run(
            binary, args, env=merged_env, timeout=timeout)
        if rc != expected_rc:
            raise AssertionError(
                'Event dump command {} exited {}, expected {}\n'
                'stdout:\n{}\nstderr:\n{}'.format(
                    args, rc, expected_rc, stdout, stderr))
        if stderr:
            raise AssertionError(
                'Event dump command {} wrote to stderr:\n{}'.format(
                    args, stderr))
        with open(path, 'r', encoding='utf-8', errors='replace') as handle:
            raw_lines = [line.rstrip('\n') for line in handle]
    finally:
        try:
            os.remove(path)
        except OSError:
            pass

    result = []
    seen_sequences = {}
    current_test = None
    for line in raw_lines:
        if not line:
            continue
        event_match = _EVENT_NAME_RE.search(line)
        event_name = event_match.group(1) if event_match else ''
        if event_name == 'testCaseStarting':
            seen_sequences = {}
            current_test = line
        for sequence, signature in _line_info_signatures(line):
            previous = seen_sequences.get(sequence)
            if previous is not None and previous != signature:
                raise AssertionError(
                    'Duplicate message sequence {} with different payload '
                    'within test {}'.format(sequence, current_test))
            seen_sequences[sequence] = signature

        normalized = _DUMP_TIMING_RE.sub(
            lambda match: match.group(1) + '=<duration>', line)
        normalized = _DUMP_SEQUENCE_RE.sub('', normalized)
        result.append(normalized)

        if event_name == 'testCaseEnded':
            seen_sequences = {}
            current_test = None
    return result


def assert_equal(actual, expected, label):
    """Compare two strings or line sequences, printing a unified diff."""
    if actual == expected:
        return
    if isinstance(actual, str):
        actual_lines = actual.splitlines()
    else:
        actual_lines = list(actual)
    if isinstance(expected, str):
        expected_lines = expected.splitlines()
    else:
        expected_lines = list(expected)

    diff = '\n'.join(
        difflib.unified_diff(
            expected_lines,
            actual_lines,
            fromfile=label + ' (expected)',
            tofile=label + ' (actual)',
            lineterm='',
        ))
    print('Assertion failed: {}'.format(label))
    if diff:
        print(diff)
    raise AssertionError(label)


def _pid_alive(pid):
    proc_stat = '/proc/{}/stat'.format(pid)
    if os.path.isdir('/proc') and os.path.exists(proc_stat):
        try:
            with open(proc_stat, 'r', encoding='utf-8',
                      errors='replace') as handle:
                stat = handle.read()
            rest = stat.rsplit(')', 1)[-1].strip().split()
            if rest and rest[0] == 'Z':
                return False
        except OSError:
            pass
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False
    return True


def _recorded_pids(directory):
    if not directory or not os.path.isdir(directory):
        return []
    pids = set()
    for name in os.listdir(directory):
        path = os.path.join(directory, name)
        if not os.path.isfile(path):
            continue
        pid = None
        try:
            with open(path, 'r', encoding='utf-8',
                      errors='replace') as handle:
                content = handle.read().strip()
            if content.isdigit():
                pid = int(content)
        except OSError:
            pass
        if pid is None:
            match = re.search(r'-(\d+)$', name)
            if match:
                pid = int(match.group(1))
        if pid is not None:
            pids.add(pid)
    return sorted(pids)


def pids_alive(directory):
    """Return the sorted pids still alive that were recorded in ``directory``."""
    return [pid for pid in _recorded_pids(directory) if _pid_alive(pid)]


def kill_recorded_processes(directory):
    """Best-effort SIGKILL of all pids and process groups in ``directory``."""
    for pid in _recorded_pids(directory):
        if os.name == 'posix':
            import signal
            for kill_func, arg in ((os.killpg, pid), (os.kill, pid)):
                try:
                    kill_func(arg, signal.SIGKILL)
                except (ProcessLookupError, PermissionError, OSError):
                    pass
        else:
            try:
                os.kill(pid, 9)
            except OSError:
                pass


def _append_sanitizer_option(existing, option):
    return (existing + ':' if existing else '') + option


def crash_signal_env(extra_env=None):
    """Return an environment overlay for tests that deliberately crash.

    Sanitizers are asked not to take over SIGSEGV and, for TSan, not to report
    async-signal-unsafe calls made by Catch2's fatal error handler.
    """
    env = {}
    asan = os.environ.get('ASAN_OPTIONS', '')
    if 'handle_segv=' not in asan:
        env['ASAN_OPTIONS'] = _append_sanitizer_option(
            asan, 'handle_segv=0')
    tsan = os.environ.get('TSAN_OPTIONS', '')
    updated_tsan = tsan
    if 'handle_segv=' not in updated_tsan:
        updated_tsan = _append_sanitizer_option(
            updated_tsan, 'handle_segv=0')
    if 'report_signal_unsafe=' not in updated_tsan:
        updated_tsan = _append_sanitizer_option(
            updated_tsan, 'report_signal_unsafe=0')
    if updated_tsan != tsan:
        env['TSAN_OPTIONS'] = updated_tsan
    if extra_env:
        env.update(extra_env)
    return env
