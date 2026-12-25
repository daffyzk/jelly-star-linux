# Fingerprint (Sunwave SW8233)

The Jelly Star has a Sunwave SW8233 sensor on the AP's SPI0, behind the TrustKernel TEE. Linux
reaches it through `/dev/jelly_tk_spi` and the `jelly_tk` module, which loads the TrustKernel
client and runs the sensor's SPI transfers in the secure world. A custom libfprint driver
(`sunwave_sw8233`) and userspace matcher (`sw8233_matcher`) implement enrollment and
verification; fprintd owns the templates and the lock screen authenticates through
`/etc/pam.d/omarchy-lock-fingerprint`.

**Status (2026-12-24): the sensor and lock-screen path work, but the comparison algorithm is
not good enough for security.** It can falsely accept non-enrolled fingers, and measurements
below show no usable threshold separates genuine touches from impostor touches. The code is
still a prototype; do not treat fingerprint unlock as a security boundary yet.

## Current pipeline

- The sensor produces a 52x40, 1-bit image at one comparator threshold per scan. One scan takes
  a fixed SPI frame read (~4 KB in 9-byte TEE transfers); the TA rejects transfers over 12
  bytes, so a full frame needs many round trips.
- The driver finds the finger with threshold `0x26`, estimates the comparator centre with
  `0x2e`, then scans seven ascending thresholds around that centre. The seven binary frames
  are summed into 52x40 counts (0..7).
- Preprocessing subtracts row and column medians, removes a sigma-3 Gaussian high-pass,
  smooths with sigma 1, clips at 2 standard deviations and normalizes to int8.
- Enrollment stores 10..20 quantized templates in the fprintd print data (maximum 20). The
  default is 10 and the sensor calibration app can set 10..20 through
  `/var/lib/jelly/fp-samples`.
- Verification searches rotations up to +-45 degrees in 6-degree steps and shifts up to +-16
  pixels, computes overlap-normalized correlation against each stored template and takes the
  best score. The acceptance threshold is currently 0.45.
- A verification captures in about 1.6 s on the phone (about 1.2 s in the seven threshold
  scans). The time is dominated by the TEE SPI transfer path, not matching.

The raw probes, templates and score CSV used for the measurements are private data under
`/root/fp/data/` on the phone and are intentionally not committed to this repository.

## Measured baseline (task 1)

Harness: 20 `fprintd-verify` trials per label against the enrolled right-index print. Scores
are the output of the matcher before thresholding.

| label | matched at threshold 0.45 | score min / median / max |
| :--- | ---: | ---: |
| genuine right-index | 20/20 | 0.497 / 0.786 / 0.915 |
| impostor right-middle | 17/20 | 0.293 / 0.774 / 0.918 |
| impostor left-index | 12/20 | 0.287 / 0.566 / 0.892 |

No threshold separates the classes: to reject every right-middle touch the threshold would
have to be above 0.918, which rejects all 20/20 genuine touches (100% false-reject rate). The
right-middle probes are statistically indistinguishable from the genuine right-index probes
against every enrolled template set, while the left-index probes split into two score
clusters; either the touch labels were mixed up during collection or the correlation matcher
is effectively aligning generic ridge texture instead of fingerprint identity.

A later lock-screen test confirmed a real false accept with a non-enrolled finger: the captured
probe scored 0.5801 against a right-middle template and was accepted at 0.45. The probe was
captured by the real sensor path (about 1.66 s capture, 1.21 s threshold scans).

## Why the correlation matcher fails

The images are small (52x40, about 5-7 ridge periods across the sensor) and the current
preprocessing keeps mostly band-passed ridge texture. Rotating and shifting over a large range
makes it easy for any two ridge patterns from the same hand to find a high-correlation pose.
The best score is then dominated by generic ridge orientation/frequency, not by the minutiae
that distinguish fingers.

Things tried on the collected data that did not separate genuine from impostor touches:

- sweeping rotation range, angle step, translation range, minimum overlap, coverage and
  normalization;
- summing or aggregating scores across the template set instead of taking the maximum;
- initial SIFT/OpenCV and minutiae-style feature matching prototypes.

## Lock policy mitigation

Because the matcher can be fooled, the lock screen path has a PIN policy on the phone (state
under `/run/jelly-fp-lock/`, owned by the user because the PAM helpers run as the desktop
user):

- first unlock after boot requires the PIN (`last_pin` is absent until a PIN unlock);
- PIN is required again if it has not been used for 48 hours;
- after 5 failed fingerprint tries in a row, fingerprint is refused until the PIN is entered;
- fingerprint is wired only into the lock screen PAM service, not sudo or polkit.

This policy limits damage but does not make the matcher acceptable.

## Next work

The main blocker is discrimination in the matcher:

- improve image quality/preprocessing, and measure whether more thresholds or frame averaging
  actually helps before spending the capture-time budget;
- evaluate a feature-based matcher on the same harness, using cleanly labelled genuine and
  impostor touches;
- record capture time and raw 7-threshold count images for each trial so preprocessing and
  matching changes can be compared offline;
- keep the lock policy in place while the matcher is being replaced.

Known integration issue: the sensor calibration app can report a D-Bus/polkit denial when
listing enrolled fingerprints (`net.reactivated.fprint.device.verify`), while `fprintd-list`
as root works; this needs a separate fix.

## Sensor capture mode (2026-12-25)

For matcher work the driver can record raw touches. The sensor calibration app's
"Sensor test → Sensor capture" page writes a label (`genuine`, `own-other`, `other-person`) to
`/var/lib/jelly/fp-capture` and runs fprintd verifies; while the label is set the driver saves
every touch to `/var/lib/jelly/fp-raw/<label>/NNNN.swr` (directory 0700, files 0600, root only)
plus `NNNN.swr.score` (matcher score, threshold, matched). Leaving the page clears the label;
an empty label file means normal operation.

- fprintd runs with `ProtectSystem=strict`, so the drop-in
  `/etc/systemd/system/fprintd.service.d/jelly-capture.conf` adds
  `ReadWritePaths=/var/lib/jelly/fp-raw`. Without it every save fails ("no free record name").
- In capture mode the finger is scanned at 15 thresholds (centre ±7) instead of 7; the normal
  7-threshold window is the middle of them, so matching is unchanged. A touch takes about 2.4 s.
- Record layout (little endian): `"SWR1"`, u8 version (1), u8 status (0 ok, 1 borderline,
  2 retry), u8 centre threshold, u8 finger_lo, u8 finger_n, u8 empty_lo, u8 empty_n, u8 0,
  f32 empty-sensor white fraction, f32 coarse white fraction, i64 threshold-scan µs, then
  finger_n frames and empty_n frames of 52x40 bytes (1 = white). empty_n is 0 in the current
  build (see below).
- Raw touches are biometric data: they stay on the phone and are never committed.

## What the raw data shows

- **The readout is binary.** Every pixel arrives as a 16-bit little-endian value, but only 0 or
  1023 ever appear: the comparator output at the threshold in reg 0x84. Grey levels exist only
  by sweeping the threshold, at about 0.17 s per scan (one 4160-byte frame is about 460
  TEE calls, because the SPI TA allows 12 bytes per transfer).
- **Per-pixel offsets are small and don't carry into finger images.** On an empty sensor the
  threshold at which each pixel flips spreads by about 1.4 steps (0x1a..0x22), and the same
  pixel varies by about 1.2 steps between sweeps. Its correlation with finger images is about
  0.05, and subtracting it made the images noisier. So the per-touch empty sweep was dropped.
- **15 levels show ridges clearly**, much better than the 7-level window. The image still has
  fixed sensor artefacts: dark vertical column lines and dotted horizontal rows, which a matcher
  has to ignore.
- A slow full sweep (about 12 s) is useless: the finger drifts and ridges smear.

## Why it works worse than stock Android

The hardware is likely not the main problem; the way Linux drives it is:

- **Missing stock calibration steps.** An earlier look at the stock trusted app (2026-12-19)
  found no single-scan grey mode: stock also builds grey levels from several 1-bit scans. But it
  does two things we don't: an "auto AGC scan" that picks the thresholds per touch from a
  histogram, and a per-row offset calibration (5-bit offsets written per row through the
  alternate register bank, batch header `52 ad`). The row offsets are the likely fix for the
  dotted-row and grid artefacts. Registers seen then: 0x84/0x83 move the comparator level
  (0x83 coarser), 0xe0 (scan time / integration) shifts it, 0x11/0x16 gain fields and 0xea had
  no visible effect.
- **The TEE path is slow.** Linux may move 12 bytes per secure-world call; the stock trusted app
  reads at full speed inside the secure world. This caps how many threshold levels are
  affordable per touch.
- **No gain/offset control.** The stock app very likely adjusts gain and offset per touch for
  contrast; we use fixed values from the init tables.
- **No real algorithm.** Vendors match small sensors with many enrolled touches and feature
  matching with a geometric check. The current matcher is whole-image correlation, which lets
  any two ridge patterns find a high-scoring pose (see above).

Real hardware limits: the sensing area is tiny (52x40 pixels), and there is no reachable
liveness or spoof detection.

## Plan

1. **Replicate the stock capture pipeline** (facts only from the stock trusted app: register
   numbers, values, sequence; nothing copied): the per-row offset calibration, the AGC histogram
   scan that picks thresholds per touch, and how many scans stock combines and how. Confirm
   again that no single-scan grey mode exists.
2. **Collect labelled touches** with Sensor capture, in whichever mode wins step 1: about 30 of
   the enrolled finger (varied placement and rotation), about 30 of other own fingers, and 10-20
   of another person.
3. **Offline test bench** on the collected data (genuine vs genuine, genuine vs others), with an
   artefact filter, comparing: the current correlation matcher, band-limited phase-only
   correlation with rotation estimation, a SIGFM-style keypoint matcher with a RANSAC
   geometric check, and NBIS as a baseline. Pick by measured false-accept and false-reject rates.
4. Put the winner into the driver and set the threshold from the measured distributions.

Expected outcome: much better than now, but with this sensing area probably still a convenience
unlock behind the PIN policy above, not a strong security boundary. The test bench gives the
real numbers.

Open-source matchers considered: NBIS (mindtct + bozorth3, in libfprint; needs more minutiae
than a 52x40 image holds), SourceAFIS (minutiae, full-size prints), SIGFM (keypoints + geometric
check, written for small Goodix/Elan sensors), band-limited phase-only correlation (published
for small or poor-quality images; plain C).
