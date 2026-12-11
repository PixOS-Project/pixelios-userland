# shellcheck shell=bash
# Sourced by tools/build-ios-root-rootless.sh (and by tools/test_fsck_settle.py): repair the built HFS+ volume until fsck_hfs
# rewrites nothing, then require its read-only check to pass.
#
#   fsck_settle VOLUME     0 = clean, 1 = not clean (do NOT flash). FSCK_HFSPLUS names the fsck binary (default fsck.hfsplus).
#
# Linux hfsplus decomposes some non-ASCII names differently from Apple's tables, so fsck_hfs rewrites them (as mkiosroot.sh does).
# One repair can make the next one necessary: repeat the repair pass until a pass leaves the image byte-identical (at most 3
# passes). "settled" is set only by that break, never by running out of passes, so a volume whose repairs never stopped cannot
# take the exception below.
fsck_settle() {
	local vol=$1 fsck=${FSCK_HFSPLUS:-fsck.hfsplus} before after pass settled=0 out other
	before=$(sha256sum "$vol" | cut -d' ' -f1)
	for pass in 1 2 3; do
		"$fsck" -f -y "$vol" | grep -v 'Illegal name' | tail -3 || true
		after=$(sha256sum "$vol" | cut -d' ' -f1)
		if [[ $after == "$before" ]]; then
			settled=1
			break
		fi
		before=$after
	done
	if out=$("$fsck" -f -n "$vol" 2>&1); then
		return 0
	fi
	# Ubuntu 26.04's hfsprogs build (540.1.linux3-6build1) reports "Volume header needs minor repair (1, 0)" for EVERY
	# journaled volume it verifies read-only, including one it just created itself and one its own repair pass (-y) has
	# just called OK (observed 2026-11-01; reproduce: mkfs.hfsplus -s -J x.img <any size>, then fsck.hfsplus -f -n x.img).
	# Debian 13's build does not. Accept exactly that one complaint, and only when the last repair pass rewrote no byte
	# (fsck had nothing left to fix); any other complaint, or repairs that never settled, still stop the build.
	other=$(printf '%s\n' "$out" | grep -E 'needs repair|corrupt|Illegal|Invalid|rror' \
		| grep -vxF -e "   Volume header needs minor repair" -e "(1, 0)" \
			-e "** The volume iOSRoot was found corrupt and needs to be repaired." || true)
	if [[ $settled == 1 && -z $other ]] \
	   && printf '%s\n' "$out" | grep -qxF "   Volume header needs minor repair" \
	   && printf '%s\n' "$out" | grep -qxF "(1, 0)"; then
		echo "   fsck: only this hfsprogs build's read-only false positive (journaled volume; repair pass $pass changed no byte)"
		return 0
	fi
	if [[ $settled == 0 ]]; then
		echo "error: $vol: 3 repair passes, each still rewrote the volume; it is not clean: do NOT flash it" >&2
	else
		echo "error: $vol is not clean after the build: do NOT flash it" >&2
	fi
	printf '%s\n' "$out" | tail -5 >&2
	return 1
}
