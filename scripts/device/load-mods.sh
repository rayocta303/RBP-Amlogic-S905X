#!/bin/sh
# SPDX-License-Identifier: MIT
# load-mods.sh — translates /opt/rblive4/mods.conf into RX3_* mod environment variables
# and configures librx3_core.so in RB_LD_PRELOAD.

MOD_CONF="${RB_DEPLOY_ROOT:-/opt/rblive4}/mods.conf"
[ -f "$MOD_CONF" ] && . "$MOD_CONF"

# Default fallback if unset
MOD_CORE="${MOD_CORE:-1}"
RX3_CORE="${RX3_CORE:-toolkit}"
TOOLKIT_ENV="${RB_DEPLOY_ROOT:-/opt/rblive4}/toolkit.env"
if [ "$RX3_CORE" = "toolkit" ] && [ -f "${RB_CHROOT:-/opt/rblive4/rbx3-run}/root/pdj/toolkit/librx3_core.so" ]; then
    CORE_LIB="/root/pdj/toolkit/librx3_core.so"
else
    CORE_LIB="/root/pdj/librx3_core.so"
fi
CORE_FILE="${RB_CHROOT:-/opt/rblive4/rbx3-run}$CORE_LIB"

MOD_ENV_ARGS=""

add_env() {
    export "$1=$2"
}

if [ "$MOD_CORE" = "1" ] && [ -f "$CORE_FILE" ]; then
    # librx3_core.so MUST go LAST in RB_LD_PRELOAD (constructors run in reverse
    # order, so the toolkit hooks solveCoordToKey first).
    case ":$RB_LD_PRELOAD:" in
        *":$CORE_LIB:"*) ;;
        *)
            RB_LD_PRELOAD="${RB_LD_PRELOAD:+$RB_LD_PRELOAD:}$CORE_LIB"
            ;;
    esac

    # Source toolkit.env if staged by scripts/rk3399/toolkit/stage-toolkit.py
    if [ "$RX3_CORE" = "toolkit" ] && [ -f "$TOOLKIT_ENV" ]; then
        . "$TOOLKIT_ENV"
        for _k in $(sed -n 's/^export \([A-Za-z0-9_]*\)=.*/\1/p' "$TOOLKIT_ENV"); do
            eval "_v=\${$_k:-}"
            add_env "$_k" "$_v"
        done
    fi

    # Build RX3_RUNTIME_MODULE_SET ("<on>|<off>") for rx3-toolkit modules
    if [ -z "${RX3_RUNTIME_MODULE_SET:-}" ]; then
        _tk_on=""
        _tk_off="samples colorfx-dual"
        [ "${MOD_KEYSHIFT:-1}" = "1" ] && _tk_on="$_tk_on keyshift" || _tk_off="$_tk_off keyshift"
        [ "${MOD_KEY_SYNC:-1}" = "1" ] && _tk_on="$_tk_on key-sync" || _tk_off="$_tk_off key-sync"
        [ "${MOD_KEY_MATCH:-1}" = "1" ] && _tk_on="$_tk_on key-match" || _tk_off="$_tk_off key-match"
        [ "${MOD_EFFECTIVE_KEY:-1}" = "1" ] && _tk_on="$_tk_on effective-key" || _tk_off="$_tk_off effective-key"
        [ "${MOD_STEMS:-1}" = "1" ] && _tk_on="$_tk_on stems" || _tk_off="$_tk_off stems"
        [ "${MOD_BROWSE_COLUMNS:-1}" = "1" ] && _tk_on="$_tk_on browse-columns" || _tk_off="$_tk_off browse-columns"
        [ "${MOD_SEARCH_LATIN:-1}" = "1" ] && _tk_on="$_tk_on search-latin" || _tk_off="$_tk_off search-latin"
        [ "${MOD_THEME_WHITE:-1}" = "1" ] && _tk_on="$_tk_on theme-white" || _tk_off="$_tk_off theme-white"
        [ "${MOD_BEATFX_EQ:-1}" = "1" ] && _tk_on="$_tk_on beatfx-eq" || _tk_off="$_tk_off beatfx-eq"
        [ "${MOD_TOUCH_CUE:-1}" = "1" ] && _tk_on="$_tk_on touch-cue" || _tk_off="$_tk_off touch-cue"
        [ "${MOD_ASSHOLE_MODE:-1}" = "1" ] && _tk_on="$_tk_on asshole-mode" || _tk_off="$_tk_off asshole-mode"
        [ "${MOD_NOW_PLAYING:-1}" = "1" ] && _tk_on="$_tk_on now-playing" || _tk_off="$_tk_off now-playing"
        [ "${MOD_LOGO:-0}" = "1" ] && _tk_on="$_tk_on logo" || _tk_off="$_tk_off logo"
        [ "${MOD_TRACK_RAMCACHE:-1}" = "1" ] && _tk_on="$_tk_on track-ramcache" || _tk_off="$_tk_off track-ramcache"
        add_env "RX3_RUNTIME_MODULE_SET" "${_tk_on# }|$_tk_off"
    fi

    # Pad Glyph Atlases
    add_env "RX3_PAD_ATLAS" "/root/pdj/rx3-glyph-atlas-dark.rgb565"
    add_env "RX3_PAD_ATLAS_LIGHT" "/root/pdj/rx3-glyph-atlas-light.rgb565"

    # Harmonic Mixing
    [ "${MOD_KEYSHIFT:-1}" = "1" ] && add_env "RX3_KEYSHIFT" "1"
    [ "${MOD_KEY_SYNC:-1}" = "1" ] && {
        add_env "RX3_KEY_SYNC" "1"
        add_env "RX3_KEY_SYNC_RANGE" "${MOD_KEY_SYNC_RANGE:-1}"
        add_env "RX3_KEY_SYNC_MODE" "${MOD_KEY_SYNC_MODE:-identical}"
    }
    [ "${MOD_KEY_MATCH:-1}" = "1" ] && {
        add_env "RX3_KEY_MATCH" "1"
        add_env "RX3_KEY_MATCH_RULES" "${MOD_KEY_MATCH_RULES:-2}"
    }

    # Sound Color FX
    [ "${MOD_COLORFX_DUAL:-1}" = "1" ] && add_env "RX3_COLORFX_DUAL" "1"

    # Track RAM Cache & USB/LINK Unplug Resilience
    [ "${MOD_TRACK_RAMCACHE:-1}" = "1" ] && add_env "RX3_TRACK_RAMCACHE" "1"

    # Sampler & Stems
    [ "${MOD_SAMPLES:-1}" = "1" ] && {
        add_env "RX3_SAMPLES_CONFIG" "/root/pdj/rx3-samples.ini"
        add_env "RX3_SAMPLES_DIR" "/root/pdj/samples"
    }
    [ "${MOD_STEMS:-1}" = "1" ] && {
        mkdir -p /tmp/rx3-stems 2>/dev/null
        add_env "RX3_STEMS_DIR" "/tmp/rx3-stems"
    }
    [ "${MOD_STEMS_LOCAL:-1}" = "1" ] && {
        mkdir -p /tmp/stems-local 2>/dev/null
        add_env "RX3_STEMS_LOCAL" "1"
    }

    # RMX-1000 Roll & Scene
    [ "${MOD_RMX_ROLL:-1}" = "1" ] && {
        add_env "RX3_RMX_ROLL" "1"
        add_env "RX3_RMX_SOUNDS" "/root/pdj/roll"
        add_env "RX3_RMX_ROLL_MODE" "${MOD_RMX_ROLL_MODE:-aux}"
        add_env "RX3_RMX_ROLL_PADS" "beat-loop"
        add_env "RX3_RMX_ROLL_PAD_LIGHTS" "1"
        add_env "RX3_RMX_ROLL_PANEL" "1"
    }
    [ "${MOD_RMX_SCENE:-1}" = "1" ] && {
        add_env "RX3_RMX_SCENE" "1"
        add_env "RX3_RMX_SCENE_TYPE" "${MOD_RMX_SCENE_TYPE:-hpf}"
    }

    # Beat Jump Custom
    if [ "${MOD_BEATJUMP_CUSTOM:-1}" = "1" ]; then
        BJ_INI="${RB_CHROOT:-/opt/rblive4/rbx3-run}/root/pdj/rx3-beatjump.ini"
        if [ ! -f "$BJ_INI" ]; then
            printf 'version=1\npad9=-8\npad10=+8\npad11=-16\npad12=+16\npad13=-32\npad14=+32\npad15=-64\npad16=+64\n' > "$BJ_INI" 2>/dev/null || true
        fi
        add_env "RX3_BEATJUMP_CONFIG" "/root/pdj/rx3-beatjump.ini"
    fi

    # Display & Browser
    [ "${MOD_THEME_WHITE:-1}" = "1" ] && {
        add_env "RX3_THEME" "${MOD_THEME_MODE:-s}"
        add_env "RX3_THEME_BAR" "1"
    }
    [ "${MOD_BROWSE_COLUMNS:-1}" = "1" ] && {
        add_env "RX3_BROWSE_COLUMNS" "1"
        add_env "RX3_BROWSE_FIELD" "${MOD_BROWSE_FIELD:-13}"
    }
    [ "${MOD_BROWSE_LONGPRESS:-1}" = "1" ] && add_env "RX3_BROWSE_LONGPRESS" "1"
    [ "${MOD_SEARCH_LATIN:-1}" = "1" ] && add_env "RX3_SEARCH_LATIN" "1"
    [ "${MOD_ASSHOLE_MODE:-1}" = "1" ] && add_env "RX3_ASSHOLE_MODE" "1"
    [ "${MOD_LOGO:-0}" = "1" ] && add_env "RX3_LOGO" "1"

    # Streaming / Now Playing
    [ "${MOD_NOW_PLAYING:-1}" = "1" ] && {
        add_env "RX3_NOW_PLAYING" "1"
        [ "${MOD_NET_ANNOUNCE:-1}" = "1" ] && add_env "RX3_NET_ANNOUNCE" "1"
    }

    echo "load-mods: performance core enabled with librx3_core.so"
else
    echo "load-mods: performance core disabled (MOD_CORE=$MOD_CORE)"
fi

