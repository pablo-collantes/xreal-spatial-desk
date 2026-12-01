#!/usr/bin/env python3
"""The XREAL Eye camera, from a Linux host: is it there, and its video on USB (UVC). Standard library only.

    tools/linux/eye.py status       # the glasses' USB functions and whether the Eye is plugged in
    tools/linux/eye.py uvc on       # the camera's video on USB (uvc0 and uvc1); the glasses re-plug, then /dev/video*
    tools/linux/eye.py uvc0 on      # one of the two only (aloim-eye-android: uvc0 grey, uvc1 RGB)
    tools/linux/eye.py uvc off

These go over the glasses' USB HID control channel (interface 0, the vendor page FF00; /dev/hidraw*,
which the uaccess rule in /etc/udev/rules.d/70-xreal.rules opens to the seat's user), not the
network. A frame is 1024 bytes:

    FD | CRC-32 LE of what follows it, up to the payload's end | length u16 LE (17 + payload)
       | request id u32 LE | timestamp u32 (0) | command u8, 00 | 5 zero bytes | payload

and the reply has the same header, then a status byte (0 = OK), then its payload
(xr-tools, proto/usb/endpoint.rs; davnozdu/xrprobe PROTOCOL.md).

USB config (0xD2 get, 0xD3 set) is 2 bits a function, lowest first: ncm, ecm, uac, hid_ctrl, mtp,
mass_storage, uvc0, uvc1, then "enable"; in a set 0 leaves a function as it is, 1 turns it on, 2 off
(xr-tools usb_config.rs). `45 10 01 00` (sunpin/xreal-eye-android) keeps the network and HID on and
turns uvc0 on. 0xD5 answers 0 when a camera is plugged in.
"""
import glob
import os
import select
import struct
import sys
import time
import zlib

GET_USB_CONFIG = 0xD2
SET_USB_CONFIG = 0xD3
GET_CAMERA = 0xD5
FUNCTIONS = ("ncm", "ecm", "uac", "hid_ctrl", "mtp", "mass_storage", "uvc0", "uvc1", "enable")
LEAVE, ON, OFF = 0, 1, 2
FRAME = 1024
HEADER = 22


def hidraw():
    """The glasses' control channel: the hidraw node on USB interface 0 of vendor 3318."""
    for node in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
        uevent = open(os.path.join(node, "device", "uevent")).read()
        if "HID_ID=0003:00003318:" in uevent and os.path.realpath(os.path.join(node, "device")).split("/")[-2].endswith(":1.0"):
            return "/dev/" + os.path.basename(node)
    raise IOError("no XREAL glasses on USB (no hidraw on interface 0 of vendor 3318)")


def frame(request_id, command, payload=b""):
    body = struct.pack("<HIIBB5x", 17 + len(payload), request_id, 0, command, 0) + payload
    packet = b"\xfd" + struct.pack("<I", zlib.crc32(body)) + body
    return packet.ljust(FRAME, b"\0")


class Hid:
    def __init__(self):
        self.path = hidraw()
        self.fd = os.open(self.path, os.O_RDWR)
        self.request_id = int(time.time()) & 0xFFFF

    def close(self):
        os.close(self.fd)

    def transact(self, command, payload=b"", timeout=2.0):
        """(status, payload) of the reply to command; replies to others are skipped."""
        self.request_id += 1
        os.write(self.fd, b"\0" + frame(self.request_id, command, payload))  # report number 0: unnumbered
        deadline = time.monotonic() + timeout
        while (left := deadline - time.monotonic()) > 0:
            if not select.select([self.fd], [], [], left)[0]:
                break
            r = os.read(self.fd, 4096)
            if len(r) < HEADER + 1 or r[0] != 0xFD:
                continue
            length, rid = struct.unpack_from("<HI", r, 5)
            end = 5 + length
            if rid != self.request_id or r[15] != command or end > len(r):
                continue
            if zlib.crc32(r[5:end]) != struct.unpack_from("<I", r, 1)[0]:
                raise IOError(f"bad checksum in the reply to 0x{command:02x}")
            return r[HEADER], r[HEADER + 1:end]
        raise IOError(f"no reply to 0x{command:02x}")


def decode(config):
    value = struct.unpack("<I", config[:4].ljust(4, b"\0"))[0]
    return {name: (value >> (2 * i)) & 3 for i, name in enumerate(FUNCTIONS)}


def encode(**functions):
    value = 0
    for i, name in enumerate(FUNCTIONS):
        value |= functions.get(name, LEAVE) << (2 * i)
    return struct.pack("<I", value)


def status(h):
    s, config = h.transact(GET_USB_CONFIG)
    print(f"usb config  {config.hex()} (status {s})  " + " ".join(f"{k}={v}" for k, v in decode(config).items()))
    s, cam = h.transact(GET_CAMERA)
    print(f"camera      {'plugged in' if s == 0 and cam[:1] == b'\0' else 'not plugged in'} ({cam.hex()}, status {s})")
    videos = [v for v in glob.glob("/sys/class/video4linux/video*") if "3318" in open(os.path.join(v, "device", "uevent"), errors="replace").read() or "XREAL" in open(os.path.join(v, "name")).read()]
    print("video       " + (", ".join("/dev/" + os.path.basename(v) + " " + open(os.path.join(v, "name")).read().strip() for v in sorted(videos)) or "none"))


def main(argv):
    if len(argv) < 2 or argv[1] not in ("status", "uvc", "uvc0", "uvc1"):
        print(__doc__.strip())
        return 2
    h = Hid()
    try:
        if argv[1] == "status":
            status(h)
        else:
            on = argv[2:3] == ["on"]
            if argv[2:3] not in (["on"], ["off"]):
                print("uvc on or uvc off", file=sys.stderr)
                return 2
            which = ("uvc0", "uvc1") if argv[1] == "uvc" else (argv[1],)
            payload = encode(ncm=ON, ecm=ON, hid_ctrl=ON, enable=ON, **{w: ON if on else OFF for w in which})
            s, _ = h.transact(SET_USB_CONFIG, payload)
            if s != 0:
                raise IOError(f"the glasses refused USB config {payload.hex()} (status {s})")
            print(f"{'+'.join(which)} {'on' if on else 'off'} ({payload.hex()}); the glasses re-plug in a few seconds")
    finally:
        h.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
