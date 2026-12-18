#!/bin/sh
# uninstall-mods.sh — remove the XDJ-RX3 performance mod suite from a deployed unit.
#
# The mods live in two places on a running device:
#   * the deploy root    /opt/rblive4/mods.conf and /opt/rblive4/load-mods.sh
#   * the chroot         $RB_CHROOT/root/pdj/librx3_core.so and the mod assets
#                        (rx3-*.rgb565 textures, rx3-samples.ini, rx3-beatjump.ini,
#                         samples/, roll/, rx3-stems*)
#
# A clean install now ships NONE of these (build-chroot.sh no longer stages them,
# and start-rb.sh no longer sources load-mods.sh), so on a fresh unit this script
# is a no-op. It exists to undo the mods on a unit that was deployed before they
# were removed: strip the files that earlier builds or manual steps placed there.
#
# It is safe against a STALE deployed start-rb.sh: that script's load-mods source
# is guarded by `if [ -f load-mods.sh ]`, which becomes false once this removes the
# file, and its RB_LD_PRELOAD is the stock rb.conf list (the mod .so was never in
# it — load-mods.sh injected it at runtime, and that file is gone too). So rbp
# simply comes back up stock on the next start.
#
# Run as root on the unit, dry-run first:
#
#   sh /opt/rblive4/uninstall-mods.sh --dry-run   # print every action, change nothing
#   sh /opt/rblive4/uninstall-mods.sh            # do it
#
# After removing the files, restart the player so the running rbp (which may still
# hold the .so mapped) drops it:  systemctl restart rblive4
#
# This is a SEPARATE step from uninstall.sh: that one removes rblive4 entirely;
# this one keeps the install and only takes the mods off it.

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
[ -f "$HERE/lib.sh" ] && . "$HERE/lib.sh"

DEPLOY="${RB_DEPLOY_ROOT:-/opt/rblive4}"

DRY_RUN=0
while [ $# -gt 0 ]; do
    case "$1" in
        --dry-run) DRY_RUN=1 ;;
        --yes|-y|--force) : ;;
        --help|-h)
            echo "usage: uninstall-mods.sh [--dry-run]"
            echo "  --dry-run   print every action and change nothing; run this first"
            exit 0
            ;;
        *)
            echo "uninstall-mods: ERROR: unknown argument: $1" >&2
            exit 1
            ;;
    esac
    shift
done

say()  { echo "uninstall-mods: $*"; }
warn() { echo "uninstall-mods: WARNING: $*" >&2; }

# dry-run-aware removal: every destructive act goes through this one wrapper,
# so --dry-run cannot be half-implemented (see uninstall.sh's note on x_rm).
x_rm() {
    if [ "$DRY_RUN" = 1 ]; then
        say "would remove: $*"
    else
        rm -rf "$@"
    fi
}

[ "$(id -u)" = "0" ] || { warn "must run as root to modify $DEPLOY and the chroot."; }

# Resolve the chroot root the same way every other launcher script does, so the
# purge targets the deploy actually on this unit, not a hard-coded path. lib.sh
# (if present) sets RB_DEPLOY_ROOT / RB_CHROOT and rb_require_chroot() sanity-checks
# the chroot path before anything destructive touches it. Without lib.sh we fall
# back to the defaults rb.conf itself uses.
if [ -f "$HERE/lib.sh" ]; then
    rb_load_conf 2>/dev/null || true
    [ -n "${RB_CHROOT:-}" ] && rb_require_chroot 2>/dev/null || true
fi
DEPLOY="${RB_DEPLOY_ROOT:-/opt/rblive4}"
CHROOT="${RB_CHROOT:-$DEPLOY/rbx3-run}"
PDJ="$CHROOT/root/pdj"

echo "uninstall-mods: deploy root = $DEPLOY"
echo "uninstall-mods: chroot      = $CHROOT"
[ -d "$CHROOT" ] || warn "$CHROOT does not exist; will only clear the deploy-root files."

# --- deploy-root mod files ----------------------------------------------------
# A stale deployed start-rb.sh sources these by path; removing them is what
# disarms the runtime injection. mods.conf is sourced by load-mods.sh, so both
# go together.
for f in "$DEPLOY/load-mods.sh" "$DEPLOY/mods.conf"; do
    [ -e "$f" ] && x_rm "$f"
done

# --- chroot mod library and assets --------------------------------------------
# librx3_core.so is the whole mod suite as one shared object; the rx3-* assets
# are the textures and per-feature ini files the suite loads at runtime.
#
# librx3_core.so is NOT part of rb.conf's RB_LD_PRELOAD — it was injected at
# runtime by load-mods.sh (now removed above) — so deleting the .so and the
# assets leaves rbp running its stock preload set. Nothing in the stock shims
# references these files.
if [ -d "$PDJ" ]; then
    [ -f "$PDJ/librx3_core.so" ] && x_rm "$PDJ/librx3_core.so"
    [ -f "$PDJ/librx3_stems.so" ] && x_rm "$PDJ/librx3_stems.so"

    # Mod texture atlases and glyph sets (rgb565), dropped into root/pdj by
    # deploy_assets.py. The glob is deliberately specific: rx3-*.rgb565, and the
    # two named ini files. It must NOT touch the stock rbp assets.
    for a in rx3-*.rgb565 rx3-samples.ini rx3-beatjump.ini; do
        [ -e "$PDJ/$a" ] && x_rm "$PDJ/$a"
    done

    # Per-feature runtime directories the mods create at their own paths.
    [ -d "$PDJ/samples" ] && x_rm "$PDJ/samples"
    [ -d "$PDJ/roll" ] && x_rm "$PDJ/roll"
else
    warn "$PDJ does not exist; skipping the chroot asset purge."
fi

# Runtime scratch the mods leave in /tmp (recreated on next boot if the .so ever
# returns). Harmless to clear; done for tidiness, not correctness.
for t in /tmp/rx3-stems /tmp/rx3-stems-index.txt /tmp/rx3-stems.log /tmp/rx3-patch.state; do
    [ -e "$t" ] && x_rm "$t"
done

if [ "$DRY_RUN" = 1 ]; then
    say "dry run complete — nothing was changed."
else
    say "mod artifacts removed. Restart the player to drop a running copy:"
    say "  systemctl restart rblive4"
fi
