#!/usr/bin/env python3
"""FAH-S on the Ryzen AI NPU (VitisAI EP): does it compile, how much of it runs on the NPU, how close are its joints to
the CPU's, how fast. Runs in the Ryzen AI venv (external/ryzen-ai/venv, AMD's install_ryzen_ai.sh):

    external/ryzen-ai/venv/bin/python tools/linux/hands/npu_check.py                # fah-s-pose-j21-b1.onnx
    ... --model detector-384x640.onnx --input images:1x3x384x640                    # any static model, random input

The inputs are two real hand crops (the Android bench's prep.py writes them, from FAH's ego demo video, frame 300;
the bench is not in this repository), run one at a time (batch 1). The first session compiles (minutes); the result
is cached under --cache and later sessions load it.
"""
import argparse
import os
import sys
import time

import numpy as np
import onnxruntime as ort

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
ONNX_DIR = os.path.join(os.environ.get("MODELS_DIR", os.path.expanduser("~/models")), "fah", "onnx")
DATA = os.path.join(REPO, "tools", "android", "handbench", "build", "data")


def vitisai(cache, key, config=None):
    o = {"cache_dir": cache, "cache_key": key}
    if config:
        o["config_file"] = config
    return [("VitisAIExecutionProvider", o)]


def stats(t):
    t = np.asarray(t) * 1e3
    return f"{np.median(t):.2f} ms median, {np.percentile(t, 95):.2f} p95"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--model", default="fah-s-pose-j21-b1.onnx")
    p.add_argument("--input", action="append", help="name:1x3x384x640 (random input; default: FAH-S's real crops)")
    p.add_argument("--cache", default=os.path.expanduser("~/.cache/fah-hands/vitisai"))
    p.add_argument("--vaiml", action="append", default=[], metavar="KEY=VALUE",
                   help="change the BF16 compiler's setting in a copy of the EP's default config (voe/bin/vaip_config.json, pass "
                        "vaiml_partition: optimize_level 2, preferred_data_storage auto in 1.9), e.g. optimize_level=3, "
                        "preferred_data_storage=unvectorized (AMD: suits transformers); compiled and cached under its own key")
    p.add_argument("--runs", type=int, default=200)
    a = p.parse_args()
    path = a.model if os.path.isabs(a.model) else os.path.join(ONNX_DIR, a.model)
    key = os.path.splitext(os.path.basename(path))[0]
    config = None
    if a.vaiml:
        import json

        import voe

        cfg = json.load(open(os.path.join(os.path.dirname(voe.__file__), "bin", "vaip_config.json")))
        part = next(p for p in cfg["passes"] if p["name"] == "vaiml_partition")
        for kv in a.vaiml:
            k, v = kv.split("=", 1)
            part["vaiml_config"][k] = int(v) if v.isdigit() else v
        key += "-" + "-".join(kv.replace("=", "") for kv in a.vaiml)
        os.makedirs(a.cache, exist_ok=True)
        config = os.path.join(a.cache, key + ".vaip_config.json")
        json.dump(cfg, open(config, "w"), indent=1)
        print(f"# vaiml_partition: {part['vaiml_config']}", flush=True)

    if a.input:
        rng, feed = np.random.default_rng(0), {}
        for spec in a.input:
            name, shape = spec.split(":")
            feed[name] = rng.random([int(x) for x in shape.split("x")], np.float32)
        feeds = [feed]
    else:
        ld = lambda f, s: np.fromfile(os.path.join(DATA, f), "<f4").reshape(s)
        img, ray, cond = ld("fah_b2_img.bin", (2, 3, 320, 320)), ld("fah_b2_ray.bin", (2, 4)), ld("fah_b2_cond.bin", (2, 3))
        feeds = [dict(img=img[i:i + 1], ray=ray[i:i + 1], cond=cond[i:i + 1]) for i in range(2)]

    cpu = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
    names = [o.name for o in cpu.get_outputs()]
    refs = [dict(zip(names, cpu.run(names, f))) for f in feeds]

    so = ort.SessionOptions()
    so.log_severity_level = 1  # the EP's partition report (how many operators on the NPU)
    os.makedirs(a.cache, exist_ok=True)
    t0 = time.perf_counter()
    npu = ort.InferenceSession(path, so, providers=vitisai(a.cache, key, config))
    print(f"# session: {time.perf_counter() - t0:.1f} s, providers {npu.get_providers()}", flush=True)
    t0 = time.perf_counter()
    outs = [dict(zip(names, npu.run(names, f))) for f in feeds]
    print(f"# first runs: {(time.perf_counter() - t0) * 1e3:.0f} ms", flush=True)

    for i, (r, o) in enumerate(zip(refs, outs)):
        if "pt_uv" in r:
            uv = 320 * np.abs(r["pt_uv"] - o["pt_uv"])
            xyz = 1000 * np.abs(r["pt_xyz"] - o["pt_xyz"])
            # root depth: exp(pt_depth) scales the depth, so a difference d is a relative error of e^d - 1
            dz = float(np.abs(np.expm1(o["pt_depth"] - r["pt_depth"])).max())
            vl = np.abs(r["verify_logits"] - o["verify_logits"]).max()
            nan = sum(int(np.isnan(v).sum()) for v in o.values())
            print(f"hand {i}: 2D joints off by {uv.mean():.2f} px mean, {uv.max():.2f} max (320 px crop); 3D {xyz.mean():.2f} mm mean, "
                  f"{xyz.max():.2f} max; root depth {dz * 100:.2f}% ({dz * 600:.1f} mm at 60 cm); verify logits {vl:.3f}; NaN {nan}")
        else:
            for k in names:
                d = np.abs(r[k] - o[k])
                print(f"  {k}: max |diff| {d.max():.4g}, max |ref| {np.abs(r[k]).max():.4g}")

    for _ in range(20):
        npu.run(names, feeds[0])
    t = []
    for _ in range(a.runs):
        t0 = time.perf_counter()
        npu.run(names, feeds[0])
        t.append(time.perf_counter() - t0)
    print(f"NPU, batch 1: {stats(t)} over {a.runs} runs")
    t = []
    for _ in range(min(a.runs, 50)):
        t0 = time.perf_counter()
        cpu.run(names, feeds[0])
        t.append(time.perf_counter() - t0)
    print(f"CPU, batch 1 (for comparison): {stats(t)}")


if __name__ == "__main__":
    sys.exit(main())
