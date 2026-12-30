# Zero Hour x64 replay recording

The game thread creates the RPL3 container and encodes every command with the
existing replay codec. During command recording, a single writer borrows the
same binary update stream used by the local file backend. It receives copied
bytes in FIFO order. It never owns the game file, reads game objects or opens
another handle. The game thread keeps the logical append position within the
signed 32-bit file limit.

Each command-bearing tick requests a CRT flush. A large tick can occupy
multiple entries, with its flush attached to the last entry. The writer holds
up to 1,024 entries in a shared 512 KiB byte ring. Small ticks consume only
the bytes they submit. A producer buffer and a consumer wrap buffer use
8 KiB apiece. An entry that wraps still issues a single write.

At 30 command-bearing ticks per second and at most 512 bytes per tick, this
covers just over 34 seconds of writer delay. The byte budget fills sooner
with larger ticks. When either budget fills, the producer waits until enough
space is released or the writer fails. The writer retains the current entry
until both its write and any requested flush have completed.

## Completion and durability

A tick can now finish before its flush completes. A crash can lose queued
data, including the current assembly buffer. The in-progress container keeps
the invalid payload length until successful finalization. CRT flushing does
not guarantee physical persistence through power loss.

Before any header patch, the game thread drains and joins the writer and
checks the stream position. Subsequent commands on that recording use the
synchronous path. Reset and teardown also join before closing the file.
Short writes, stream errors, failed flushes and position mismatches make the
recording ineligible for finalization and archival. Normal stop retains the
existing checksum scan, compatibility fields and incomplete-file cleanup.

## Verification

Set `RTS_REPLAY_SYNC_WRITES=1` in a test process for the synchronous reference.
Unsupported file backends and failure to start a writer also select synchronous
recording before command admission. Run `core_native_replay_writer_tests` for
queue pressure, ordered output, cursor bounds, failure and stream handoff.
Compare a completed game and playback on the same build with matching map,
seed and settings. Check the recorded command bytes and simulation CRCs
separately from wall-clock timestamps in the header. Include stop and final
flush latency in timing comparisons.

## Recording stalls

On x64, set `RTS_PRODUCER_CPU_PHASE_DIR` to an existing, writable directory.
Leave `RTS_FRAME_TIMING_DIR` and `RTS_RENDER_OWNER_TIMING_DIR` unset for
this check. The producer keeps the latest 65,536 timing records in memory
and exports the CSV when the main loop exits normally. Detailed sessions
still use `RTS_FRAME_TIMING_DIR` when the independent directory is unset.
Check the footer for overwritten records and clock errors. When any scopes
last at least 10 ms, the producer also exports the latest 4,096 such scopes
in a separate `producer-slow` CSV. Use sequence numbers to match those rows
with the detailed trace. The two files can contain the same samples.

A `recorder_queued_flush` row confirms that the writer started and measures
submission on the game thread. A `recorder_sync_flush` row measures a direct
flush. A `recorder_queue_full_wait` row records a producer wait for an entry
or enough payload bytes, including when a large tick is split. These timings exclude concurrent
disk work. `recorder_writer_drain` includes the final join and position check.
`recorder_stop` also includes finalization and any archival work.

Use QPC begin and end values to correlate rows with presentation gaps.
Parent scopes include child scopes. Multiple rendered frames can share a
logic frame number. `fixture_runners` covers benchmark updates, and
`frame_tail` includes the detailed timing export if enabled. Thread CPU
time is coarse and can be zero for short intervals.

For gaps inside `logic_mutable_island`, compare `sleepy_updates` (including
physics, horde and spatial preparation), `ai_pathfinding`, `ai_planning`,
`ai_players` and `build_assistant`. Path batches measure synchronous execution
including waits. `path_zone_rebuild` covers the full zone recalculation.
`model_file_load`, `texture_cache_miss` and `texture_prepare_wait` measure
producer-side work only. A file load includes parsing and may be a failed
lookup. `model_parse` covers the open file from chunk traversal through close,
including nested texture requests. `texture_source` measures synchronous source
selection and setup. `texture_decode` measures producer mip preparation and
`texture_commit` includes native publication or fallback and staging cleanup.
`texture_convert` measures CPU format conversion and upload layout preparation.
`texture_publish` covers the native apply call, including waits. Neither interval
measures GPU execution or worker decode time. Both are nested in `texture_commit`.
Avoid summing nested intervals.
`pool_growth` measures overflow allocation after acquiring the lock.
For named asset operations lasting at least 0.25 ms, the latest 2,048 names
are saved in `producer-assets-*.csv` at exit. Match the file suffix and join
on `sequence`. The footer counts overwritten names and each row marks path
truncation. Double quotes and line breaks are replaced with underscores.
