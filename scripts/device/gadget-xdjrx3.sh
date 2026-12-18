#!/bin/bash
# ==============================================================================
# gadget-xdjrx3.sh - Pioneer DJ XDJ-RX3 USB OTG Composite Gadget Setup
# Configures USB Composite Gadget (MIDI + HID) (VID: 0x2b73, PID: 0x003a)
# Uses standard Windows class drivers (usbaudio.sys / hidusb.sys)
# DOES NOT trigger proprietary XDJ-RX3Audio64.sys (prevents BSOD 0x3B)
# ==============================================================================

set -e

CONFIGFS_ROOT="/sys/kernel/config"
GADGET_DIR="$CONFIGFS_ROOT/usb_gadget/xdjrx3"

start_gadget() {
    echo "[gadget] Loading USB gadget kernel modules..."
    modprobe libcomposite 2>/dev/null || true
    modprobe usb_f_midi 2>/dev/null || true
    modprobe usb_f_hid 2>/dev/null || true

    # Mount configfs if not already mounted
    if [ ! -d "$CONFIGFS_ROOT/usb_gadget" ]; then
        mount -t configfs none "$CONFIGFS_ROOT"
    fi

    if [ -d "$GADGET_DIR" ]; then
        echo "[gadget] Existing gadget found, cleaning up first..."
        stop_gadget
    fi

    echo "[gadget] Creating XDJ-RX3 Composite USB Gadget (PID 0x003a)..."
    mkdir -p "$GADGET_DIR"
    cd "$GADGET_DIR"

    # Pioneer DJ XDJ-RX3 USB IDs (Safe 0x003a avoids buggy audio kernel driver)
    echo 0x2b73 > idVendor
    echo 0x003a > idProduct
    echo 0x0120 > bcdDevice
    echo 0x0200 > bcdUSB

    # Standard USB Composite Device
    echo 0xef > bDeviceClass
    echo 0x02 > bDeviceSubClass
    echo 0x01 > bDeviceProtocol

    # Device descriptor strings
    mkdir -p strings/0x409
    echo "100000000000"          > strings/0x409/serialnumber
    echo "Pioneer DJ Corporation" > strings/0x409/manufacturer
    echo "XDJ-RX3"                > strings/0x409/product

    # USB Configuration
    mkdir -p configs/c.1/strings/0x409
    echo "Pioneer XDJ-RX3 USB" > configs/c.1/strings/0x409/configuration
    echo 500 > configs/c.1/MaxPower

    # 1. MIDI Function (Class-compliant USB MIDI)
    echo "[gadget] Configuring USB MIDI..."
    mkdir -p functions/midi.usb0
    echo "XDJ-RX3" > functions/midi.usb0/id
    echo 1 > functions/midi.usb0/in_ports
    echo 1 > functions/midi.usb0/out_ports
    ln -s functions/midi.usb0 configs/c.1/

    # 2. HID Function (64-byte Vendor-Defined Report)
    echo "[gadget] Configuring Vendor HID..."
    mkdir -p functions/hid.usb0
    echo 0 > functions/hid.usb0/subclass
    echo 0 > functions/hid.usb0/protocol
    echo 64 > functions/hid.usb0/report_length
    printf '\x06\x00\xff\x09\x01\xa1\x01\x15\x00\x26\xff\x00\x75\x08\x95\x40\x09\x01\x81\x02\x09\x01\x91\x02\xc0' > functions/hid.usb0/report_desc
    ln -s functions/hid.usb0 configs/c.1/

    # Bind to UDC (prefer dummy_udc.0 for USB-over-Network, fallback to hardware UDC)
    if [ -e "/sys/class/udc/dummy_udc.0" ]; then
        UDC="dummy_udc.0"
    else
        UDC=$(ls /sys/class/udc 2>/dev/null | head -n 1)
    fi
    if [ -z "$UDC" ]; then
        echo "[gadget] ERROR: No UDC controller found in /sys/class/udc!"
        return 1
    fi

    echo "[gadget] Binding gadget to UDC: $UDC..."
    echo "$UDC" > UDC
    echo "[gadget] XDJ-RX3 Composite Gadget bound successfully!"

    # Allow non-root access to /dev/hidg0
    sleep 0.5
    if [ -e /dev/hidg0 ]; then
        chmod 666 /dev/hidg0
        echo "[gadget] /dev/hidg0 created with permissions 0666."
    fi
}

stop_gadget() {
    if [ -d "$GADGET_DIR" ]; then
        echo "[gadget] Stopping XDJ-RX3 USB Gadget..."
        cd "$GADGET_DIR"
        if [ -f UDC ] && [ -n "$(cat UDC 2>/dev/null)" ]; then
            echo "" > UDC 2>/dev/null || true
        fi
        rm -f configs/c.1/midi.usb0 2>/dev/null || true
        rm -f configs/c.1/hid.usb0 2>/dev/null || true
        rmdir configs/c.1/strings/0x409 2>/dev/null || true
        rmdir configs/c.1 2>/dev/null || true
        rmdir functions/midi.usb0 2>/dev/null || true
        rmdir functions/hid.usb0 2>/dev/null || true
        rmdir strings/0x409 2>/dev/null || true
        cd "$CONFIGFS_ROOT/usb_gadget"
        rmdir "$GADGET_DIR" 2>/dev/null || true
        echo "[gadget] Gadget removed."
    fi
}

case "$1" in
    start)
        start_gadget
        ;;
    stop)
        stop_gadget
        ;;
    restart)
        stop_gadget
        sleep 1
        start_gadget
        ;;
    status)
        if [ -d "$GADGET_DIR" ] && [ -n "$(cat $GADGET_DIR/UDC 2>/dev/null)" ]; then
            echo "XDJ-RX3 USB Gadget is ACTIVE (UDC: $(cat $GADGET_DIR/UDC))"
            ls -la /dev/hidg* 2>/dev/null || true
        else
            echo "XDJ-RX3 USB Gadget is INACTIVE"
        fi
        ;;
    *)
        echo "Usage: $0 {start|stop|restart|status}"
        exit 1
        ;;
esac
