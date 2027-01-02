# tlvdemux

English | [日本語](README.ja.md)

`tlvdemux` is the C++20 playback, fMP4/MSE and WASM integration layer for
already-descrambled ARIB MMT/TLV streams. Its protocol parser and data-broadcast
resource core is [libaribtlv](https://github.com/makeding/libaribtlv);
`tlvdemux` keeps player-ready HEVC, AAC-LATM/LOAS and ARIB STD-B62 TTML delivery
without converting the stream to MPEG-TS or exposing FFmpeg ABI types.

The current implementation provides the stable public callback API, bounded
incremental TLV resynchronization, compressed-IP context isolation, MMTP
fragment/aggregation handling, PA/M2/MPT track discovery, descriptor-driven
timelines, and HEVC/AAC-LATM/TTML access-unit output.

## Build and test

```sh
nix-shell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

`libaribtlv` owns the protocol and Zlib dependency. By default CMake fetches its
HTTPS repository at the pinned revision
`0e6aa94b17e7df728b9dfae31e39e81652f0491a`. Point
`TLVDEMUX_LIBARIBTLV_SOURCE_DIR` at a local checkout for offline development, or
set `TLVDEMUX_USE_SYSTEM_LIBARIBTLV=ON` and add an installed package prefix to
`CMAKE_PREFIX_PATH`. The local source directory takes precedence over both.
With a source dependency, `BUILD_TESTING=ON` builds tlvdemux's integration tests
without importing libaribtlv's repository-internal test executables; those run
in libaribtlv's own CI.

Before a release, run the local captured-sample inventory gates in addition to
the unit suites:

```sh
npm run test:inventory-samples
npm run test:inventory-samples:hardware  # macOS VideoToolbox
```

The software gate requires every `.tlv`/`.mmts`/`.mmt` file in the repository
root and `demo/` to have an explicit manifest entry. For every registered sample
it verifies exact source identity, a duration probe capped at 16 MiB, a bounded
WASM/MSE playback entry, and a complete WASM/index scan. It also runs the
subtitle, layer-selection, manual-to-automatic, rainfall startup/full-sample,
and 60/200/380-second seek contracts on their owning samples. The macOS gate
hardware-decodes every sample through the native MSE/VideoToolbox probe, runs
the complete rainfall fallback, and repeats the deterministic sixteen-landings
`8k.mmts` seek probe. Adding or replacing a captured sample without assigning
these regressions is a release-gate failure; these large local captures remain
outside the ordinary package `npm test`.

Shared-library builds are enabled by default. Linux produces
`libtlvdemux.so.0` (with the versioned implementation file), while macOS
produces the corresponding `libtlvdemux.0.dylib`. Use
`-DBUILD_SHARED_LIBS=OFF` when a static `libtlvdemux.a` is preferred.
The exported interface is a C++20 ABI, so dynamically linked consumers should
use a compatible compiler and C++ standard library.

When embedding the project with `add_subdirectory()`, the command-line executable
can be disabled with `-DTLVDEMUX_BUILD_TOOLS=OFF`. Tests follow CMake's standard
`BUILD_TESTING` option.

Tagged GitHub releases provide one standalone executable for each supported
platform, named `tlvdemux-PLATFORM-ARCH` (with `.exe` on Windows). Rename the
download to `tlvdemux` and, on Unix, mark it executable. It exposes the
user-facing tools as subcommands:

```sh
tlvdemux --help
tlvdemux probe recording.mmts
tlvdemux inspect --list recording.mmts
tlvdemux pcap recording.mmts output.pcap
```

`pcap` exports IPv4/IPv6 packets to a raw-IP pcap for Wireshark. Compressed
IPv6/UDP packets are reconstructed from their latest 0x60 context; packets
before that context and non-IP TLV packets are not included. Packet timestamps
are zero because the recording does not provide capture timestamps.

This unified executable replaces the previously installed `tlvdemux-pipe`,
`tlvdemux-probe`, `tlvdemux-inspect`, `tlvdemux-extract`, and `tlvanalyze`
programs. Existing scripts should insert the corresponding subcommand after
`tlvdemux`.

On macOS, the VideoToolbox probe exercises the native part of the browser-facing
MSE path without launching a browser. It feeds MMTS through the production
`MseRemuxer`, applies Chromium-compatible coded-frame discontinuity and random
access rules, validates `tfdt`/`trun` continuity and HEVC sample flags, and
submits the result to hardware VideoToolbox decoding. `SourceBuffer` rendering
is a separate integration surface; the direct-rainfall recovery contract below
is accepted without launching or automating a browser.

This command covers automatic 4K-to-rainfall video/audio fallback on the edge
sample:

```sh
./build/tlvdemux-videotoolbox-probe \
  demo/rain.tlv \
  --mse --video-packet-id 0xf300 --audio-packet-id 0xf310 \
  --fallback-video-packet-id 0xf301 --fallback-audio-packet-id 0xf314 \
  --expect-rainfall-init --max-au 30000 --inflight 8
```

The following repeats a run at sixteen deterministic random byte landings
while pacing samples at 3x:

This developer probe is available in source builds and is not included in the
standalone release executable.

```sh
./build/tlvdemux-videotoolbox-probe demo/8k.mmts \
  --mse --rate 3 --inflight 4 --max-au 90 \
  --random-seeks 16 --seed 20260731
```

Install the library, public headers and CMake target export with:

```sh
cmake --install build --prefix /desired/prefix
```

The install includes the playback/MSE library, public headers, the
`tlvdemux::tlvdemux` CMake package target, the `tlvdemux` executable when enabled,
and the MIT license. Its CMake package requires an installed `aribtlv` package.

`MseRemuxer` owns one A/V evidence state machine for the preferred and rainfall
track pairs. It combines continuous DTS, real RAP/IRAP boundaries, aligned AAC,
explicit source-damage episodes, and the caller-owned generation. An active
layer failure switches to the other pair only when complete aligned A/V is
already usable. Otherwise the state is `held-audio` while selected AAC remains
continuous, or `stalled` when both selected tracks are unavailable. A
transport-reported recovery RAP is diagnostic input only: recovery is exposed
as `restoring` only at a later real output RAP after a stable video window and
matching continuous AAC. No `PlaybackDamage` action, parser frontier, bare RAP,
bare AAC unit, buffered range, or `waiting` event independently authorizes a
seek.
Emergency preferred-to-rainfall switching also covers startup. If the selected
preferred layer has not produced a decodable MSE video entry while the rainfall
layer has a real RAP, a following continuous video DTS, continuous AAC, and an
aligned A/V boundary, the core switches immediately with reason
`health-degradation`. It requests the current playback entry (timestamp zero for
a fresh recording), so cached target history starts at the earliest usable
rainfall RAP instead of the last observed RAP. It does not wait for a preferred
damage event or the five-second health baseline; that baseline applies only
while rainfall playback is healthy and is being considered for an automatic
return to the preferred layer.
While rainfall playback is active, the preferred tracker keeps warming and may
switch back after five continuous decodable seconds with aligned RAP/AAC at the
actual caller-reported playback position. Parser or recording-index progress is
never a playback clock: reading healthy preferred media hundreds of seconds
ahead must not replace rainfall media at a playhead that is still at timestamp
zero. Until a playback position is reported, automatic rainfall-to-preferred
recovery remains armed but cannot commit.
Damage on the rainfall layer follows the same rule in the opposite direction.

`onMseLayerSwitchStarted`, `onMseLayerSwitch`, and
`onMseLayerSwitchCancelled` describe the one-shot A/V splice staging; they do
not form a separate recovery state machine. SourceBuffer mutations use one
ordered queue: remove, timestamp offset, `changeType`, initialization segment,
then media. Every configuration splice on an existing SourceBuffer records the
affected audio or video track independently, and the next corresponding init
must call `changeType()` even when the MIME string is unchanged. Layer switches
therefore reconfigure both tracks, while in-content AAC channel-layout and HEVC
SPS/color-configuration changes reconfigure only the affected track.
The 82,837,220-byte `demo/mpegts` regression is an in-content SDR-to-HDR
transition on video packet `0xf300`, not evidence that the selected layer is
damaged. Playback must remain on `0xf300`; it must never select the rainfall
packet `0xf301` while installing the new `0xf300` decoder/color configuration.
The same boundary also changes the selected `0xf310` AAC layout from 6 channels
to 2 channels. Both changes must continue through the existing SourceBuffers
without a rainfall-layer switch or a persistent `waiting` at `16.168s`.
For an audio splice, `timestampOffsetUs` is the complete absolute
`SourceBuffer.timestampOffset`, never a relative adjustment. In the cold-start
`demo/sdr-hdr.tlv` regression, fresh entry alignment first installs
`-650638us`; the AAC configuration change at source `16938688us` then replaces
it with `-714638us`, mapping both the old audio end and replacement audio start
to `16224050us`. That content transition must stay on video packet `0xf300`,
must not trigger a layer switch or recovery seek, and must not be concealed by
selecting the rainfall layer.
A bare
MediaElement `waiting` event or a later buffered range never authorizes a seek.
For Recorded/File, `PlaybackDamage` and `seek-if-stalled` are controller events
only and never reposition or write the media clock. Explicit PID or concrete
track selection remains fixed mode and disables automatic layer decisions.
At the first usable target RAP, both tracks are logically spliced at that boundary:
already-appended old-layer audio after it is removed, and replacement AAC is
mapped to the same boundary within one 22 ms AAC frame. Old buffered audio must
never postpone the video switch to a later RAP. A startup switch can precede
creation of the preferred video SourceBuffer: its staged order is still logical
video splice -> rainfall init -> rainfall media, and the absent SourceBuffer is
not removed. A discarded staging attempt rebuilds that complete order, including
the target init even when the MIME string is unchanged.

### Recorded controller and Live isolation

Browser Recorded/File input is owned by
`createMseRecordedPlaybackController()`. Its states are `idle`, `preparing`,
`locating-entry`, `supplying`, `draining`, `finalizing`, `ended`, `seeking`,
`cancelled`, and `failed`; only `supplying` reads the source. The controller
owns the sequential offset, `demuxer.push()`, 15/8-second common-A/V watermarks,
seek-generation cancellation, and true-EOF flush, index-finalize, queue-drain,
and output-finalization ordering. It keeps bounded state/no-progress diagnostics;
the browser binding decides whether that finalization is terminal or remains
open for later Recorded seeks.

Draining is permitted only for the Recorded high watermark, a real
SourceBuffer mutation, or queued append/reconfiguration work. Updateend,
buffered, and media-clock changes re-evaluate it, and common A/V below the
8-second resume watermark must allow supply to continue; Recorded never waits
for the old `queue <= 4 MiB && idle/forward-blocked` conjunction.

The low-water rule has priority over mutation and queue state. When common A/V
is below 8 seconds, queued work cannot permanently stop Recorded input. Before
any init/media work exists, sequential entry discovery remains unbounded by
bytes read. The authoritative browser regression repeatedly
stopped at about 9 seconds: reads advanced from 384 MiB to 480 MiB while common
A/V fell from 1.6 seconds to zero before `waiting 15.534s`. That sequence is a
failure, not successful progress past the original boundary. At the sample's
consecutive video reconfigurations (`10.277733s`, `10.811606s`), a later
`spliceFrom()` must retain the earlier queued init/changeType whenever it also
retains media from that configuration generation; media may never be appended
under a superseded decoder configuration.

The demonstrated failure starts stuttering around media time 9 and waits at
15.534 at both 1x and 2x. Changing playback rate or bypassing the queue's
per-track forward gate did not alter that browser result, so neither may be
treated as the cause or used as a Recorded-specific workaround. The owning
failure was the first HEVC reconfiguration: fresh Recorded startup installed
`-0.534666s`, but the video splice at source `10.277733s` incorrectly replaced
the complete SourceBuffer timestamp offset with zero. Edge consequently showed
video ranges ending at `9.626289s` and restarting at `10.277733s`; presentation
stopped after 574 frames near 9.6 seconds while AAC and the media clock kept
advancing. Every HEVC configuration/track splice must carry the remuxer's
current complete recording-to-MSE timestamp offset, including after a layer
switch or reposition; it must never fall back to zero merely because the splice
is not itself changing the recording origin.

An explicit seek cancels the previous Recorded generation while retaining the
exact user time, one bounded read ledger, and one landing reposition. RAP/IRAP
may supply real or frozen video but cannot move `currentTime`. Structured core
recovery evidence is submitted to the Recorded controller; there is no
candidate MediaSource path.

True source EOF ends the current supply generation, not the attached Recorded
session. Until explicit stop, input replacement, or cancellation, the browser
integration retains the controller, demuxer, source, queues, and request abort
owner so a later backward user seek can start a new generation on the same
MediaSource. In automatic mode that seek re-evaluates the requested interval and
lands on the matched rainfall A/V pair when preferred video is damaged. The
debounced seek handler may ignore only a stale run generation; it must never
silently leave an active request in the pending UI because EOF cleared its owner.
If the retained RecordingIndex is already `complete`, the new seek generation
reuses its finalized duration and `previousSync()` evidence. It does not call
`setIndexDuration()` again: rejection of a provisional duration update by a
complete index is normal immutability, not a no-common-A/V seek failure.
Only uninterrupted byte coverage from offset zero through physical EOF may
finalize that index as `complete`. A head-plus-tail or otherwise repositioned
session remains `partial`, so sparse RAPs never claim an unobserved middle
target is already indexed.
Recorded source EOF drains its queues and may remove an incomplete unmatched
tail, but leaves the MediaSource open while the session is seekable. Calling
`endOfStream()` there would make the following splice destroy its queues as
detached. Live finalization and terminal Recorded teardown retain the normal
end/close behavior.

The 16 MiB budget belongs only to an explicit Recorded seek. Sequential
Recorded startup has no fixed byte budget: until a common A/V entry is formed,
it remains in `supplying` unless a real SourceBuffer mutation or queued
append/reconfiguration requires draining, and it may read beyond 256 MiB. It
must not emit `MSE_STARTUP_NO_COMMON_AV`; the 15/8-second common-A/V watermarks
govern supply after the entry exists.

Live uses `createMsePlaybackFlowControl({entryKind: 'live'})` only for bounded
input flow. Its recovery binding consumes the same structured core evidence and
splices matched A/V in place on the existing MediaElement and MediaSource. Live
has no Recorded lifecycle, file offset, source reposition, recovery seek,
candidate MediaSource, reconnect, or EOF recovery branch.

Release requires synthetic coverage for the 256 MiB stall shape (about 1.1s
common A/V, 0.1s video, and more than 4 MiB queued), the 10.277733s and
10.811606s reconfigurations, mutation/imbalance/cancellation/error/EOF, exact
seek/budget/reposition behavior, Live golden isolation, and playback-rate
non-interference. Browser acceptance uses the local 4.85 GiB MMTS through real
EOS at 1x and the unchanged default 2x, crosses 256 MiB and 15.536s, seeks 0,
1, 60, 139.276545, 150.886703, 197.260826, 300, and 450 seconds, and exercises
one real Live startup/input/layer-switch path. The capture never enters Git or
npm, and no version is published before both browser boundaries pass.

For a fresh recorded playback at timestamp zero, startup and buffered-range
handling must not assign `MediaElement.currentTime`. Only an explicit user seek,
or the existing live-start policy may change the playback position.
The demo reports that unchanged media clock to the core for recovery decisions;
this is observation, not a seek.

Before a fresh recorded SourceBuffer pair is created, the demo enables atomic
entry alignment in `createMseOutputPipeline()`. The pipeline waits for both init
segments and the first stable video entry, creates the two SourceBuffers before
appending either init, discards complete AAC fragments that begin before that
video boundary, and gives both queues the same negative `timestampOffset` that
maps the boundary to timestamp zero. A staged A/V layer transaction likewise
publishes both splices and both init segments before either track's media. An
explicit staged splice offset, such as a rainfall-layer startup mapping, always
takes precedence: entry alignment must neither derive another offset nor add one
to the splice mapping. Live, explicit-seek, and reused-MediaSource paths do not
enable this fresh-entry mode. Recorded continues sequential supply until it can
form and map the matched entry, reaches true EOF, or encounters a real
source/demux failure; initialization is never failed merely because one staged
track contains more than 16 MiB before the other init is published.
When the first usable rainfall RAP is later than that fresh playback entry, the
splice retains the RAP's source presentation time and carries a negative MSE
timestamp offset that maps the replacement A/V output onto timestamp zero. The
demo applies that offset in the same SourceBuffer mutation queue before the
replacement init and media. It applies input backpressure from the common A/V
buffered interval, not parser progress: requests stop at 15 seconds ahead and
resume below 8 seconds. Before any common interval covers the playback entry,
Recorded sequential supply is not capped by bytes read and continues past the
256 MiB boundary when necessary; the explicit-seek 16 MiB budget is not reused
for startup.

Live playback has no timestamp-zero entry. Its startup entry is the first common
A/V buffered interval produced by the current stream, and the media clock is
aligned to that interval only after the configured live startup buffer is ready.
Flow control must accept and measure that later interval before the alignment
write occurs; it must never classify valid live A/V merely because the interval
does not cover timestamp zero. If live A/V cannot form a common interval, input
and both layer trackers keep running. The 16 MiB startup limit is not a fatal
Live boundary; recovery waits in place for later matched A/V evidence.

An explicit recorded seek is a separate public playback-entry contract. From
head discovery through backward planning and the final A/V preroll,
`createMseRecordedSeekSession()` executes `bootstrap -> backward-plan ->
single-landing -> committing`, uses 1 MiB chunks, and starts with a 16 MiB
source-read budget. Bootstrap and unevidenced backward planning may consume at
most 9 MiB, so at least 7 MiB remains for the formal landing. Without an index, the planner
first reads a bounded coarse Range in a conservative pre-target window. Once AAC or the
broadcast clock establishes a time-to-byte anchor, it projects the preceding
long-GOP candidate using the observed local byte rate where available, then
expands that same candidate Range contiguously in 1 MiB steps until a usable
preceding RAP is exposed or the planning allowance is exhausted. When that
timed evidence proves a different bounded candidate Range but the base planning
allowance cannot expose its RAP, planning may select the smallest fixed 32, 48,
or 64 MiB transaction tier while retaining the fixed 7 MiB landing reserve;
this evidence path is independent of resolution. Empty or untimed probes cannot
use it. Before the single landing,
the chosen RAP-to-target byte span may authorize one budget extension. If that
proved total would leave less than the fixed 7 MiB landing guard inside the
16 MiB base, the session selects the smallest tier that contains that proved
total plus the guard. The session chooses the smallest sufficient 32, 48, or
64 MiB tier; long-GOP 4K and high-bitrate 8K may both require the upper tiers.
Because the byte estimate is conservative and a proven
damage landing may complete earlier, an estimate above the available tiers
saturates at the track's hard tier for the one landing instead of failing
before it; reads still cannot cross that tier. Planning and landing share this
one authorized ledger, landing cannot extend it a second time, and playback
rate never changes a tier. A reused
demuxer uses its established tracks, timeline, and RecordingIndex
`previousSync()` without rereading the file head. Without an index, planning
moves backward from a conservative pre-target window and accepts a preceding
RAP only after the same contiguous observation reaches the requested target
and then at least 500 ms of clean video, with no intervening damage. The
`rain.tlv` complete-index target `208.200891s` is the direct regression: its
preferred RAP-relative 500 ms window ends just before native damage, so only
the target-relative window can veto that GOP before formal landing.
Once a preceding RAP is observed in a probe window, that contiguous window is
allowed to mature through the stable horizon before byte-rate refinement; the
`306.673539s` target covers the corresponding long-GOP boundary and prevents
the planner from spending its budget by repeatedly jumping away from the RAP.
The horizon advances on the monotonic decode timestamp, not reordered PTS, so
a future B-picture cannot hide a later source-damage marker in decode order.
Video evidence alone never authorizes landing: the matched layer's observed
LOAS frames must also cover the immutable target, with only the existing 22 ms
AAC edge tolerance. The `200.774420s` regression rejects preferred video whose
first committed audio would begin 216.9 ms after the target.
The `321.904920s` regression reaches a timed pre-target frontier after the base
9 MiB planning allowance without having exposed the preceding RAP. That is
evidence for a bounded long-GOP lookback and tier extension, not authority to
fail `no-rap`. Damage evidence from an unselected layer must not misclassify a
clean matched fallback landing as concealment; selected-layer concealment still
requires its exact video range to begin at the immutable target.
The stateful `181.719416s` regression can discover a preceding RAP in the last
chunk permitted by the 32 MiB transaction tier, before its target-relative
500 ms stable horizon has matured. That RAP is concrete authority to promote
planning to the next fixed tier and continue the same contiguous parser
window; it must not be discarded as `no-rap`, cause a new sparse candidate, or
consume the landing reserve.
The `274.844249s` regression interleaves preferred and rainfall AAC anchors near
the target. Byte-rate projection may use only monotonic anchors from the same
track or the same broadcast-clock sequence; a near-equal timestamp from another
layer must not manufacture a hundreds-of-MiB landing span or saturate 64 MiB.
Native source-damage observation is armed for each invisible probe window, so a
candidate GOP that is later rejected by the remuxer cannot consume the formal
landing budget. Once native observation starts, an ordinary first RAP cannot
close that episode; only native `stable-rap-committed` evidence after the full
candidate GOP can authorize it.
Disabling MSE output suppresses init/media presentation but not these structured
recovery events; the planner receives both raw damage spans and native recovery
phase evidence while the visible element remains unchanged.
If that first sparse window establishes a
broadcast-clock or AAC access-unit frontier after the target, planning
immediately projects an approximately five-second long-GOP lookback with a
bounded parser guard instead of spending the probe on a future RAP. Probe repositioning never changes the
media clock, and only the formal landing repositions playback.

The requested time is immutable. Successful landing is `exact` when real
committed coded A/V covers the target and the actual SourceBuffer intersection
also covers it; for a matched pair, an AAC start edge may trail the
video-covered target by at most one 48 kHz AAC frame (22 ms) for frame-boundary
quantization. `natural-start` accepts a request in the recording's leading
interval before the first presentable A/V frame. A nonzero request requires
the planner to prove that it restarted at the recording's initial RAP; it
aligns to the first overlapping committed and buffered A/V range, not a later
island. A seek into a later timeline gap cannot use this rule.
`held-frame` requires native proof that the target lies inside a real damage
episode with a complete earlier frame and a later stable RAP. Damage-episode
RAPs are excluded, so severe damage may choose an earlier verified decodable
RAP without replacing the target. The session brackets the transaction with
`beginMseRecordedSeek()`, `finishMseRecordedSeek(requestedTimeUs)`, or
`cancelMseRecordedSeek()` so automatic layer evidence cannot leak into the
seek. After the single formal reposition and before output resumes,
`prepareMseRecordedSeekLanding(sourceRapUs)` publishes one video/audio splice
pair with the established timestamp mapping, so the selected replacement init
and media cannot overlap the old coded timelines. Selected AAC before that
video RAP is discarded. It may seal a short real AAC prefix, but never copies AAC, duplicates a
future RAP at the target, performs a second landing, exceeds its single
candidate-proved authorization, scales a limit by playback rate, or enters the
Live state machine.

When source damage leaves no matching AAC at the target, a held picture alone
is not an A/V landing. If the scan establishes both edges of the audio gap, the
seek reports where audio resumes and leaves the recording open for another seek.

While an explicit seek is proving that landing, a permanent canvas slot retains
the last actually presented frame (or an honest black slot before any frame).
Native-control target frames observed after `video.seeking` becomes true cannot
replace that snapshot. In particular, a seek near `44s` in `rain.tlv` must not
expose a damaged preferred GOP while the UI still says it is checking the A/V
pair; the cover is released only after the exact matched fallback landing.
When a demo output canvas is active, the slot snapshots that presentation on
demand, rather than copying every frame in a raw-video callback. It
covers the complete picture plane while the seek is pending, including the area
normally reserved for native controls, so a newer raw frame cannot appear below
an older filtered frame. After an exact landing, the output renderer must present
the landed frame before the cover is released; paused seeks obey the same rule.

No usable RAP, EOF, disjoint committed/buffered A/V, missing native damage
evidence, or budget exhaustion fails with `MSE_SEEK_NO_COMMON_AV` and stops
reading. It must never be reported as `MSE_STARTUP_NO_COMMON_AV`, cause a hidden
media-element seek, or fall back to scanning the complete recording.

The authoritative `139.276545s` failure also fixes two false-negative entry
decisions. Head discovery is not complete when track metadata alone exists: it
must observe an eligible timed access unit before any probe reposition, or the
probe position can be normalized as recording time zero and consume the whole
budget. A reused demuxer whose sparse playback callback already proves a timed
media unit instead seeds the seek session with its existing tracks and
established timeline; it must not feed byte zero into a parser positioned at the sequential
playback offset. Explicit seek to media time zero still runs the bounded seek
transaction; only initial playback at zero takes the sequential-start path.
RecordingIndex `previousSync()` points are location hints only: even a complete
index must be re-observed through the requested time and the 500 ms stable video
window (with matched AAC evidence) before its RAP can authorize the single
formal landing. A damaged indexed GOP therefore falls through to the earliest
validated layer pair instead of failing after a misleading base-budget landing.
During formal landing, selected AAC frames that cover the exact target
may still sit below the ordinary 250 ms fragment threshold. The Recorded seek
session explicitly seals that real selected-AAC prefix after each landing push;
this does not flush input as EOF, manufacture media, add a read or reposition,
extend the authorized budget, or modify `MediaElement.currentTime`. Live never calls this
Recorded-only operation.

The authoritative fixed seek set is media time `0`, `1`, `60`, `139.276545`,
`150.886703`, `197.260826`, `300`, and `450` seconds. Each fixed target must
remain unchanged and complete inside its candidate-proved tier, never above
64 MiB, without `MSE_SEEK_NO_COMMON_AV` or a hidden seek. Deterministic random
targets remain a separate release gate: a long GOP that cannot fit the 64 MiB
hard tier must fail explicitly until a larger tier or a persisted RecordingIndex
is deliberately adopted, never move the target or exceed the tier. The seeded
`274.188091s` target currently reaches the correct preceding RAP inside the
evidence-planning allowance, but its continuous RAP-to-target A/V span still
crosses 64 MiB and therefore remains such an explicit failure. Real Chrome runs the fixed and random sets at
1x and the existing default 2x; full 1x/2x EOS and the real Live entry remain
separate release gates.

For automatic dual-video recordings, the public recorded timeline is the union
of the preferred and rainfall video presentation ranges. The recording start is
the earlier first video frame, the recording end is the later last video frame
including that track's inferred final-frame duration, and public duration is
`end - start`. Media time zero maps to that union start; the other video layer
keeps its original offset from the same origin. Duration display,
`MediaSource.duration`, fresh startup, explicit recorded seek, selected-layer
damage recovery, and MSE timestamp offsets must all use this one mapping. An
explicit `videoPacketId` intentionally restricts the range to that single video
track instead of forming the automatic pair's union.

Selected-layer recovery is one core evidence state machine with `starting`,
`av`, `switching`, `held-audio`, `stalled`, and `restoring` states. A candidate
requires a real RAP/IRAP, a stable following video window, aligned continuous
AAC, no unresolved damage, and one episode, matched track pair, and generation.
The event includes those identities plus the source RAP, common A/V boundary,
restart offset, and timestamp anchor. A lone RAP, lone AAC frame, parser
progress, `waiting`, or a buffered range is never recovery authority.

When only video is unavailable, both Recorded and Live keep the last presented
frame while audio and `currentTime` continue. When both are unavailable,
Recorded may perform one generation-fenced `recovery-reposition` at the earliest
proved common A/V boundary: a committed-and-buffered cache hit writes the clock
once without source reposition; otherwise the proved restart offset permits one
formal reposition and one exact landing within 64 MiB. Live never writes the
clock, repositions, reconnects, or creates a candidate MediaElement/MediaSource.
It remains stalled on the same visible anchor while input continues, then maps a
later matched A/V RAP onto that anchor through video/audio splice offsets on the
same MediaSource. Pause defers commit without stopping observation or calling
`play()`. The fixed status slot reports the current situation and recovery
action without retry counters or timers.

Recoverable AAC source-damage markers must not discard already queued audio or
restart the selected audio fragment timeline. Missing AAC frames are compacted
onto the next 1024-sample boundary so subsequent fragments remain contiguous;
otherwise Chromium reports `DEMUXER_UNDERFLOW` while video is buffered and the
common A/V buffer remains near zero. The captured
`20260828-101-021500_8deb3dd2-39e9-471c-a9ba-a6dfe23feeb6.mmts` regression must
advance audio buffering despite repeated audio discontinuity markers.

The Worker client treats every public `Uint8Array` input as caller-owned.
`TlvDemuxer.push()`, duration-probe `pushRange()`, and `setMseEdid()` transfer an
SDK-owned copy and must never detach the caller's `ArrayBuffer`. In particular,
an explicit seek may reuse cached source bytes across probe and landing without
throwing a detached-`ArrayBuffer` error or initiating another seek.

The `rain.tlv` validation contract requires its first automatic switch at the
earliest rainfall RAP (currently about `821944us`), before any preferred-layer
init, the later approximately 46-second preferred damage event, or any seek. The
source switch boundary remains `821944us`, while its startup timestamp offset
maps the first common MSE A/V interval to timestamp zero. The first target init
must be `1920x1080/L123`, the full WASM run must contain no
`PlaybackDamage.seek`, and the switch A/V boundaries must differ by at most one
22 ms AAC frame. Startup flow-control acceptance must reach that common interval
and must stop normal prefetch at the 15-second high-water mark rather than
reading the 711 MiB sample to EOF. The previously observed switch around 0:48
and its `-12909` are the
failure being corrected, not an acceptable switch point. Automated
acceptance uses the native VideoToolbox MSE probe plus the full-sample WASM
assertions; it must not invoke browser automation or ask a user to be the
runtime tester.

`rain-3.tlv` is the authoritative preferred-layer restoration sample. After
manual rainfall selection completes on `0xf301/0xf314`, preferred
`0xf300/0xf310` must remain continuously healthy for at least five seconds and
restore together in one transaction, preserving the established timestamp
offset. The restored layer must have a higher selection level and resolution,
not only different packet IDs. This path must not reposition input, begin a
Recorded seek, change `currentTime`, emit cancellation, or create a Live
candidate MediaSource. `rain.tlv` remains the negative case while preferred A/V
is unhealthy; `rain-2.tlv` is not acceptance input because it lacks a complete
preferred/fallback A/V pair. The local captures are never added to Git or npm.

The captured single-layer sample
`20260828-141-020000_99332dc9-025e-4e76-afc4-e31c3d577059.mmts` remains a
damage-event regression. Parser prefetch, `waiting`, observed RAPs, and
compositor evidence may update diagnostics, but none may initiate a Recorded
seek or change `currentTime`. Real-browser acceptance must show natural
continuation without a rainfall switch, MediaSource rebuild, whole-source
reread, or hidden recovery seek.

Recovery also requires decodable MSE media after the damage boundary. A
selected-video source-damage marker seals and emits every complete valid video
sample before the loss and retains the existing source timeline mapping. On
recorded input the last complete picture can be held until the next verified
decode boundary, allowing continuous AAC to play across the video loss. The
first real RAP then opens a bounded observation period: its GOP is discarded,
another source-damage marker vetoes it, and video output resumes only at the
next real RAP after one complete damage-free GOP. No candidate GOP is cached.
In the authoritative sample, the `99.201500–99.351650s` and
`99.468433–99.485117s` islands must not be emitted; stable output resumes at
source PTS `100.269228s` while AAC remains continuous. Startup, explicit seek,
track/layer switching, and undamaged input still start at their first RAP.
The observation period is armed only after the selected-video generation has
already accepted media. A source-damage marker at fresh startup, including one
carried by the first RAP, must therefore start at that first real RAP without
waiting for another clean GOP; Recorded sequential supply must continue until
that initial common A/V entry is formed without imposing a byte budget.

Manual-to-automatic layer selection is an active transition, not only a policy
flag. If the user has manually selected the rainfall layer, enabling automatic
selection must reactivate the preserved preferred/fallback health observations
and immediately stage a coordinated return to healthy preferred video and its
corresponding audio at the next usable RAP. An unavailable or damaged preferred
layer keeps the usable rainfall output instead of leaving a switch pending to
EOF. Re-enabling automatic mode also supersedes an unfinished manual request.
A manual layer selection made before the initial common A/V entry is established
maps both replacement tracks to that playback entry; its normal preroll must not
be misreported as `MSE_STARTUP_NO_COMMON_AV`.

## Library usage

The staged plan for moving the remaining shared browser playback behavior into
the public SDK is documented in [Browser playback SDK convergence plan](docs/browser-sdk-roadmap.md).

Browser integrations import the recorded-seek coordinator instead of copying
demo probe logic:

```js
import {createMsePlaybackFlowControl, createMseRecordedSeekSession}
  from 'tlvdemux/mse-playback';

const flowControl = createMsePlaybackFlowControl({
  media, queues, entryKind: 'seek', entryTimeSeconds: targetSeconds,
});
const seek = createMseRecordedSeekSession({
  targetTimeSeconds: targetSeconds,
  source, durationUs, demuxer, media, queues, flowControl,
  headReady: () => selectedVideo !== null,
});
callbacks.onTrack = track => seek.observeTrack(track);
callbacks.onTrackRemoved = track => seek.observeTrackRemoved(track);
callbacks.onAccessUnit = unit => seek.observeAccessUnit(unit);
const {nextOffset} = await seek.run();
```

The coordinator accepts synchronous native-WASM methods and Promise-returning
worker wrappers, so a DPlayer adapter can use the same lifecycle.

Implement `aribtlv::Sink`, keep it alive for the lifetime of the demuxer, and
feed arbitrary-sized chunks synchronously:

```cpp
#include <aribtlv/demuxer.hpp>

class PlayerSink final : public aribtlv::Sink {
public:
    void onService(const aribtlv::ServiceInfo& service) override;
    void onTrack(const aribtlv::TrackInfo& track) override;
    void onAccessUnit(aribtlv::AccessUnit&& unit) override;
    void onError(const aribtlv::Error& error) override;
};

PlayerSink sink;
aribtlv::Demuxer demuxer(sink);
demuxer.push(data, size);
demuxer.flush();
```

`push()` does not retain the input pointer. Callback payloads own their data,
and malformed stream data is reported through `onError()` while parsing
continues where recovery is possible. Call `reset()` when replacing the input
stream; service and track selection policies are retained.

Audio tracks expose their MH audio component metadata through
`TrackInfo::audio`, including the signalled channel layout, component type,
main-component flag and sampling rate. Select tracks from this metadata rather
than assuming packet IDs remain fixed between programmes.

### Demuxer lifecycle

Treat each demuxer instance as one logical input session. The important
boundaries are different operations rather than interchangeable ways to clear
the parser:

- `push()` accepts arbitrary chunk boundaries. Native callbacks and direct-WASM
  media/signalling callbacks run synchronously inside the call; callback-
  lifetime byte views must be consumed before it returns. Direct WASM queues
  application-resource assembly separately as described below.
- `flush()` closes the current contiguous input span. It emits complete buffered
  access units, reports and drops incomplete fragments, and makes any later
  media resume at a discontinuity (video waits for a RAP). It does not destroy
  the demuxer, clear discovered metadata, finalize a recording index, or call
  `MediaSource.endOfStream()`. Call it at a real EOF or intentional input
  boundary, not whenever a live network read is temporarily empty.
- `reposition(offset, true)` seeks within the same source. It preserves track
  selections and the normalized media timeline, uses `offset` as the new
  absolute input position, waits for a selected video RAP, and marks the first
  output from each track discontinuous. Pass `false` only when the new position
  should establish a new timeline origin. In the WASM wrapper, completed
  application VFS files survive a reposition while incomplete carousel
  assembly is discarded.
- `reset()` replaces the logical source. Parser, service/track catalogue,
  timeline, application resources, offsets and error counters are cleared, but
  explicit service/track selections and construction options are retained. An
  active WASM recording index is restarted empty. Clear or reselect retained
  track IDs if the replacement source uses different IDs.
- `selectService()` is a service-session change, not a media seek. It clears
  service-scoped tracks, timing and application resources; select new tracks
  from the subsequent `onTrack` callbacks.
- At permanent EOF, call `flush()`, then `finalizeIndex()` if indexing was
  enabled. Let asynchronous SourceBuffer/application consumers drain before
  ending MSE. WASM objects must finally be released with `delete()`; in native
  code the `Sink` must outlive the `Demuxer`.

### Browser MSE queue

Browser integrations can reuse the SourceBuffer state machine shipped by the
package instead of duplicating append, trim, retry and worker-backpressure
logic in each player:

```js
import {
  MseAppendQueue,
  finalizeMseMediaSource,
} from 'tlvdemux/mse-append-queue';

const videoQueue = new MseAppendQueue(mediaSource, video, videoMime);
videoQueue.append(initSegment);
videoQueue.append(mediaSegment);
await videoQueue.waitBelow(4 * 1024 * 1024);

await finalizeMseMediaSource(mediaSource, [videoQueue, audioQueue], {
  // Enable only when the demuxer reported an incomplete physical input tail.
  truncateToCommonEnd: incompleteInputTail,
});
```

The queue counts both pending and in-flight bytes, recomputes ownership after
every `updateend`, serializes `appendBuffer()` and `remove()`, retries Chromium
quota pressure, and rejects detached or failed SourceBuffers. The finalizer
waits for both tracks before `endOfStream()`; for a physically truncated input
it can first remove an unmatched A/V tail and finish on the last common coded
frame. It does not hide malformed-input errors or truncate complete recordings.

## Data-broadcast applications and virtual files

Application-resource collection is enabled by default. While media access units
are emitted, the demuxer also combines application signalling, data-directory
tables, asset-management tables and out-of-order data units into complete files.
`Sink` receives `onApplicationState`, `onApplicationResource`, and
`onApplicationResourcesReset` events. An application becomes `Ready` when its
AIT entry path is present; other referenced files may continue arriving from the
broadcast carousel.

Collection readiness and broadcast-requested application lifecycle are
independent. `state` describes virtual-file availability: `ready` means that
the entry document exists, not that every referenced resource has arrived or
that an HTML runtime is running. `lifecycle` maps the AIT `controlCode`:

| `controlCode` | Reported `lifecycle` | Receiver responsibility |
| --- | --- | --- |
| `0x01` AUTOSTART | `autostart-pending` until the entry exists, then `autostart-ready` | Start only after it is ready and receiver policy permits it. |
| `0x02` PRESENT | `present` | Make the application available for presentation; this is not proof that it was launched. |
| `0x04` KILL | `killed` | Stop any active runtime/session. Cached files may remain until a resource reset. |
| `0x05` PREFETCH | `prefetching` until the entry exists, then `prefetched` | Collect/cache resources without presenting the application. |
| any other value | `unsupported` | Do not infer a launch action. |

`tlvdemux` reports these transitions but never launches, reloads or terminates
the application runtime itself. The host owns that state machine, including
idempotent start/stop behavior, UI policy and the security boundary. In the
WASM API, `reset()` and `selectService()` clear the completed VFS and emit
`onApplicationResourcesReset`; `reposition()` deliberately retains completed
files. A `killed` application can therefore still have `state: "ready"` until
the host closes it or the resource session is reset.

Direct WASM callers must also drive application assembly explicitly. Call
`drainApplicationResources(maxEvents)` after input batches and schedule another
drain when it returns `true`; a value of `0` drains all events currently queued.
After `flush()`, drain until it returns `false` before reading the final VFS or
deleting the demuxer. The demo worker wrapper performs this scheduling
automatically so large carousel decompression cannot block media input.

Completed bytes are moved to the sink rather than retained indefinitely by the
demuxer. Native hosts can keep them in the thread-safe
`ApplicationResourceStore`, whose `get`, `list`, and `waitFor` methods are
intended for a loopback HTTP/WebView adapter:

```cpp
class ReceiverSink final : public aribtlv::Sink {
public:
    aribtlv::ApplicationResourceStore files;

    void onApplicationState(const aribtlv::ApplicationState& state) override {
        files.onApplicationState(state);
    }
    void onApplicationResource(aribtlv::ApplicationResource&& resource) override {
        files.onApplicationResource(std::move(resource));
    }
    void onApplicationResourcesReset() override {
        files.onApplicationResourcesReset();
    }
    // Implement the four required media/error callbacks as usual.
};
```

The store contains no socket or HTTP dependency. A native application may bind
a separate server to `127.0.0.1` and answer a request with
`files.waitFor(context_id, path, timeout)`. WASM callers normally keep the same
events in a JavaScript `Map` and expose them through a Service Worker instead.

Resource collection can be disabled with
`Limits::collect_application_resources`. `Limits` also bounds pending item
count/bytes, catalogue size, and decompressed file size so a malformed carousel
cannot grow memory without limit.

## Pipe into FFmpeg

For a standard FFmpeg input with primary and secondary audio, use
`tlvdemux pipe --mpegts [--live] INPUT|-`. This emits one HEVC video and the
service's AAC-LATM tracks as MPEG-TS. No FFmpeg library is linked into the CLI.
Use `--primary-layer-only` with `--mpegts` to exclude rainfall-layer duplicates
when selecting main and secondary audio by stream index. The original B62
subtitles and data services remain in the TLV source, not the A/V pipe.
For local files, `--mpegts --seek SECONDS` locates a preceding random access
point by probing the recording timeline. Before writing TS, it prints
`start=SECONDS` on stderr, relative to the first video presentation time.
Trim the remaining interval after input in the consumer; stdin is not seekable.

### Player plugins for recorded files

Optional VLC 3 and mpv plugins let the player seek within local recordings.
When the preferred recording layer has no usable startup entry, the plugins
use the existing MSE startup health decision to select its matched A/V layer.
The selected pair stays fixed for the lifetime of that player input.
Build with `TLVDEMUX_BUILD_VLC_PLUGIN=ON` and the VLC plugin SDK include and
core-library paths, or `TLVDEMUX_BUILD_MPV_PLUGIN=ON` and the mpv client-header
path. The VLC module opens `.tlv` and `.mmts` recordings directly. The mpv C
plugin registers `tlv://`; load it with `--script` and open a recording as
`tlv:///absolute/path/to/recording.tlv`. Both build options default to off.
The mpv input indexes the recording before playback and regenerates media from
the beginning when a byte seek requires data outside the current output chunk.

```sh
VLC_PLUGIN_PATH="$PWD/build" vlc recording.tlv
mpv --script="$PWD/build/tlvdemux-mpv.so" "tlv://$PWD/recording.tlv"
```

`tlvdemux pipe` remuxes the first matching HEVC video and AAC-LATM audio tracks
to a non-seekable fragmented MP4 stream on stdout. Diagnostics are written only
to stderr, so the output can be connected directly to FFmpeg:

```sh
./build/tlvdemux pipe recording.mmts |
  ffmpeg -f mp4 -i pipe:0 -c copy output.mp4

curl 'http://MIRAKURUN/api/services/SERVICE_ID/stream?decode=0' |
  ./build/tlvdemux pipe - |
  ffmpeg -f mp4 -i pipe:0 -c:v copy -c:a aac output.mkv
```

Use `--service ID`, `--video-packet-id ID`, or `--audio-packet-id ID` when the
automatic first-track selection is not the desired programme. Both video and
audio codec configuration must arrive before output begins. `-f mp4` is
recommended because a pipe has no filename extension and the broadcast may
take time to deliver its initialization data.

On Unix, `--audio-control-fd FD` accepts native-endian 16-bit audio packet IDs
over a connected datagram socket. The same ID is returned once the
requested track is available and has been switched at an audio frame boundary.
The socket remains owned by the caller.
On Windows, `--audio-control-handle HANDLE` accepts a 16-bit `0xffff`
command over an inherited pipe to cycle to the next discovered audio track.
`--audio-status-handle HANDLE` writes four native-endian 16-bit values:
the selected packet ID, flags for dual-mono (1), unchanged selection (2),
command completion (4), selected-track removal (8), and pending-track removal
(16), followed by the
one-based track index and count.
Use `--live` for a live stream to suppress replayed audio and video access units;
ordinary file conversion preserves the input timeline unchanged.

For video-only consumers such as thumbnail extraction, `--video-only` emits a
single-track fragmented MP4 without waiting for or remuxing audio:

```sh
./build/tlvdemux pipe --video-only recording.mmts |
  ffmpeg -f mp4 -skip_frame nointra -i pipe:0 -frames:v 10 -f null -
```

When a finite consumer closes the pipe after receiving all requested frames,
`tlvdemux pipe` treats the closed stdout as normal consumer cancellation.
`--audio-packet-id` cannot be combined with `--video-only`.

## Inspect a stream

```sh
./build/tlvdemux inspect --list test.tlv
./build/tlvdemux inspect --trace-au test.tlv
./build/tlvdemux inspect --video video.hevc --audio audio.loas \
  --subtitle subtitle.ttml test.tlv
./build/tlvdemux inspect --audio secondary.loas \
  --audio-packet-id 0xf311 test.tlv
./build/tlvdemux analyze test.tlv
```

For TTML tracks, `inspect --list` reports the B60 subtitle signalling fields,
including `compression=0`, `compression=1` (schema-informed EXI), or
`compression=2` (schema-less EXI). With `--trace-au`, each subtitle access
unit also reports `subtitle-compression`, a payload classification
(`xml`, `exi`, or `binary`), and its first bytes, so a real EXI sample can
be identified before handing it to a renderer.

`tlvdemux analyze` scans the complete recording and inventories reconstructed
ARIB-HTML5 resources. For each virtual file it reports its path, MIME type,
decoded size and CRC32, carousel occurrence count, exact duplicate count, and
duplicate payload bytes. Duplicate classification compares the complete wire
payload; unknown, discontinuous, or changed units are reported but never
counted as removable.

Use Mirakurun's raw 4K path with `decode=0` when capturing validation input:

```sh
curl 'http://MIRAKURUN/api/services/SERVICE_ID/stream?decode=0' > test.tlv
```

For a live source-colour baseline, `scripts/compare_qvc_color.py` pulls QVC
CS161 (MPEG-TS service `700161`) and BS4K 221 (MMT/TLV service `1100221`) at
the same time, aligns their picture content, and records ten minutes of
linear-light statistics by default:

```sh
python3 scripts/compare_qvc_color.py --tlvdemux ./build/tlvdemux
```

Raw broadcast bytes and decoded frames are not saved. The report, complete
process logs and small aligned PPM previews are written below
`color-comparisons/`. The CS source is decoded as BT.709 SDR and the BS4K
source as BT.2020 HLG, then both are converted to linear BT.709 for analysis.
This diagnostic deliberately does not apply tlvdemux's SDR-in-HLG rewrite or
HLG-to-SDR LUT; those are candidate implementations, not the source baseline.
QVC CS161 is a bitrate-limited MPEG-2 service and is naturally softer than the
BS4K HEVC service. Use it as the simulcast SDR luma reference, not as a target
for BS4K spatial detail or local colour richness.

To measure the current project SDR result against that reference, enable the
explicit candidate path. This makes `tlvdemux pipe` rewrite strict HLG
`9/18/9` signalling to `9/1/9`, exports the exact C++ 8-bit 3D LUT, and applies
it with trilinear interpolation before the same analysis:

```sh
python3 scripts/compare_qvc_color.py --tlvdemux ./build/tlvdemux \
  --bs-mode current-sdr
```

To measure the `1/13/9` carrier and prototype LUT, select `prototype-sdr`.

```sh
python3 scripts/compare_qvc_color.py --tlvdemux ./build/tlvdemux \
  --duration 15 --fps 4 --max-offset 5 --snapshot-interval 5 \
  --bs-mode prototype-sdr
```

The corresponding low-level tools are also available directly:

```sh
tlvdemux hlg-sdr-lut > current-hlg-sdr.cube
tlvdemux hlg-sdr-lut --prototype > prototype-hlg-sdr.cube
curl 'http://MIRAKURUN/api/services/SERVICE_ID/stream?decode=0' |
  tlvdemux pipe --video-only --sdr-in-hlg - |
  ffmpeg -f mp4 -i pipe:0 -f null -
curl 'http://MIRAKURUN/api/services/SERVICE_ID/stream?decode=0' |
  tlvdemux pipe --video-only --hlg-sdr-prototype - |
  ffmpeg -f mp4 -i pipe:0 -f null -
```

`--sdr-in-hlg` is explicit and fixed for the selected video track. It does not
copy the browser demo's display-dependent `auto` policy into the CLI.

When more than one track of a kind is present, the diagnostic dumper writes the
first discovered supported track of that kind. `--trace-au` still reports every
emitted track.

The library assumes any required B61 descrambling has already happened before
the bytes reach `Demuxer::push()`. In the validation setup, Mirakurun
`decode=0` preserves the MMT/TLV stream while the tuner/frontend path supplies
already-usable media payloads. B61 message-authentication metadata is parsed so
an appended authentication code is not exposed as part of the media payload;
cryptographic verification itself remains the caller's responsibility.

## WebAssembly

Install the prebuilt single-file WebAssembly package from npm:

```sh
npm install tlvdemux
```

The package works with CommonJS directly and with the usual default-import
interop in ESM-aware bundlers:

```js
import createTlvDemuxModule from "tlvdemux";

const module = await createTlvDemuxModule();
const demuxer = new module.TlvDemuxer({
  onTrack: track => console.log(track),
  onAccessUnitView: unit => consumeSynchronously(unit),
  onError: error => console.warn(error),
});
```

For MSE players, `mseMaxAudioChannels` can reject layouts above the browser's
chosen limit without rewriting the AAC configuration. For example, a value of
`6` keeps mono through 5.1 tracks and suppresses a 22.2-channel AAC init
segment. Use `track.audio.channels` in `onTrack` to select a compatible
alternative track; omitted or zero leaves the remuxer unlimited.

#### Excluding BS8K 22.2-channel audio

Some BS8K programmes carry 22.2-channel (24-channel) AAC audio, represented by
`channel_configuration=13`. Chromium-based browsers do not accept this layout
through MSE, which may cause an audio `appendBuffer()` call to raise a
MediaError. For browser playback, setting the limit to six channels as shown
below allows mono through 5.1 while preventing a 22.2-channel MSE init segment
from being emitted.

```js
let selectedAudio = false;
const demuxer = new module.TlvDemuxer({
  mseMaxAudioChannels: 6,
  onTrack(track) {
    const channels = track.audio?.channels ?? 0;
    if (!selectedAudio && track.kind === "audio" &&
        (channels === 0 || channels <= 6)) {
      selectedAudio = true;
      demuxer.selectTrack("audio", track.trackId);
    }
  },
  onMseInit: init => appendInitSegment(init),
  onMseSegment: segment => appendMediaSegment(segment),
});
```

This setting does not downmix 22.2-channel audio to 5.1. It is a safeguard that
keeps unsupported audio out of MSE. When multiple audio tracks are available,
use `track.audio.channels` to choose a 5.1 or stereo alternative. If the option
is omitted or set to `0`, no channel-count limit is applied.

TypeScript declarations for the module, callbacks, events, duration probe and
recording index are included. The npm package contains the generated wrapper
with its WebAssembly binary embedded, so consumers do not need Emscripten and
do not make a separate `.wasm` request.

### HLG to SDR renderer

`TlvDemuxer.hlgSdrColorLut()` returns a packed RGB 3D LUT generated by the C++
colour implementation. Import `HlgSdrRenderer` from
`tlvdemux/hlg-sdr-renderer` and pass that LUT to `setColorLut()`. The WebGPU and
WebGL backends then perform the same trilinear lookup; tone curves and colour
transforms do not live in separate JavaScript shaders. The older
`hlgSdrToneMappingLut()` 1D API remains temporarily available for compatibility
but should not be used by new integrations. `setMseToneMappingMode('on_compare')`
uses the same MSE signalling as `force`; pair it with
`HlgSdrRenderer.setComparisonEnabled(true)` to leave the left half without the
LUT and apply the LUT to the right half.

### iOS and iPadOS Safari

The WASM demuxer itself runs on current iOS Safari, including the `BigInt`
values used by the public API. Player integrations must not assume that the
standard `MediaSource` constructor exists, however: iOS exposes the compatible
`ManagedMediaSource` API instead. Select the constructor once and use it for
both capability checks and construction:

```js
const BrowserMediaSource = globalThis.ManagedMediaSource || globalThis.MediaSource;
if (!BrowserMediaSource?.isTypeSupported(mime)) throw new Error(`Unsupported: ${mime}`);
const mediaSource = new BrowserMediaSource();
```

Register the `sourceopen` listener before assigning the object URL to the video
element, then attach it and begin playback. `demo/demo.js` implements this
path. `demo/ios-compat.html` is a small feature and end-to-end diagnostic page;
it reports WASM, HEVC/AAC, MSE/MMS and SourceBuffer results separately.

Do not use the iOS Simulator as the final ManagedMediaSource playback verdict.
WebKit bug 266764 documents that the simulator can expose the API but never
open the source. Confirm the SourceBuffer stage on physical iPhone/iPad
hardware. See also WebKit's ManagedMediaSource integration example:

- https://webkit.org/blog/15036/how-to-use-media-source-extensions-with-airplay/
- https://bugs.webkit.org/show_bug.cgi?id=266764

### Build the npm package

Build the browser/worker wrapper with Emscripten:

```sh
nix-shell
emcmake cmake -S . -B build-wasm -G Ninja \
  -DBUILD_SHARED_LIBS=OFF -DTLVDEMUX_BUILD_TOOLS=OFF
cmake --build build-wasm --target tlvdemux-wasm
```

From `nix-shell`, `npm run build` performs the same release build and copies the
result to `dist/tlvdemux.js`. `npm pack --dry-run` runs the release build and
WASM smoke test before showing the exact files that would be published.

The result is a single self-contained `build-wasm/tlvdemux.js`; the WebAssembly
binary is embedded and no separate `.wasm` request is made. Load it as a normal
script and create a demuxer asynchronously:

```js
const module = await createTlvDemuxModule();
const demuxer = new module.TlvDemuxer({
  onTrack: track => console.log(track),
  onEventInfo: event => console.log(event.title, event.startTimeUnixMilliseconds),
  onStreamEvent: event => console.log(event.eventMessageTag, event.messageId),
  onAccessUnitView: unit => consumeSynchronously(unit),
  onApplicationState: application => console.log(application.state),
  onApplicationResourceView: resource => console.log(resource.path),
  onError: error => console.warn(error),
});

demuxer.push(chunk); // Uint8Array; copied into WASM memory
demuxer.flush();
demuxer.delete();
```

For loaders that already manage buffers, `_malloc`, `_free`, `HEAPU8`, and
`pushFromHeap(address, size)` provide a reusable heap-buffer path. JavaScript
receives 64-bit offsets, timestamps, and track IDs as `BigInt` values.
MH-EIT current/following and schedule entries are reported through
`onEventInfo`; `tableId === 0x8b` with `sectionNumber` 0/1 identifies the
present/following event for the service.
ARIB STD-B60 EMT messages are reported through `onStreamEvent`. The event
contains the MPT-signalled EMT tag, group/id/version, private bytes, and the raw
time-mode fields so the receiver can ignite timed messages against its playback
clock instead of the demux/read-ahead clock. `rawMessageId` preserves B60's
16-bit descriptor field; its high octet is exposed as `messageId` and its low
octet as `messageVersion` to the B62 application.
`onAccessUnitView` avoids copying media output, but its `data` view is valid only
for the duration of the callback and must be consumed synchronously. Use
`onAccessUnit` instead when the callback needs an owned `Uint8Array` copy.
`onApplicationResourceView` has the same callback-only lifetime; use
`onApplicationResource` for an owned copy.

`TlvDemuxer` also owns an `ApplicationResourceStore`. `applicationResources()`
lists its files, `applicationResource(contextId, path)` returns an owned file,
`applications()` reports current application states, and
`applicationEntry(contextId)` resolves the ready entry document. This keeps
path validation, version replacement, and entry resolution in C++/WASM rather
than duplicating those rules in each browser loader.

Run the application-resource WASM integration test against a captured stream
with:

```sh
node tests/wasm_application_resources.mjs build-wasm/tlvdemux.js test.tlv
```

`DurationProbe` drives fast head/tail reads without owning a file or HTTP
client. Start it with the known file size, fulfill each object returned by
`nextRange()`, and pass the exact bytes to `pushRange()`. A successful
`duration()` has `status: "complete"`; failure remains explicit through
`state()` and `failure()` and never falls back to downloading the whole file.
The native `tlvdemux probe INPUT` command exercises the same protocol.

For precise recorded seek, call `startIndex(false)` before feeding the full
stream and `finalizeIndex()` at its real EOF. `seekPointsFor(targetUs)` returns
the surrounding RAP checkpoints. Reposition to `first.signallingOffset`, feed
from there, decode from the emitted RAP, and present the first frame at or after
the requested time.

The recording index has a lifecycle separate from the demux session. A VOD
scan starts in `building`; `finalizeIndex()` makes its duration and seek points
complete. Use `startIndex(true)` for a growing recording and finalize only when
the source has permanently stopped growing. `reposition()` preserves the
current index, whereas `reset()` or `selectService()` restarts an active index
from empty. `flush()` alone never finalizes it.

### Browser demo

Build the sibling `libaribhtml5` receiver SDK and `build-wasm/tlvdemux.js`, then
serve the repository root and open `/demo/`:

```sh
(cd ../libaribhtml5 && pnpm build:sdk)
node demo/server.mjs
```

The bundled development server supports the `206` and `Content-Range`
responses required by duration probing and recorded seek. Python's basic
`python3 -m http.server` is not suitable for this demo because it does not
provide the required Range behavior.

The demo accepts either a local MMTS file or an HTTP URL, probes its duration,
then plays the selected HEVC and AAC tracks through Media Source Extensions.
Every fresh playback entry starts at timestamp zero. The demo intentionally has
no preset seek-and-pause comparison buttons; later positioning is only an
explicit user seek.
Application resources collected by WASM are exposed to a sandboxed data-
broadcast iframe through the same-origin Service Worker VFS shipped by
`libaribhtml5`. The receiver API, video-plane handling, document preparation,
built-in ROM sounds, and remote-control behavior also come from
`libaribhtml5`; external application URLs remain blocked.
Local files use `Blob.slice()`; remote files require validated `206` and
`Content-Range` responses. Live mode skips duration probing and seeking, uses a
normal streaming `GET`, and exposes the Media Source as an unbounded timeline.
HTTP URLs that do not return a valid Range response automatically fall back to
Live mode.
The demo contains a deliberately small fMP4/MSE layer and does not depend on
mmts.js at runtime. Browser HEVC MSE support is still required.

Demuxing and fMP4 remuxing run in the public `worker/demux-worker-runtime.js`. The main
thread sends input chunks as transferable buffers and receives only MSE init
segments, media segments, subtitle payloads, application files, and small
control events. `worker-tlvdemux.mjs` owns the RPC facade and
`worker/demux-worker-runtime.js` is a self-contained classic Worker entry that
can also be bundled by a consumer's Worker loader. Keeping UI outside this
public pair lets consumers change presentation without copying the RPC or
worker-side demux lifecycle.

Run the repeatable WASM throughput benchmark with:

```sh
npm run benchmark:wasm -- build-wasm/tlvdemux.js test.tlv 268435456
```

It reports demux-only and demux-plus-MSE throughput, callback/segment counts,
output bytes, and maximum observed WASM heap size. See
[`docs/performance.md`](docs/performance.md) for the hot-path ownership map,
measurement guidance, and regression checklist.

## Current scope

Version 0.1 supports the ARIB broadcast subset exercised by the validation
streams: all four HCfB compressed-IP modes (`0x20`, `0x21`, `0x60`, `0x61`),
MMTP signalling and fragmented media, HEVC Annex B, AAC-LATM/LOAS, and ARIB
STD-B62 TTML. The recording helpers provide bounded duration probing, sparse RAP
indexing, and recording-relative repositioning. CAS/descrambling, decoder and
TTML rendering, persistent index serialization, and general-purpose ISO MMT are
outside the library's current scope.
