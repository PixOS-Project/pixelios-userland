## What and why
<!-- One concern. Link the issue that agreed it (required for a new board). -->

## Hardware evidence
<!-- Device, date, build id, exact observed output. "Not tested on hardware" is a valid answer. -->

## Bluejay (Pixel 6a) impact
<!-- Does the bluejay root change? How you checked (host tests, build log counts before and after).
     "No change to the bluejay root" is a valid answer only with that check. -->

## Safety checklist
- [ ] No write outside `userdata` (this repo only writes the output image)
- [ ] Host tests pass: `tools/test_*.py` (paste the last lines; drafts may skip this)
- [ ] One concern, under ~1500 added code lines and 40 files (larger work: an issue with a split plan first)
- [ ] No prebuilt binaries; everything builds from source
- [ ] Board-specific tweaks gated on `PIXOS_BOARD`; other boards' roots unchanged
- [ ] No serials, dumps, keys, firmware, IPSW content or Apple artifacts in the diff
- [ ] Constants cite their source; claims are tagged observed / read / guess
- [ ] AI assistance: what was generated, what a human checked
