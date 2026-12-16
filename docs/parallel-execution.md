<a id="top"></a>
# Parallel test execution

**Contents**<br>
[Options and mode selection](#options-and-mode-selection)<br>
[Worker processes](#worker-processes)<br>
[Interrupting a run (Ctrl+C)](#interrupting-a-run-ctrlc)<br>
[Output fidelity](#output-fidelity)<br>
[Failures, timeouts and exit codes](#failures-timeouts-and-exit-codes)<br>
[Limits](#limits)<br>
[Security notes](#security-notes)<br>
[Limitations](#limitations)<br>

> Introduced in Catch2 X.Y.Z.

Catch2 can run the selected test cases of a test binary in parallel using
`--parallel <workers>`. The coordinator process runs each test case in a
worker, receives the test's reporter events and raw output, and replays them
into the real reporters and listeners in the original test order. The result
is serial output modulo timings.

The options are also listed in the [command line
reference](command-line.md#parallel-test-execution).


## Options and mode selection

```
--parallel <workers>
--parallel-timeout <seconds>
--parallel-mode <auto|processes|threads>
```

* `--parallel <workers>` selects the number of workers. The value must be
  between `1` and `1024`; `--parallel 1` uses the normal serial code path.
  Without `--parallel`, execution is unchanged.
* `--parallel-timeout <seconds>` sets a per test case timeout for process
  workers. `0` (the default) means no timeout.
* `--parallel-mode <auto|processes|threads>` selects how tests run. The
  default is `auto`.

The `auto` rule is:

* Worker threads are used only when the binary was built with both
  `CATCH_CONFIG_PARALLEL_THREADS` and `CATCH_CONFIG_THREAD_SAFE_ASSERTIONS`,
  no reporter or listener requests stdout/stderr capture, and
  `--parallel-timeout` is `0` or not set.
* Otherwise worker processes are used if the process backend is available.
  That is the case on Linux and macOS.
* Otherwise the run fails with a message explaining why parallel execution
  is unavailable.

Explicit modes report errors instead of falling back:

* `--parallel-mode processes` fails on platforms without the process backend.
* `--parallel-mode threads` requires both macros above, and rejects reporters
  or listeners that capture stdout/stderr (for example XML, JSON, JUnit,
  SonarQube or TeamCity), as well as `--parallel-timeout`.
* `--abort` and `--abortx` cannot be combined with `--parallel` greater than
  `1`.

These rejections print to stderr and exit with code `1`. Reporter-dependent
rejections (`--parallel-mode threads` with a capturing reporter in `threads` or
`auto` mode) keep the `Catch2 --parallel: ` prefix; the other option rejections
print their message without that prefix. In `auto` mode, when worker processes
are unavailable, `--parallel-timeout` prints
`--parallel-timeout requires worker processes, which are not supported on this
platform` if the thread backend is available and no reporter captures
stdout/stderr; a capturing reporter keeps the reporter-dependent rejection
above, and without the thread backend the general unsupported-platform message
is printed. For explicit `--parallel-mode threads` the `--parallel-timeout`
rejection takes precedence over the capturing-reporter rejection. Option
validation runs after reporter creation, the invalid-spec check and `--list-*`
but before the run starts, so no reporter output is emitted for rejected
options, and `-h`, `--libidentify`, listings, invalid test specs and reporter
construction errors behave as in a serial run even when parallel options are
present.

The effective worker count is `min(requested workers, selected test cases)`.
In process mode it is additionally capped by the open-file limit: about
`(RLIMIT_NOFILE - 32) / 3` workers, with at least one worker; Catch2 does not
raise the limit automatically. In thread mode there is no file descriptor cap.
With `-v high`, the coordinator prints `Running <T> test cases on <K> worker
processes` (or `worker threads`) to stderr before dispatching tests.


## Worker processes

Process mode re-executes the current test binary. The coordinator resolves
its own executable path and starts each worker with `posix_spawn` directly,
without a shell. The worker gets:

* the same arguments as the coordinator (the command line remembered from
  `Session::applyCommandLine`; if the session was configured programmatically
  without applying a command line, `argv[0]` falls back to the configured
  process name or the executable basename);
* the environment inherited from the coordinator, with the handshake variable
  `CATCH2_INTERNAL_PARALLEL_WORKER` added by the coordinator (the worker
  removes it after reading it);
* stdin connected to `/dev/null`, stdout and stderr connected to pipes read by
  the coordinator, and file descriptor 3 connected to a control socketpair;
* its own process group, so the coordinator can kill the worker and all of its
  children together;
* an empty signal mask. Signals that were ignored when the run started (for
  example under `nohup`) stay ignored.

The handshake environment variable is
`CATCH2_INTERNAL_PARALLEL_WORKER=1:<coordinator pid>`. A worker recognises
worker mode during `Session::runInternal`, checks the handshake version and
parent pid, then removes the variable from its environment, marks fd 3
`FD_CLOEXEC` and on Linux asks the kernel to send it `SIGKILL` if its parent
dies. A worker whose parent pid equals the handshake pid is a legitimate worker
even when that pid is `1`, so the test binary can be PID 1 (for example as a
container entrypoint). If the handshake pid differs from the parent pid and
either the handshake pid no longer exists or the worker was reparented to PID 1,
the process is an orphaned worker: it prints
`Catch2 --parallel: worker process is orphaned (its coordinator is no longer
running)` to stderr and exits with status `1` without running any tests. If the
handshake pid is alive but is not the worker's parent (for example user code
re-executes the binary before `Session::run`), the process clears the
parent-death signal and continues as a normal, non-worker run. Files that the
coordinator opened without `FD_CLOEXEC` are inherited by workers. The worker
sends a Hello message with its pid, test registry fingerprint and test count;
the coordinator answers with Welcome,
which carries the resolved execution configuration (RNG seed, warnings,
benchmark settings, path filters and reporter preferences) so programmatic
configuration also works. A registry fingerprint or test-count mismatch is a
fatal error.

User code that runs before `Session::run` (static initialization, work in
`main`, etc.) runs once per worker process, not once per test case. Each
worker runs many test cases sequentially in the same process, so it must not
be assumed that cross-test process-global state is fresh per test or shared
with the coordinator. Only `Session::run`'s test execution is coordinated.

## Interrupting a run (Ctrl+C)

Parallel runs handle `SIGINT`, `SIGTERM`, `SIGHUP`, `SIGQUIT` and `SIGPIPE` so
that an interrupted run cleans up its workers and reports the interruption
like a serial run. A signal that was ignored when the run started (for example
under `nohup`) stays ignored.

In process mode the signal handler kills every worker process group
immediately, even while the coordinator is blocked writing output. Once the
coordinator notices the signal, it stops dispatching and respawning tests,
kills and reaps the remaining workers, and if the next head-of-line test is in
flight, reports it with the same fatal error message that serial Catch2 uses
for that signal (for example `SIGINT - Terminal interrupt signal` or `SIGTERM
- Termination request signal`; for signals that serial Catch2 does not handle
itself, `SIGHUP - Hangup signal`, `SIGQUIT - Quit signal` and `SIGPIPE - Broken
pipe signal`), together with the raw output collected so far. Buffered results
of other tests are discarded. Reporters finish their output (XML, JSON and
JUnit documents stay well-formed and the console summary is printed) and the
coordinator then re-raises the signal and dies by it, so the exit status is
the same as in a serial run. Because the previous signal dispositions are
restored before reporters run, a second signal acts like the default
immediately.

Thread mode uses the same signal handling on platforms with the process
backend. On a signal, the coordinator stops handing out new tests, reports an
already started head-of-line test with the same signal message as a serial run
(for example `SIGINT - Terminal interrupt signal`), finishes reporter output
(the console summary is printed) and re-raises the signal so the process dies
by it. Running worker threads are not joined, because user test code cannot be
cancelled.

If the coordinator is killed with `SIGKILL`, which cannot be caught, Linux
workers die with it through the parent-death signal. On other platforms a busy
worker finishes its current test case first. A worker that is still waiting for
its Welcome message when the control channel closes exits with status `1`; an
idle worker that has finished the handshake and is waiting for the next `Run`
message sees the control channel close and exits with status `0` instead of
continuing the suite. A worker that starts after its coordinator is gone is
detected as an orphan at startup and exits with status `1` as described in
[Worker processes](#worker-processes).


## Output fidelity

The selected test cases are replayed in the original filtered, sorted and
sharded list order, regardless of the order in which workers finish. Reporter
and listener events match the serial run, including totals, parts, section
nesting, benchmark events and fatal-error events, with these differences:

* **Timings.** Output is equal modulo timings and timestamps. Reporter-local
  wall-clock timers (the XML test-case timer, TeamCity per-test milliseconds,
  and the JUnit suite timer/timestamp) measure coordinator replay time rather
  than actual test execution time. Section durations are recorded by the
  worker and replayed.
* **Raw output.** Uncaptured stdout/stderr of a test is collected by the
  coordinator and replayed as one block before that test's reporter events; it
  is not interleaved within the test. Reporters that request capture receive
  the captured stdout/stderr through `TestCaseStats` as usual.
* **Message sequence numbers.** `MessageInfo::sequence` values are carried
  through the record and replay, and are unique within a test, but they are
  assigned in the worker and are not necessarily the values a serial run would
  produce.
* **Random generators.** The worker receives the coordinator's resolved RNG
  seed, so generator sequences for a fixed seed match the serial run.
* **Benchmarks.** Benchmark samples and statistics are carried bit-for-bit,
  including non-finite values: for example `outlierVariance` is `NaN` when all
  samples are identical, and a parallel run prints it exactly as a serial run
  does. Section durations and configuration settings are still required to be
  finite.


## Failures, timeouts and exit codes

Process mode isolates failures to the affected worker:

* **Crashes.** If Catch2's fatal-condition handler in the worker catches a
  fatal signal (for example SIGSEGV or SIGABRT), the worker finishes its
  record first and the real fatal-error record is replayed. If the worker dies
  without a complete record (for example `_Exit` or `SIGKILL`), the coordinator
  kills the worker's process group, keeps any raw output received so far and
  synthesizes a failed test record with
  `Worker process crashed while running this test case: <exit status>`.
  A replacement worker is started if tests remain, and the run exits with
  code `42`; the coordinator itself does not die by the worker's signal.
* **Timeouts.** With `--parallel-timeout <seconds>`, a test running longer than
  the limit has its worker process group killed (including descendants), is
  reported as failed with
  `Test case timed out after <seconds> s (worker process killed)`, and the
  worker is replaced if tests remain. A timeout also results in exit code
  `42`.
* **Protocol and output errors.** The coordinator validates every frame and
  event. Invalid data kills the worker and reports
  `Worker process sent invalid data while running this test case: <detail>`.
  A test whose decoded event bytes plus raw stdout/stderr exceed the per-test
  limit is killed and reported as
  `Test case output exceeded the --parallel per-test limit of 256 MiB (worker
  process killed)`. Both are failed tests (exit code `42`).
* **Expected failures.** A crash or timeout of a test case tagged
  `[!mayfail]` or `[!shouldfail]` is always reported as a failure and
  produces exit code `42`, mirroring how serial Catch2 handles fatal
  errors in such tests.
* **Respawn.** A dead or timed-out worker is replaced while tests remain. An
  idle worker dying unexpectedly is also replaced; after as many idle deaths
  as worker slots the run fails with a fatal error.
* **Fatal errors.** Worker startup failure, a handshake timeout or invalid
  handshake, a registry fingerprint mismatch, a `WorkerError` (such as an
  exception escaping a test case), or an exhausted idle-death budget are
  fatal: the coordinator kills and reaps all workers, emits `testRunEnded`
  if a run had started, prints `Catch2 --parallel: <message>` to stderr and
  exits with code `1`. Invalid command-line parallel options (including
  `--abort` with parallel, unsupported platform or mode, or threads with
  capture or timeout) are rejected earlier during option validation, before
  any reporter output, with a message on stderr and exit code `1`. The
  premature-exit guard file is removed on a normal finish and left in place on
  a fatal parallel error or rejected options. Startup failure messages include
  up to 64 KiB of the worker's captured stdout and stderr.

Exit codes are the same as for a serial run: `0` for success, `42` when any
test failed (including synthesized crash, timeout, protocol or output-limit
failures), `1` for unspecified errors and fatal parallel errors, `2` for no
tests run, `3` for an unmatched test spec with `-w UnmatchedTestSpec`, `4` when
all tests were skipped, `5` for an invalid test spec, and `6` for an error
constructing a reporter.

In thread mode there is no crash isolation: a crash in a test kills the whole
process, as in a serial run. Timeouts and capture are not supported in thread
mode.


## Limits

Raw stdout and stderr pipes carry unframed bytes. The protocol and coordinator
limits are:

| Limit | Value |
| --- | --- |
| Protocol version | 1 |
| Frame header size | 8 bytes |
| Maximum frame payload | 1 MiB |
| Maximum logical message | 256 MiB |
| Maximum per-test record (event bytes + raw stdout + raw stderr) | 256 MiB |
| Completed-but-unreplayed records before dispatch pauses | 1 GiB |
| Worst-case coordinator memory | approximately 1 GiB + N × 256 MiB |
| Worker handshake deadline | 10 s |
| Shutdown grace period | 5 s |
| Worker startup output captured on failure | up to 64 KiB |
| Coordinator poll interval | at most 1 s |
| Maximum `--parallel` workers | 1024 |
| Worker count cap from `RLIMIT_NOFILE` | about `(RLIMIT_NOFILE - 32) / 3`, at least 1 |

A single logical message over 256 MiB and a test record over the per-test cap
are both classified as `OutputLimitExceeded`; other frame, decode and grammar
errors are protocol errors. The worst-case coordinator memory is reached only
by pathological tests; completed-but-unreplayed records above 1 GiB pause
dispatch without stopping in-flight tests. In thread mode the same 1 GiB
buffered-bytes budget bounds queued worker messages plus records waiting for
in-order replay; workers wait for budget before starting a new test, except that
the head-of-line test can always proceed so replay cannot deadlock.


## Security notes

Workers are spawned with `posix_spawn` using an executable path and argument
vector directly, never through a shell, so shell metacharacters in paths or
arguments are not interpreted. Workers run with the same user and inherited
environment and file descriptors as the coordinator. Parallel execution is not
a sandbox or a privilege boundary: test code in a worker can do anything the
test binary could do in-process, and files opened without `FD_CLOEXEC` are
inherited. The control protocol is internal and strict; malformed or oversized
worker data can only fail the affected test or the run and does not make the
coordinator execute it; the memory the coordinator uses for decoded data is
bounded by a constant factor of the wire byte limits.


## Limitations

* Worker processes are implemented only on Linux and macOS. Other platforms
  (including Windows) report that parallel execution is not supported unless
  the worker thread backend is built and selected.
* `--abort` and `--abortx` are rejected with `--parallel` greater than `1`.
* If the coordinator is killed with `SIGKILL`, Linux workers die with it via
  the parent-death signal. On other platforms a busy worker finishes its
  current test case first and then exits when its control channel closes; an
  idle worker whose control channel closes exits with status `0`. A worker
  that starts after the coordinator is gone detects the orphan at startup,
  prints a one-line diagnostic and exits with status `1` instead of running
  tests. Signals that can be caught are cleaned up as described in
  [Interrupting a run (Ctrl+C)](#interrupting-a-run-ctrlc).
* X94-style tests, which spawn sibling threads that use assertion macros
  concurrently, need `--parallel-mode processes` in builds that have the
  thread backend. The thread backend's thread-local context only covers the
  worker thread; sibling threads fall back to the process-wide context, which
  has no result capture bound in thread mode, so assertions from them abort
  the process.
* Thread mode has no stdout/stderr capture, no timeout and no crash isolation.
  Reporters or listeners that request capture are rejected, raw output from
  concurrent tests goes directly to the process streams and may interleave, and
  a crash terminates the whole run.
* Thread mode runs tests concurrently in one process, so global and static
  state in your tests is shared and must be thread-safe. Worker processes are
  separate address spaces.

See [thread safety](thread-safety.md#top) for the thread-safety requirements
and the `StringMaker` precision caveat.


---

[Home](Readme.md#top)
