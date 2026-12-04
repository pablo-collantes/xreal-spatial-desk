#!/usr/bin/env python3
"""FAH-S for the Ryzen AI NPU (XDNA2): fah-s-pose-j21.onnx with every shape fixed (batch 1) and folded, and the
keypoint head's two Einsums as MatMuls, written as fah-s-pose-j21-b1.onnx next to it. The NPU compiler (VitisAI EP,
VAIML) wants static shapes; the weights stay fp32 (it computes in BF16 itself).

    /tmp/fah-venv/bin/python tools/linux/hands/export_npu.py      # needs onnx + onnxruntime (CPU)

Checked against the original on the CPU with random inputs (the rewrite must not change the result).
"""
import os
import sys

import numpy as np
import onnx
import onnxruntime as ort
from onnx import helper

ONNX_DIR = os.path.join(os.environ.get("MODELS_DIR", os.path.expanduser("~/models")), "fah", "onnx")
SRC = os.path.join(ONNX_DIR, "fah-s-pose-j21.onnx")
DST = os.path.join(ONNX_DIR, "fah-s-pose-j21-b1.onnx")


def einsums_to_matmuls(m):
    """The same rewrite as the Android bench's prep.py, not in this repository (QNN took no Einsum either)."""
    g = m.graph
    for name, v in (("mm_c_hw", [0, 64, -1]), ("mm_n_hw", [0, 21, -1]), ("mm_n_h_w", [0, 21, 80, 80])):
        g.initializer.append(onnx.numpy_helper.from_array(np.array(v, np.int64), name))
    nodes = []
    for n in g.node:
        eq = next((a.s.decode() for a in n.attribute if a.name == "equation"), None)
        if n.op_type != "Einsum":
            nodes.append(n)
            continue
        a, b = n.input
        p = n.name.replace("/", "_")
        flat_b = helper.make_node("Reshape", [b, "mm_c_hw"], [p + "_b"], p + "_rb")
        if eq == "bnc,bchw->bnhw":
            nodes += [flat_b, helper.make_node("MatMul", [a, p + "_b"], [p + "_mm"], p + "_mm"),
                      helper.make_node("Reshape", [p + "_mm", "mm_n_h_w"], list(n.output), p + "_ro")]
        elif eq == "bnhw,bchw->bnc":
            nodes += [flat_b, helper.make_node("Reshape", [a, "mm_n_hw"], [p + "_a"], p + "_ra"),
                      helper.make_node("Transpose", [p + "_b"], [p + "_bt"], p + "_t", perm=[0, 2, 1]),
                      helper.make_node("MatMul", [p + "_a", p + "_bt"], list(n.output), p + "_mm")]
        else:
            raise ValueError(f"{n.name}: einsum {eq}")
    del g.node[:]
    g.node.extend(nodes)


def main():
    m = onnx.load(SRC)
    einsums_to_matmuls(m)
    for v in list(m.graph.input) + list(m.graph.output):
        d = v.type.tensor_type.shape.dim
        if d and d[0].dim_param == "b":
            d[0].Clear()
            d[0].dim_value = 1
    # outputs' other symbolic dims (pt_conf's) are dropped; shape inference fills them back
    for v in m.graph.output:
        for d in v.type.tensor_type.shape.dim:
            if d.dim_param:
                d.Clear()
    tmp = DST + ".tmp"
    onnx.save(m, tmp)
    # fold every Shape/Gather/Concat chain now that the shapes are known (basic level: no hardware-specific fusion)
    so = ort.SessionOptions()
    so.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_BASIC
    so.optimized_model_filepath = DST
    ort.InferenceSession(tmp, so, providers=["CPUExecutionProvider"])
    os.remove(tmp)
    out = onnx.load(DST)
    out = onnx.shape_inference.infer_shapes(out)
    onnx.save(out, DST)
    ops = {}
    for n in out.graph.node:
        ops[n.op_type] = ops.get(n.op_type, 0) + 1
    print(f"{DST}: {len(out.graph.node)} nodes (was {len(onnx.load(SRC, load_external_data=False).graph.node)}): "
          + ", ".join(f"{k} {v}" for k, v in sorted(ops.items(), key=lambda x: -x[1])))

    rng = np.random.default_rng(0)
    feeds = dict(img=rng.random((1, 3, 320, 320), np.float32), ray=np.array([[0.004, -0.6, 0.004, -0.6]], np.float32),
                 cond=np.array([[0.05, -0.02, 0.3]], np.float32))
    ref = ort.InferenceSession(SRC, providers=["CPUExecutionProvider"])
    got = ort.InferenceSession(DST, providers=["CPUExecutionProvider"])
    names = [o.name for o in ref.get_outputs()]
    r, g = ref.run(names, feeds), got.run(names, feeds)
    worst = {k: float(np.abs(a - b).max()) for k, a, b in zip(names, r, g)}
    print("max |diff| vs the original: " + ", ".join(f"{k} {v:.1e}" for k, v in worst.items()))
    if max(worst[k] for k in ("pt_uv", "pt_xyz", "pt_depth")) > 1e-4:
        sys.exit("the rewrite changed the result")


if __name__ == "__main__":
    main()
