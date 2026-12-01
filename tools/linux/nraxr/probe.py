#!/usr/bin/env python3
"""One read-only session on the glasses' NRAxr ("Frames") gRPC: what they say they can do.

    /tmp/nraxr-venv/bin/python tools/linux/nraxr/probe.py            # needs grpcio (not stdlib)

Opens ONE plaintext channel to 169.254.2.1:50051 and makes ONE StartStreaming call (repeated
sessions pile up CLOSE_WAIT on the glasses and stop the service until a replug: FINDINGS.md §7).
On it, only getters (REQUESTS). Never a setter, Settings, Firmware (23-26), RebootDevice (30) or
SetLsrTransport (38). Then it half-closes, waits, and cancels once.

Every reply is printed as a protobuf tree and kept, raw, in /tmp/nraxr-probe-<time>.json.
"""
import json
import queue
import sys
import threading
import time

import grpc

TARGET = "169.254.2.1:50051"
METHOD = "/frames.service.Frames/StartStreaming"

# Envelope field -> name. Read-only, every one (nraxr.proto, NRAxrEnvelopeRequestToFrames).
# 2026-11-30: the first run (with ObserveState, a stream the glasses keep open, and a cancel while
# replies were still coming) left the service hung: a second session got nothing, then 52999 stopped
# taking connections until a replug. So: the few getters still unanswered, no subscriptions, and the
# call ends by the host half-closing and the glasses finishing it, a cancel only if they don't.
REQUESTS = [
    (2, "ProtocolVersion", b""),
    (14, "Sensor.GetCapabilities", b""),
    (18, "Camera.GetCapabilities", b""),
]
NEVER = {4, 8, 9, 21, 23, 24, 25, 26, 27, 28, 30, 35, 36, 37, 38, 39}


def varint(v):
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        out.append(b | (0x80 if v else 0))
        if not v:
            return bytes(out)


def envelope(request_id, field, payload):
    assert field not in NEVER
    return varint(1 << 3) + varint(request_id) + varint(field << 3 | 2) + varint(len(payload)) + payload


def read_varint(b, i):
    v = shift = 0
    while True:
        if i >= len(b):
            raise ValueError("truncated varint")
        c = b[i]
        i += 1
        v |= (c & 0x7F) << shift
        shift += 7
        if not c & 0x80:
            return v, i


def parse(b):
    """Protobuf fields as [(number, wiretype, value)]; raises if b isn't a whole message."""
    out, i = [], 0
    while i < len(b):
        key, i = read_varint(b, i)
        num, wt = key >> 3, key & 7
        if num == 0:
            raise ValueError("field 0")
        if wt == 0:
            v, i = read_varint(b, i)
        elif wt == 1:
            if i + 8 > len(b):
                raise ValueError("truncated fixed64")
            v, i = b[i:i + 8], i + 8
        elif wt == 2:
            n, i = read_varint(b, i)
            if i + n > len(b):
                raise ValueError("truncated bytes")
            v, i = b[i:i + n], i + n
        elif wt == 5:
            if i + 4 > len(b):
                raise ValueError("truncated fixed32")
            v, i = b[i:i + 4], i + 4
        else:
            raise ValueError(f"wire type {wt}")
        out.append((num, wt, v))
    return out


def show(b, depth=0):
    pad = "  " * depth
    lines = []
    for num, wt, v in parse(b):
        if wt == 0:
            lines.append(f"{pad}{num}: {v}")
        elif wt in (1, 5):
            import struct
            f = struct.unpack("<d" if wt == 1 else "<f", v)[0]
            lines.append(f"{pad}{num}: {f:.6g} (0x{v.hex()})")
        else:
            try:
                if not v:
                    raise ValueError
                inner = show(v, depth + 1)
                lines.append(f"{pad}{num} {{")
                lines.extend(inner)
                lines.append(f"{pad}}}")
            except ValueError:
                text = v.decode("utf-8", "replace") if v and all(32 <= c < 127 or c in (9, 10, 13) for c in v) else None
                lines.append(f"{pad}{num}: " + (repr(text) if text is not None else f"<{len(v)} bytes> {v[:48].hex()}"))
    return lines


def main():
    names = {i + 1: (f, n) for i, (f, n, _) in enumerate(REQUESTS)}
    outbox = queue.Queue()
    for i, (field, name, payload) in enumerate(REQUESTS, start=1):
        outbox.put(envelope(i, field, payload))
    done = threading.Event()

    def requests():
        while not outbox.empty():
            yield outbox.get()
            time.sleep(0.5)
        done.wait(3)  # every reply in, or 3 s: then half-close

    kept = []
    path = f"/tmp/nraxr-probe-{time.strftime('%H%M%S')}.json"
    channel = grpc.insecure_channel(TARGET)
    call = channel.stream_stream(METHOD, request_serializer=None, response_deserializer=None)(requests(), timeout=20)
    try:
        for raw in call:
            fields = parse(raw)
            rid = next((v for n, wt, v in fields if n == 1 and wt == 0), None)
            field, name = names.get(rid, (None, "event"))
            payload_field = next((n for n, wt, v in fields if n >= 4), None)
            kept.append({"request_id": rid, "request": name, "hex": raw.hex()})
            if len({k["request_id"] for k in kept}) >= len(REQUESTS):
                done.set()
            with open(path, "w") as f:  # each reply kept before it's decoded
                json.dump(kept, f, indent=1)
            print(f"=== reply to {rid} {name} (response field {payload_field}, {len(raw)} bytes)")
            try:
                print("\n".join(show(raw)))
            except Exception as e:
                print(f"(not decoded: {e}) {raw.hex()}")
            sys.stdout.flush()
    except grpc.RpcError as e:
        print(f"rpc ended: {e.code()} {e.details()}")
    finally:
        done.set()
        time.sleep(1)
        if call.is_active():
            call.cancel()
        channel.close()
    print(f"kept {len(kept)} replies in {path}")


if __name__ == "__main__":
    main()
