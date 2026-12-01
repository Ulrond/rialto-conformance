# Pre-upgrade regression audit

Scope: [#124](https://github.com/Ulrond/rialto-conformance/issues/124), before
the version upgrade tracked in [#89](https://github.com/Ulrond/rialto-conformance/issues/89).
This is a focused lifecycle/flush audit, not a declaration that all upstream
fixes, vendor platforms or the future PipeWire backend are covered.

## Pinned baseline

Recorded on 2026-12-01 in an isolated x86_64 Ubuntu 22.04 container:

| Component | Revision |
| --- | --- |
| Conformance before this change | `ca495e9896f073744b2f1d673f8ea9d2ae649db6` |
| Rialto `v0.24.0` | `5e17bf7c7a5128f6875d65901b84bc5d4ec44782` |
| rialto-gstreamer `v0.22.0` | `97aeaa63984ef2fd4f53a0eea50f8877913b4209` |
| ut-core `5.1.0` | `571c079f741ca3ae40d5e030b22c6976582ca8ac` |
| GStreamer | `1.20.3` |
| `framework.lock` SHA-256 | `62e7fa72c2a8c139c9ed6d9c3cd965cca9cdae2f2a465875db50e8e8a602a71c` |

`framework.lock` is unchanged. The existing ARM build was not replaced: all
builds, dependency checkouts and results used a separate Git worktree. Containers
had four CPUs, an 8 GiB memory limit, private IPC/network namespaces and no host
device mounts or published ports.

## What changed

- `L1MediaFeedObservationTests.FlushWaitsConsumeNotificationsPerSource` is a
  **harness self-check**, not additional Rialto requirement coverage. It checks
  queued repeated notifications, source isolation, exhaustion and a later
  notification after exhaustion. The former set retained a notification forever
  and coalesced multiple callbacks for one source. The observer now counts pending
  callbacks and consumes one per successful wait.
- Feeder-backed pipelines now use `bindFeedingPipeline()` and its managed owner.
  Deletion first waits for an in-flight feeding callback and detaches the raw
  pipeline reference, then destroys the pipeline. This also applies on setup
  failure and fatal assertions, not only explicit `reset()` calls. All existing
  feeder ownership sites use the same helper; media assertions are unchanged.
- `L4PipelineAuxDataPathTests.RepeatedFlushesNotifyAndRecoverThroughSeek` waits
  for three successive completed flushes, then rewinds/seeks, requires newly
  accepted media and advancing public position, and checks for playback failure.
  Position reads are polled because backend readiness is asynchronous.
- `L4PipelineTransportDataPathTests.FreshPipelinesPlayAfterRepeatedTeardown`
  plays, pauses, stops and destroys three pipelines in one application session.
  Each cycle has a fresh client, so an earlier PLAYING/PAUSED observation cannot
  satisfy the next cycle. This is bounded recreation coverage, not a leak,
  reconnection or long-duration stress test. It retains the existing synchronous
  stop contract rather than inventing a guaranteed STOPPED notification.

The [matrix](matrix.yaml) associates the new external cases with existing
requirements; it does not add requirement rows or increase requirement coverage
merely because more cases exercise them.

## Upstream trigger-to-case mapping

The tag comparisons contained 31 Rialto and 11 rialto-gstreamer commits. The
following selected changes motivated this audit. Inclusion in that range does
not prove that the pinned version exhibits a bug: introduction revisions and
old-fail/new-pass reproduction remain unverified unless explicitly stated.
There is no evidence that this suite originally discovered these upstream bugs.

| Upstream change | Trigger and existing observation | Added evidence / remaining gap |
| --- | --- | --- |
| [rdkcentral/rialto#583](https://github.com/rdkcentral/rialto/pull/583), `611895ad7edc4a4ac965e420eb19a209a6533881` | Additional GST segment after back-to-back flush calls. The upstream unit test queues two reset positions with audio/video sources and inspects segment flags/counts. Existing `FlushEmitsSourceFlushed` covered only one callback. | Repeated **completed**, audio-only flushes and public recovery are now tested. They do **not** reproduce queued overlapping resets, inspect internal segments or prove this exact fix. Retain the upstream unit test and add an A/V overlapping-reset reproduction before claiming exact coverage. |
| [rdkcentral/rialto#599](https://github.com/rdkcentral/rialto/pull/599), `2aa376ad675d638bf8bcac3a8e0380a0a609e833` | Audio codec change with the same caps. `SwitchSourceAcceptsNewAudioSource` asserts acceptance of a replacement source description, not post-switch playback. | Deferred: a media fixture that changes codec configuration while retaining caps, then proves accepted data and output progress. The existing acceptance assertion must not be presented as coverage of this fix. |
| [rdkcentral/rialto#595](https://github.com/rdkcentral/rialto/pull/595), `e9385328a8750890adb48157ea28c7b282d15215` | New server Suspended state. | Deferred to the upgrade: map the new state/API and assert suspend/resume with media recovery. Pipeline teardown/recreation is not suspend/resume. |
| [rdkcentral/rialto#643](https://github.com/rdkcentral/rialto/pull/643), `7462419af1921d0ed40e25d261d55cc1380c4a60` | Client reconnects to a recently restarted server without detecting replacement or reallocating resources. | Deferred: controlled server replacement and observation of recovered client/resources. Fresh pipelines on one still-running server do not reproduce the restart race. |
| [rdkcentral/rialto#512](https://github.com/rdkcentral/rialto/pull/512), `7d7642c47658ee3cd20396e0026bc34c8e3c50c7` | Concurrent ServiceCtx teardown and preloaded session-server reconnection. | Deferred: deterministic concurrent teardown/reconnect scheduling in implementation tests, plus an external recovery check where controllable. Sequential recreation is only a safety check. |

Persistent licences, provisioned DRM, vendor decoders, shared-memory/resource
accounting, sanitiser/race checks and PipeWire/Binder/HAL path proof remain
separate gates. ARM reachability is not ARM test evidence.

## Execution and evidence

The first unchanged run used the existing engineer loop:

```sh
docker build -t rialto-conformance-env .
# In the isolated container, with this worktree as the working directory:
./docker/run-in-container.sh
```

For subsequent runs, reuse the compiled/package output and preserve reports
outside the disposable container. In a fresh container with the worktree mounted
at the same path:

```sh
set -euo pipefail
root="$PWD"
prefix="$root/framework/.native-install"
stage="$root/build/dist/stage"
evidence="$root/build/evidence/<run-label>"
mkdir -p "$evidence"
export RIALTO_SINKS_RANK=1
export GST_PLUGIN_FEATURE_RANK="fakevideosink:MAX,fakeaudiosink:MAX"
LD_LIBRARY_PATH="$root/build/bin:$prefix/lib" \
    GST_PLUGIN_PATH="$prefix/lib/gstreamer-1.0" ./docker/verify-render.sh
RIALTO_PREFIX="$prefix" "$stage/launch-target.sh"
. "$stage/target-env.sh"
RIALTO_CONFORMANCE_TIER=core RIALTO_CONFORMANCE_SCOPE=full \
    "$stage/rialto_conformance" -a -l "$evidence/" -p profiles/hfp.linux.yaml
```

Use the existing image entrypoint's `LOCAL_USER_ID`, `LOCAL_GROUP_ID`,
`LOCAL_USER_NAME` and `LOCAL_START_DIR` for the mapped user. Mount the worktree
read/write and its parent worktree's Git metadata read-only, at their existing
paths. Let disposal of the private container clean up its remaining processes;
do not apply process-name cleanup to a shared host.

Targeted runs use ut-core's console selection (`-c` instead of `-a`): select the
named suite, select the named case, move up and quit. On this build the new cases
were suite/case `12/1`, `22/5` and `23/2`; list them again after changes rather
than assuming numeric indices remain stable. `GTEST_FILTER` is not a reliable
selector here because ut-core overwrites it.

Inspect the xUnit contents and expected case names/counts, not just shell exit
status: the suite's current entry point does not propagate assertion failures.
An interrupted run may produce no final xUnit report.

### Failures retained during development

The first unchanged full run terminated with SIGSEGV after 104 passes and five
skips, while `RenderFrameSucceedsOnceLoaded` was active. An unchanged repeat
completed all 121 cases: 116 passed, five skipped, no failures.

The initial changed full run also aborted, and an immediate position read after
the new seek returned false. The new recovery case now waits for a successful,
non-negative position read before requiring progress; it still fails if either
condition does not become observable within the existing five-second deadline.

A diagnostic full run caught the teardown crash in the existing render-frame
case: the main thread was resetting `MediaPipelineIpc` and joining its event
thread while that thread's feeder callback entered
`MediaPipeline::handleHaveData()` and dereferenced the already-reset IPC member.
This is the evidence for quiescing feeding **before** entering pipeline
destruction. Merely keeping the client alive or declaring it before the pipeline
does not prevent the concurrent call.

These attempts are not successful suite runs. The debugger itself returned zero
after catching SIGSEGV, reinforcing the need to inspect actual results rather
than treating a wrapper/debugger exit status as conformance evidence.

After the clean rebuild, one full attempt stalled in the existing MSE
`StreamCollectionTriggersAllSourcesAttached` case before reaching the changed
L4 feeder cases. It was terminated by its exact container-local PID after more
than four minutes (exit 143). This separate hang is unresolved; subsequent
successful runs do not establish that it has been fixed. Later validation runs
were bounded at 180 seconds, with a ten-second forced-termination grace period.
The hang is tracked separately in
[#125](https://github.com/Ulrond/rialto-conformance/issues/125).

### Verified results after restoring the fixed observer

| Run | Cases | Passed | Skipped | Failed |
| --- | ---: | ---: | ---: | ---: |
| Unchanged pinned baseline repeat | 121 | 116 | 5 | 0 |
| Each new case selected independently | 1 each | 1 each | 0 | 0 |
| Fixed full gate (`fixed-repeat`) | 124 | 119 | 5 | 0 |
| Final rebuilt full gate (`final-full`) | 124 | 119 | 5 | 0 |
| Final full repeat (`final-repeat`) | 124 | 119 | 5 | 0 |

All three new cases appear as executed/passed in each successful full report.
The skipped case identities match the baseline exactly: AV1 capability,
Widevine, PlayReady, the capability-gated WebAudio state-machine case and the
EXTENDED memory-usage case. No existing assertion or capability gate was
weakened to obtain these results.

As a negative control, temporarily restoring the former observer's latched,
coalescing behaviour caused
`FlushWaitsConsumeNotificationsPerSource` to fail at all three exhausted-wait
assertions. The fixed observer was restored and rebuilt before both final full
runs. This proves detection of the harness bug; it does not prove an
old-Rialto-fails/new-Rialto-passes reproduction of an upstream fix.

Evidence is retained under the ignored `build/evidence/` directory, including
run logs, xUnit, dependency/pin hashes and executable hashes. Raw build output
and machine-specific configuration are not committed.
