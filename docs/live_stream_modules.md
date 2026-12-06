# Live stream modules

Windows watches the directory containing `config/stream.live` for writes and atomic replacements.
It coalesces bursts of changes and rechecks the file every ten seconds in case a notification was missed.
If directory notifications are unavailable, the host polls every 250 ms.
The sender pins a validated immutable bundle for one frame. It keeps the socket,
encoder, original rate guard, FEC, and session feedback state across updates.
A missing file at startup uses original sending. A missing or rejected update
leaves the running version alone. Publish Original explicitly to disable pacing.
No Moonlight changes are required.

## Publish from PowerShell

Run from the repository root. Supply `-ConfigDir` for other installations.
The script uses the local info log to verify acceptance, saves the preceding
bundle as `stream.live.previous`, and restores the file if acknowledgement fails.
Rollback swaps the two most recent successful policies. Keep info logging enabled.
Use one publisher at a time. Publishing affects all clients on this host.

```powershell
./tools/stream-live.ps1 -Mode Original
./tools/stream-live.ps1 -Mode Adaptive
./tools/stream-live.ps1 -Bundle ./experiment.live
./tools/stream-live.ps1 -Mode Rollback
```

## Write a bundle

Use UTF-8 text with a short ASCII name on the first line. The publisher adds a
unique suffix for acknowledgement. The following example halves the adaptive
budget, limits batch size, and adds two measurements.

```text
v1 trial
budget_us auto_us 0.5 *
batch packets 3 / 4 max
log on
metric waited_percent waited 100 * sent /
metric insufficient_per_1000_sent insufficient 1000 * sent /
```

Use exactly one of `original` and `budget_us EXPRESSION`. Original keeps the
existing batch size and adds no waits. Omit `batch` in adaptive mode to calculate
it from the new budget. Keep the network lines unchanged for diagnostics-only
updates. Each bundle replaces the complete policy. Lines starting with # are comments.

Expressions use postfix notation. Numbers and inputs push values. Operators
`+ - * / min max >` combine the last two operands. For example,
`level 1 > auto_us 500 if` selects auto_us when level exceeds 1 and 500 otherwise.
Both branches are evaluated. Up to 64 tokens per expression, 16 metrics and
16 KiB per file are accepted. There are no loops, native calls or file operations.

- Network inputs are fps, kbps (negotiated video rate), bytes (encoded frame),
  packets (including parity), level (0–3), auto_us and max_batch. Feedback
  continues to update level even while original sending is selected.
  The spread is capped at 72% of one interval and 12 ms. Invalid arithmetic,
  negative spread or a batch below one restores original scheduling for that frame.
- Diagnostic inputs are sent (final send attempts), failed, dropped (queue),
  reports, missing, insufficient, wait_ms (total optional sleep time), waited
  (frames with sleeps) and skips (bypassed sleeps). Missing and insufficient
  are unknown without client reports. Undefined metrics serialize as null.
  These counters cannot establish phone display FPS or end-to-end latency.

Inspect the stream diagnostics JSON or search sunshine.log for
`Video pacing session=`. A completed five-second window is logged on the next
sending window. Exclude mixed_versions and partial windows when comparing.
`log off` suppresses these summaries while retaining the diagnostics API.
Historical windows retain their formulas. New input sources, native processing
stages and protocol changes still require a host rebuild and restart.

## Automatic network protection

Run `./tools/stream-live.ps1 -Mode Automatic` to publish the four live rules
from `tools/automatic.live`. Original restores fixed FEC and no extra pacing.
Adaptive retains the earlier four-level pacing experiment. Use -Bundle for
custom policies and -Mode Rollback for the previous accepted bundle.

All four directives are optional and compiled with the rest of the bundle.
The sender evaluates them before splitting a frame into FEC blocks.
Replace any expression and republish without reconnecting. The sender retains
its observations across policy changes. Give feedback several seconds to settle.

| Directive | Output | When omitted |
| --- | --- | --- |
| congestion | A score from 0 to 1 | Zero |
| smooth | A continuous fraction of the 72% spread ceiling, used by budget_us auto_us | Legacy levels when pacing is enabled |
| fec_pct | Ordinary parity as a percentage of data packets, bounded to half through all of the configured rate | Configured rate, or 85% of it to fund standalone key_bonus |
| key_bonus | Up to 30 extra percentage points above configured FEC for IDR and reference recovery frames | Same policy as ordinary frames |

All expressions can read base (configured FEC percent), delay (filtered excess
control RTT in milliseconds), backlog (fraction of dequeues with another frame
pending), deficit and repair (reported insufficient and recoverable blocks per
frame, respectively). The last two are partial feedback, bounded to one and
smoothed every half second with a minimum denominator of eight frames. Silence
decays the evidence. It does not prove lossless reception. RTT samples expire
after three seconds. The other three directives also read busy, the congestion
result. This is a heuristic and cannot identify the actual bottleneck.

Zero configured FEC stays disabled. The host reserves at most 128 saved parity
packets per client and spends them on priority frames. Costs include per-block
rounding and negotiated minimum parity. An increase that would require a fifth
block is reduced. Credit may cross a five-second window, so compare totals over
an entire run. Switching to Original clears credit. The encoder bitrate stays
unchanged. This guard does not cap instantaneous traffic.

The network object in each diagnostic window contains average busy and strength,
ordinary_pct and priority_pct (requested rates before minimum parity), priority
and boosted frame counts, and planned parity_packets versus static_parity_packets.
Use strength for continuous pacing and avg_wait_ms for measured timer waits.

## Moonlight Android telemetry v1

A host advertising `SunshineTelemetryVersion=1` in serverinfo accepts the
client-to-host control message `0x5510` on the existing stream. Android sends
one best-effort encrypted message per second, independently of the overlay.
Older clients can stream without sending anything. No extra listener is needed.

The payload consists of fourteen unsigned 32-bit words in network byte order.
The first three are version (1), sequence (wraps modulo 2^32 per connection)
and actual interval in milliseconds. Remaining fields use 0xffffffff for
unknown. In order they are lost frames, total frames, incoming FPS × 100,
rendered FPS × 100, decode ms × 100, RTT ms × 100, jitter ms × 100, largest
frame-number gap in frames, largest render interval in ms, network loss
percent × 100 and age of the latest incoming frame in ms. The render interval
measures renderer output submissions, including an unfinished gap, not display
scanout. Sequence gaps indicate missing reports, not missing video frames.

The Troubleshooting page polls active sessions every second. The host tags
samples with its UTC receipt time and keeps up to eight reports per five-second
window in `client_samples`. The admin export and local log lines beginning with
`Moonlight telemetry session=` expose the individual samples. The live view
hides measurements after three seconds without a fresh report. Frame age is
separate: a live report can describe several seconds without a video frame.
Use the sum of lost frames divided by the sum of total frames over reported,
non-overlapping Android intervals. No frames means unknown loss. Compare
render gaps separately. These observations do not change the live policy.

## Selective video repair and extra FEC

Sunshine advertises `SunshineVideoRepairVersion=1` in serverinfo. A compatible
client sends control type `0x5511` on the authenticated encrypted connection.
The 12-byte request consists of version 1, a zero byte, a big-endian 16-bit RTP
base and a big-endian 64-bit bitmap. Bit i requests (base + i) modulo 65536.
A zero base and zero mask opt in without requesting packets. For example,
`0100fffe0000000000000005` requests 65534 and 0. Old clients need no cache.

The host retains up to 4096 original datagrams per opted-in connection (2048
bytes per datagram, valid for 100 ms). Repairs are sent unchanged to the same
video endpoint by a separate worker. At most two retries are admitted per
packet, at least 4 ms apart. Without `repair_auto`, the queue holds 128 requests. A burst allowance
starts at 64 packets and earns one retry per three original packets up to 128.
The local log's Video repair totals are cumulative per client. Only client
telemetry can establish actual delivered frames. A group that never arrives
cannot be identified by a per-group bitmap alone.

The optional live formula `fec_extra` is evaluated after ordinary and priority
allocation. Its result adds 0–40 percentage points above the selected parity
rate, capped at 100% and at four valid blocks. It is disabled for a zero FEC
configuration. This deliberately exceeds the static parity budget without
changing the negotiated encoder bitrate. It costs additional traffic. For
example, `fec_pct base` plus `fec_extra 20` raises a 20% base to 40% (before
rounding). Do not change the negotiated FEC config to run this experiment.
Examine received frame counts, report sequence gaps, render gaps, RTT and
the parity packet total before keeping higher redundancy.

Use `./tools/stream-live.ps1 -Mode Quality` for the high-redundancy profile
in `tools/quality.live`. With a 20% configured base it requests 60% parity.
It distributes even small frames over a target of 48% of a frame interval
or the larger automatic estimate, capped at 6 ms. This can increase traffic
by roughly a third compared with 20% parity at the same video bitrate, before
rounding, retransmissions and headers. It cannot guarantee delivery during
an outage. Roll back if queueing, stalls or phone loss increase.

## Automatic recovery

Publish `./tools/stream-live.ps1 -Mode Recovery` to load `tools/recovery.live`.
The optional line `repair_auto 52 45 12 4` applies to clients that already
advertise repair by sending 0x5511. Its four integer arguments are:

* Maximum refill per 100 original packets (10–75). Load and queue pressure
  reduce this rate. The 8–192 packet burst cap follows negotiated bitrate,
  packet size, frame cadence and control RTT.
* Arrival target in milliseconds (15–45). A resend must leave before the
  encoded frame age reaches this target less half the latest control RTT.
  This is an estimate. It excludes capture, encoding, decode and display.
* Maximum preference in milliseconds (0–12) for frames with fewer pending
  requests. Within two milliseconds of expiry earliest deadline wins.
  Pending requests are only an estimate of missing packets. Repeated requests
  for queued packets are suppressed and retries are spaced by 4–16 ms.
* Minimum streak of advancing, closely spaced reference invalidations (2–30)
  before requesting an IDR. Normal reference recovery continues immediately.
  An IDR prevents another escalation for at least 500 ms or eight frame periods,
  whichever is longer. It can temporarily increase traffic.

Removing the directive restores the original scheduler at the next frame.
Use `-Mode Rollback` for the previous bundle. Before reverting the executable
to a build without this directive, load a compatible bundle first.
The log splits rejection counts into missing, redundant, late, limited and
full. Expired counts refer to previously queued packets. Escalated counts
requests for an IDR, not confirmed displayed frames. Share and burst are
instantaneous limits, not cumulative counters.

## Responsive profile and repair observations

Use `./tools/stream-live.ps1 -Mode Responsive` for an extra pacing target of
at most 3 ms. This profile uses two additional inputs to the live smooth,
fec_pct, fec_extra and key_bonus expressions. The load input tracks compressed
video and successfully submitted repair bytes over 125 ms intervals relative
to the encoder target. It excludes parity, headers, unrelated traffic and
audio, so it is not a direct measurement of capacity. The phone_loss input
tracks the filtered client loss fraction from valid 0x5510 samples. It expires
to a neutral contribution after three seconds. This does not change raw loss
statistics or turn missing reports into zero loss in diagnostics.

On repair-capable streams Android 12.2.16 also sends encrypted control message
0x5512. Its eight network-order 32-bit words are version (1), sequence, cumulative
FEC timeouts, whole-group timeouts, queue capacity rejections, requested packets,
groups completed following a request, and the largest receive gap in milliseconds
during the reporting interval (0xffffffff when unknown). Group completion after a
request does not prove a resend caused recovery. Use the latest client_repair
entry per diagnostic window or the Moonlight repair session log. Compare deltas
within one connection only. Client deadlines and host pacing budgets exclude
unrelated network, scheduling, decoding and display latency.

The Responsive preset scales with the negotiated frame interval, packet count,
configured parity base and measured demand. At full video load it targets about
60% of the configured base parity percentage before client minima and rounding.
Its 3 ms host pacing ceiling is independent of frame rate and the Android
12.2.17 repair deadline of min(RTT + 12 ms, 42 ms). These are waiting budgets,
not a cap on input-to-display latency. Android 12.2.17 uses separate reliable
first-request and retry channels to avoid local throttling of repair feedback.
Both use the same 0x5511 payload. Delivery of repair requests cannot guarantee
video delivery through a receive outage longer than the deadline.
