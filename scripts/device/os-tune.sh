#!/bin/sh
for gov in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    [ -w "$gov" ] && echo performance > "$gov" 2>/dev/null || true
done
for irq in /proc/irq/*/smp_affinity; do
    case "$irq" in
        */51/*) echo 0c > "$irq" 2>/dev/null || true ;;
    esac
done
