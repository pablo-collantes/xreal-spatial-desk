#!/usr/bin/env python3
"""Export FAH-S (the lightest FAH model) and FAH's hand detector to ONNX, without the gated SAM 3D Body config.

    # one-off setup (a throwaway venv; torch only for this export, the runtime needs onnxruntime + opencv + numpy)
    uv venv /tmp/fah-venv --python 3.12
    VIRTUAL_ENV=/tmp/fah-venv uv pip install torch torchvision --index-url https://download.pytorch.org/whl/cpu
    VIRTUAL_ENV=/tmp/fah-venv uv pip install "timm>=1.0.20" einops roma yacs omegaconf scipy opencv-python onnx onnxscript onnxruntime huggingface_hub
    git clone --depth 1 https://github.com/noahcao/FAH external/FAH          # (external/ is gitignored)
    /tmp/fah-venv/bin/hf download noahcao/FAH fah-s/config.json fah-s/model.pt shared/detector.pt SHA256SUMS LICENSE \
        --local-dir ~/models/fah/weights
    /tmp/fah-venv/bin/python tools/linux/hands/export_onnx.py           # -> ~/models/fah/onnx/*.onnx

Why not FAH's own exporters: scripts/build_coreml.py (the whole decoder-free pose network) and
scripts/build_pose_engine.py (encoder only, TensorRT) both go through bench.methods.fah.FAHMethod, which builds the
full SAM 3D Body model from model_config.yaml of the gated facebook/sam-3d-body-dinov3 repository (SAM licence, HF
login). FAH-S is decoder-free (kp_only): at inference it only uses the student encoder (DINOv3 ViT-S/16 at 320 + an
adapter), the ray embedding, the keypoint head and the verification head, ~29 M of the 259 M parameters in model.pt.
This script builds exactly those modules from model.pt (their shapes read from the tensors, as FAHMethod does) and
reuses FAH's own PoseNet wrapper (scripts/build_coreml.py pose_net) for the traced graph, so the ONNX graph is the
same computation as FAH's Core ML export.

Outputs (in --out, default $MODELS_DIR/fah/onnx):
    fah-s-pose.onnx      img (B,3,320,320) RGB [0,1], ray (B,4), cond (B,3) -> pt_uv (B,461,2) crop units, pt_xyz (B,461,3)
                         root-relative m, pt_conf, pt_vis, pt_depth (B,), pt_token (B,1024), verify_logits (B,2)
    fah-s-pose-j21.onnx  the same with only the 21 joint queries (the per-point queries are independent: identical
                         joints, ~1/20 of the heatmap work; no dense surface)
    detector.onnx        FAH's YOLOv8-seg hand detector, images (1,3,H,W) RGB [0,1] (H, W multiples of 32) ->
                         (1, 6, A): cx, cy, w, h (input px), p(left), p(right); the mask branch is dropped
    detector-HxW.onnx    the same with a static input shape (--det-shapes; what the GPU providers get)
"""
import argparse
import copy
import os
import sys
import types

import numpy as np
import torch

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
MODELS = os.environ.get("MODELS_DIR", os.path.expanduser("~/models"))


def fah_path(fah_repo):
    sys.path.insert(0, fah_repo)
    sys.path.insert(0, os.path.join(fah_repo, "scripts"))


def build_pose_modules(ckpt):
    """The decoder-free FAH pose network's modules from a FAH model.pt (no SAM 3D Body config needed)."""
    from fah.models.heads.keypoint_head import HandKeypointHead
    from fah.models.heads.mask_head import HandVerifyHead
    from fah.models.modules.camera_embed import CameraEncoder
    from fah.student import StudentEncoder

    ft = torch.load(ckpt, map_location="cpu", weights_only=False)
    tr = ft["trainable"]
    enc = StudentEncoder(ft["student_name"], pretrained=False, size=ft["args"].get("student_size") or None)
    enc.load_state_dict({k[8:]: v for k, v in tr.items() if k.startswith("encoder.")})
    sd = {k[6:]: v for k, v in tr.items() if k.startswith("model.")}
    assert "keypoint_head.pool.0.weight" in sd, "not a decoder-free (kp_only) FAH model"
    # HandKeypointHead arguments from the tensors (as bench/methods/fah.py FAHMethod.__init__)
    kh = HandKeypointHead(
        img_dim=sd["keypoint_head.img_proj.0.weight"].shape[1], surface_idx=sd["keypoint_head.surface_idx"].tolist(), pool=True,
        dense=sd["keypoint_head.dense"].tolist() if "keypoint_head.dense" in sd else (0, 0), dim=sd["keypoint_head.point"].shape[1],
        stride=4 if "keypoint_head.up.3.weight" in sd else 8, depth="keypoint_head.depth.1.weight" in sd,
        vis="keypoint_head.vis.1.weight" in sd,
        dense_vidx=sd["keypoint_head.dense_vidx"].tolist() if "keypoint_head.dense_vidx" in sd else None,
        parts=sd["keypoint_head.part_emb"].shape[0] if "keypoint_head.part_emb" in sd else 0,
        part_hr="keypoint_head.part_refine.0.weight" in sd,
        part_depth=sum(1 for k in sd if k.startswith("keypoint_head.part_conv.") and k.endswith(".weight") and sd[k].dim() == 4) or 2)
    sub = lambda p: {k[len(p):]: v for k, v in sd.items() if k.startswith(p)}
    missing, unexpected = kh.load_state_dict(sub("keypoint_head."), strict=False)
    assert not unexpected and not [m for m in missing if m not in ("contact_bias",)], (missing, unexpected)
    conv = sd["ray_cond_emb_hand.conv.weight"]
    ce = CameraEncoder(conv.shape[0], 16)  # SAM 3D Body's DINOv3 backbone: patch 16 (the student's crop is 16 x its grid)
    ce.load_state_dict(sub("ray_cond_emb_hand."))
    x = torch.rand(3, 400, 3)
    ref = ce.camera(pos=x)
    fourier_any_batch(ce)
    assert torch.allclose(ref, ce.camera(pos=x), atol=1e-5), "vectorised Fourier features differ"
    vh = HandVerifyHead()
    vh.load_state_dict(sub("verify_head."))
    no_mask = sd["prompt_encoder.no_mask_embed.weight"]
    has_mask_prompt = any(k.startswith("prompt_encoder.mask_downscaling.") for k in sd)  # MASK_EMBED_TYPE set in the config
    return enc.eval(), kh.eval(), ce.eval(), vh.eval(), no_mask, has_mask_prompt


def fourier_any_batch(ce):
    """FAH's FourierPositionEncoding loops over the batch in Python (torch.stack([... for i in range(b)])), which the
    tracer bakes in at the export batch size. The same features, vectorised (identical values and ordering)."""
    import math

    enc = ce.camera

    def forward(pos):
        b, n = pos.shape[:2]
        freq = torch.stack([torch.linspace(1.0, r / 2, steps=enc.num_bands) for r in enc.max_resolution], 0)
        f = (pos[:, :, :, None] * freq[None, None]).reshape(b, n, -1)
        return torch.cat([pos, torch.sin(math.pi * f), torch.cos(math.pi * f)], -1)

    enc.forward = forward
    return ce


def fake_estimator(enc, kh, ce, vh, no_mask, has_mask_prompt):
    """Just the attributes scripts/build_coreml.py pose_net reads from a HandEstimator."""
    pe = types.SimpleNamespace(MASK_EMBED_TYPE="v1" if has_mask_prompt else None)
    pe.get = lambda k, d=None: getattr(pe, k, d)
    cfg = types.SimpleNamespace(MODEL=types.SimpleNamespace(PROMPT_ENCODER=pe))
    m = types.SimpleNamespace(
        ray_cond_emb_hand=ce, keypoint_head=kh, verify_head=vh, cfg=cfg,
        # SAM 3D Body normalises crops with the ImageNet mean / std (the keypoint head's RGB stem input)
        image_mean=torch.tensor([0.485, 0.456, 0.406]).view(-1, 1, 1), image_std=torch.tensor([0.229, 0.224, 0.225]).view(-1, 1, 1),
        prompt_encoder=types.SimpleNamespace(no_mask_embed=types.SimpleNamespace(weight=no_mask)))
    return types.SimpleNamespace(student=enc, model=m, input_size=[enc.input_size, enc.input_size])


def joints_only(kh, n=21):
    """A copy of the keypoint head with only the first n point queries (the joints)."""
    kh = copy.deepcopy(kh)
    kh.point = torch.nn.Parameter(kh.point.data[:n].clone())
    kh.register_buffer("dense", torch.zeros(2, dtype=torch.long))
    return kh


def export_pose(est, path, opset=18):
    from build_coreml import pose_net

    net = pose_net(est, heads=True, fold=True, parts=False)
    S = est.input_size[0]
    torch.manual_seed(0)
    inputs = (torch.rand(2, 3, S, S), torch.tensor([[0.002, -0.3, 0.002, -0.3]]).repeat(2, 1), torch.zeros(2, 3))
    with torch.no_grad():
        ref = net(*inputs)
    names = list(net.outs)
    with torch.no_grad():
        torch.onnx.export(net, inputs, path, input_names=["img", "ray", "cond"], output_names=names,
                          dynamic_axes={**{k: {0: "b"} for k in ("img", "ray", "cond")}, **{k: {0: "b"} for k in names}},
                          opset_version=opset, dynamo=False)
    return net, inputs, names, [r.numpy() for r in ref]


class DetNet(torch.nn.Module):
    """FAH's YOLOv8-seg detector with the decoded boxes and class probabilities only (no mask coefficients / protos).
    dynamic=False: the anchors are constants of one input shape (static graph; the ROCm EP miscomputes the dynamic anchor
    grid, and MIGraphX compiles per shape anyway)."""

    def __init__(self, net, dynamic=True):
        super().__init__()
        self.net = net
        net.head.export = dynamic  # True: anchors from the input shape inside the graph
        self.nc = net.head.classes

    def forward(self, x):
        out = self.net(x)
        out = out[0] if isinstance(out, tuple) else out
        return out[:, :4 + self.nc]


def export_det(weights, path, opset=17, shape=None):
    """shape None: dynamic H, W; (H, W): a static graph for that letterbox shape."""
    from fah.yolo import load_yolo

    net = load_yolo(weights)
    if shape is None:
        print("detector classes", net.names, "seg", net.seg, "params %.1fM" % (sum(p.numel() for p in net.parameters()) / 1e6))
    d = DetNet(net, dynamic=shape is None).eval()
    x = torch.rand(1, 3, *(shape or (384, 640)))
    with torch.no_grad():
        ref = d(x).numpy()
        torch.onnx.export(d, x, path, input_names=["images"], output_names=["det"],
                          dynamic_axes=None if shape else {"images": {2: "h", 3: "w"}, "det": {2: "anchors"}},
                          opset_version=opset, dynamo=False)
    return x.numpy(), ref


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--fah", default=os.path.join(REPO, "external", "FAH"), help="FAH clone")
    p.add_argument("--weights", default=os.path.join(MODELS, "fah", "weights"))
    p.add_argument("--model", default="fah-s")
    p.add_argument("--out", default=os.path.join(MODELS, "fah", "onnx"))
    p.add_argument("--det-shapes", default="320x640,384x640,480x640,640x640",
                   help="static detector graphs (letterbox HxW: 2:1, 16:9, 4:3 / the Eye's grey 512x378, square)")
    a = p.parse_args()
    fah_path(a.fah)
    os.makedirs(a.out, exist_ok=True)
    import onnxruntime as ort

    mods = build_pose_modules(os.path.join(a.weights, a.model, "model.pt"))
    n_enc = sum(p.numel() for p in mods[0].parameters())
    n_head = sum(p.numel() for m in mods[1:4] for p in m.parameters())
    print(f"student encoder {n_enc / 1e6:.1f}M params, heads {n_head / 1e6:.1f}M, mask prompt: {mods[5]}")
    for tag, kh in (("", mods[1]), ("-j21", joints_only(mods[1]))):
        est = fake_estimator(mods[0], kh, *mods[2:])
        path = os.path.join(a.out, f"{a.model}-pose{tag}.onnx")
        net, inputs, names, ref = export_pose(est, path)
        sess = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
        got = sess.run(names, {"img": inputs[0].numpy(), "ray": inputs[1].numpy(), "cond": inputs[2].numpy()})
        err = {n: float(np.abs(g - r).max()) for n, g, r in zip(names, got, ref)}
        for B in (1, 3):  # other batch sizes than the traced one
            xb = [torch.cat([t] * 2)[:B] for t in inputs]
            xb[0] = torch.rand_like(xb[0])
            with torch.no_grad():
                rb = [r.numpy() for r in net(*xb)]
            gb = sess.run(names, {"img": xb[0].numpy(), "ray": xb[1].numpy(), "cond": xb[2].numpy()})
            err[f"b{B}"] = max(float(np.abs(g - r).max()) for g, r in zip(gb, rb))
        print(f"{os.path.basename(path)}: {os.path.getsize(path) / 1e6:.0f} MB, residual scale {net.residual_scale:g}, "
              f"outputs {[(n, g.shape) for n, g in zip(names, got)]}\n  max |onnxruntime - torch|: {err}")
    path = os.path.join(a.out, "detector.onnx")
    x, ref = export_det(os.path.join(a.weights, "shared", "detector.pt"), path)
    got = ort.InferenceSession(path, providers=["CPUExecutionProvider"]).run(None, {"images": x})[0]
    print(f"detector.onnx: {os.path.getsize(path) / 1e6:.0f} MB, out {got.shape}, max |ort - torch| {np.abs(got - ref).max():.2e}")
    for hw in filter(None, a.det_shapes.split(",")):
        H, W = map(int, hw.split("x"))
        path = os.path.join(a.out, f"detector-{H}x{W}.onnx")
        x, ref = export_det(os.path.join(a.weights, "shared", "detector.pt"), path, shape=(H, W))
        got = ort.InferenceSession(path, providers=["CPUExecutionProvider"]).run(None, {"images": x})[0]
        print(f"{os.path.basename(path)}: out {got.shape}, max |ort - torch| {np.abs(got - ref).max():.2e}")


if __name__ == "__main__":
    main()
