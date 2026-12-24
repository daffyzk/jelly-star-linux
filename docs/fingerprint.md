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
