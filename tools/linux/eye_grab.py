#!/usr/bin/env python3
"""Frames from the XREAL Eye, read straight off USB as the sunpin/xreal-eye-android app does.

    /tmp/nraxr-venv/bin/python tools/linux/eye_grab.py --list           # needs pyusb (pip) and libusb-1.0
    /tmp/nraxr-venv/bin/python tools/linux/eye_grab.py mjpeg 1920x1080 --seconds 3 --out /tmp/eye

Run tools/linux/eye.py uvc on first. Linux's uvcvideo finds the camera (/dev/video0, HEVC and MJPEG)
but no frame ever comes: the glasses start the sensor only after a SET_INTERFACE with alternate
setting 1 on the streaming interface, which has no setting 1 (its bulk endpoint is in setting 0),
so the kernel driver never sends it; and they give up on the camera if it isn't opened within
seconds of re-plugging (aloim-eye-android's guide). This takes the two UVC interfaces from uvcvideo, sends that
request, then the usual UVC probe and commit, reads the bulk endpoint and puts uvcvideo back after.

Each frame is written as <out>/NNNNN.jpg (or .hevc, the access unit) and <out>/frames.csv keeps the
host time it completed, its size and the payload header's PTS and SCR (the device's clock), which is
what lines frames up with the IMU.
"""
import argparse
import os
import struct
import sys
import time

import usb.core
import usb.util

VENDOR, PRODUCT = 0x3318, 0x043E
CC_VIDEO, SC_CONTROL, SC_STREAMING = 0x0E, 0x01, 0x02
SET_CUR, GET_CUR = 0x01, 0x81
PROBE, COMMIT = 1, 2
SUBTYPES = {0x04: "uncompressed", 0x06: "mjpeg", 0x10: "frame-based", 0x12: "frame-based"}  # format descriptors
FRAME_SUBTYPES = {0x07, 0x11, 0x05}


def formats(intf):
    """[(codec, format index, frame index, width, height)] from the streaming interface's descriptors."""
    raw, out, fmt, codec, i = bytes(intf.extra_descriptors), [], None, None, 0
    while i + 2 < len(raw):
        n = raw[i]
        if n < 3:
            break
        if raw[i + 1] == 0x24:
            sub = raw[i + 2]
            if sub in SUBTYPES:
                fmt, codec = raw[i + 3], SUBTYPES[sub]
                if sub != 0x06:  # the guid starts with the fourcc
                    codec = raw[i + 5:i + 9].decode("ascii", "replace").strip("\0").lower() or codec  # guid's fourcc
            elif sub in FRAME_SUBTYPES and fmt:
                w, h = struct.unpack_from("<HH", raw, i + 5)
                out.append((codec, fmt, raw[i + 3], w, h))
        i += n
    return out


def find(camera=0):
    """Camera 0 is the RGB one (HEVC, MJPEG), 1 the tracking one (YUYV 512x378), when both are on."""
    dev = usb.core.find(idVendor=VENDOR, idProduct=PRODUCT)
    if dev is None:
        raise SystemExit("no XREAL 1S on USB")
    cfg = dev.get_active_configuration()
    vcs = [i for i in cfg if i.bInterfaceClass == CC_VIDEO and i.bInterfaceSubClass == SC_CONTROL and i.bAlternateSetting == 0]
    vss = [i for i in cfg if i.bInterfaceClass == CC_VIDEO and i.bInterfaceSubClass == SC_STREAMING and i.bAlternateSetting == 0]
    if len(vss) <= camera:
        raise SystemExit(f"no camera {camera}: run tools/linux/eye.py uvc on first")
    vc, vs = (vcs[camera] if len(vcs) > camera else None), vss[camera]
    ep = next(e for e in vs if usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_IN)
    return dev, vc, vs, ep


def control(dev, request, selector, intf, data_or_len):
    kind = 0x21 if request == SET_CUR else 0xA1
    return dev.ctrl_transfer(kind, request, selector << 8, intf, data_or_len, timeout=2000)


def probe(fmt, frame, fps, size):
    b = bytearray(size)
    struct.pack_into("<HBBI", b, 0, 1, fmt, frame, int(10_000_000 / fps))
    return b


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("codec", nargs="?", default="mjpeg")
    ap.add_argument("size", nargs="?", default="1920x1080")
    ap.add_argument("--fps", type=float, default=60)
    ap.add_argument("--seconds", type=float, default=3)
    ap.add_argument("--out", default="/tmp/eye")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--camera", type=int, default=0, help="0 RGB, 1 tracking")
    a = ap.parse_args(argv[1:])

    dev, vc, vs, ep = find(a.camera)
    modes = formats(vs)
    if a.list:
        for m in modes:
            print(f"{m[0]:6} format {m[1]} frame {m[2]}: {m[3]}x{m[4]}")
        return 0
    w, h = map(int, a.size.split("x"))
    mode = next((m for m in modes if m[0].startswith(a.codec[:4]) and (m[3], m[4]) == (w, h)), None)
    if mode is None:
        raise SystemExit(f"no {a.codec} {a.size}; --list shows what there is")

    taken = []
    for intf in (vc, vs):
        if intf is not None and dev.is_kernel_driver_active(intf.bInterfaceNumber):
            dev.detach_kernel_driver(intf.bInterfaceNumber)
            taken.append(intf.bInterfaceNumber)
    try:
        for intf in (vc, vs):
            if intf is not None:
                usb.util.claim_interface(dev, intf.bInterfaceNumber)
        n = vs.bInterfaceNumber
        try:
            dev.ctrl_transfer(0x01, 0x0B, 1, n, None, timeout=2000)  # SET_INTERFACE alt 1: what starts the sensor
            print("SET_INTERFACE 1: ok")
        except usb.core.USBError as e:
            print(f"SET_INTERFACE 1: {e}")
        size = 34
        try:
            control(dev, SET_CUR, PROBE, n, probe(mode[1], mode[2], a.fps, size))
        except usb.core.USBError:
            size = 26
            control(dev, SET_CUR, PROBE, n, probe(mode[1], mode[2], a.fps, size))
        got = bytes(control(dev, GET_CUR, PROBE, n, size))
        control(dev, SET_CUR, COMMIT, n, got)
        try:
            dev.ctrl_transfer(0x01, 0x0B, 1, n, None, timeout=2000)  # and after the commit (aloim's guide)
        except usb.core.USBError as e:
            print(f"SET_INTERFACE 1 after commit: {e}")
        _, fi, fr, interval = struct.unpack_from("<HBBI", got, 0)
        max_frame, max_payload = struct.unpack_from("<II", got, 18)
        print(f"committed {mode[0]} {w}x{h} format {fi} frame {fr}, {10_000_000 / interval:.1f} fps, "
              f"frames up to {max_frame} B, payloads up to {max_payload} B")

        os.makedirs(a.out, exist_ok=True)
        ext = {"mjpeg": "jpg", "hevc": "hevc"}.get(mode[0], mode[0])
        log = open(os.path.join(a.out, "frames.csv"), "w")
        log.write("index,host_ns,bytes,pts,scr_stc,scr_sof\n")
        buf, fid, pts, scr, count, t0 = bytearray(), None, None, (None, None), 0, time.monotonic()
        first = None
        read_size = 65536  # one payload a read; aloim's guide: 16 KB cuts key frames, 256 KB reads get nothing
        while time.monotonic() - t0 < a.seconds:
            try:
                data = bytes(dev.read(ep.bEndpointAddress, read_size, timeout=1000))
            except usb.core.USBTimeoutError:
                print("no data for 1 s")
                continue
            if len(data) < 2 or data[0] < 2 or data[0] > len(data):
                buf += data  # a continuation without its own header
                continue
            hl, info = data[0], data[1]
            new_fid = info & 1
            if fid is not None and new_fid != fid and buf:
                count = save(a.out, ext, buf, count, pts, scr, log)
            fid = new_fid
            if info & 0x04 and hl >= 6:
                pts = struct.unpack_from("<I", data, 2)[0]
            if info & 0x08 and hl >= 12:
                scr = struct.unpack_from("<IH", data, 6 if info & 0x04 else 2)
            buf += data[hl:]
            if info & 0x02 and buf:  # end of frame
                if first is None:
                    first = time.monotonic() - t0
                count = save(a.out, ext, buf, count, pts, scr, log)
        log.close()
        took = time.monotonic() - t0
        print(f"{count} frames in {took:.1f} s ({count / took:.1f} fps), first after "
              f"{first if first is None else f'{first * 1000:.0f} ms'}; in {a.out}")
    finally:
        try:
            dev.ctrl_transfer(0x01, 0x0B, 0, vs.bInterfaceNumber, None, timeout=2000)  # alt 0: UVC's stop
        except usb.core.USBError:
            pass
        for intf in (vc, vs):
            if intf is not None:
                usb.util.release_interface(dev, intf.bInterfaceNumber)
        for number in taken:
            try:
                dev.attach_kernel_driver(number)
            except usb.core.USBError as e:
                print(f"uvcvideo back on interface {number}: {e}")
    return 0


def save(out, ext, buf, count, pts, scr, log):
    with open(os.path.join(out, f"{count:05d}.{ext}"), "wb") as f:
        f.write(buf)
    log.write(f"{count},{time.monotonic_ns()},{len(buf)},{pts},{scr[0]},{scr[1]}\n")
    buf.clear()
    return count + 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
