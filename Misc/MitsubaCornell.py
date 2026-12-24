r"""Optional linear RGB Cornell diagnostic, independent of the normal health check.

Run from this checkout using Python with Mitsuba, NumPy and SciPy (tested on
Python 3.12, Mitsuba 3.8.0, Dr.Jit 1.3.1, NumPy 2.4.6, SciPy 1.17.1).
JIT commands jitter/render need CPU LLVM available to Dr.Jit. On Windows,
DRJIT_LIBLLVM_PATH can identify an existing compatible LLVM-C.dll.
PowerShell example using a built renderer:

  $exe = Resolve-Path .\build-cmake\Debug\DXRPlayground.exe
  $batch = ".validation\mitsuba-error\dxr"
  $probe = ".validation\mitsuba-error\probe"
  .\Misc\TestCornellSamples.ps1 -Executable $exe -OutputDirectory $probe
  python Misc/MitsubaCornell.py fixed
  python Misc/MitsubaCornell.py audit --dxr $probe
  python Misc/MitsubaCornell.py jitter
  python Misc/MitsubaCornell.py render
  python Misc/MitsubaCornell.py capture --dxr $batch --exe $exe
  python Misc/MitsubaCornell.py compare --dxr $batch

For the larger test use --frames 4096 on capture and compare and a new --dxr path.
Use a new batch folder each time. The default output is .validation/mitsuba-error.
Run 'fixed --dxr <stage-folder>' for deterministic Mitsuba stage EXRs using
the probe's camera/emitter offsets, followed by 'audit --dxr <stage-folder>'
for a comparison against the default layers from TestCornellSamples.ps1. Use separate processes for CPU
LLVM rendering and scalar sampling. Both use the same scene, film and 45 degree sensor.

comparison.json uses linear differences. nrmse divides by RMS of group B's mean;
spreadA/B are the individual render RMS deviations using the same denominator.
Negative residualNormalizedMSE is possible from noisy variance estimates. For
'bundled' pairs only the fresh ensemble variance is estimable. Inference uses
independent whole renders, approximately normal regional means and Welch intervals
with Bonferroni correction for nine RGB means across three fixed regions. Percent
columns rescale radiance differences by observed native means for interpretation.
Regions use half-open raster coordinates: full frame, interior [44,84)x[16,56)
and upper wall [56,72)x[24,30). Each family has nine tests. Pilot controls use
separate native draws with +1%, +0.1% gain and +0.5% upper-wall blue respectively.
DXR controls perturb the measured captures in memory. The wall is inside the
interior. Each control is a sensitivity example, not a detection guarantee.
The interval estimates a difference, not a ratio. Its endpoints use the
observed reference mean solely as a scale. A 95% interval spanning zero
cannot rule out biases within its bounds.
Exit 1 indicates invalid measurements or a failed deterministic check. Compare
reports statistical differences, with exit 0 after a valid measurement. If
--tolerance-percent is requested, it must be finite and greater than zero.
Exit 0 means all intervals lie inside that band, 3 means inconclusive, and 4 means
at least one is wholly outside. Omit the option for measurement-only mode.
Invalid arguments exit 2.
Audit uses unit-ray component tolerance 1e-6, world position/direction 3e-5,
and 1e-5 absolute plus relative on radiance. Grazing solid-angle densities
are ill conditioned near the emitter plane; compare their relative error.
For the seam stress set -CameraY 0.625 on the GPU and use a separate --output.
For the +0.5 X negative control use -CameraX 0.875 on the GPU and audit
--shift-control against the original fixed output without regenerating it.
"""
import argparse
import hashlib
import json
from pathlib import Path

import mitsuba as mi
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
SCENE = ROOT / "Asset/Comparison/benedikt-bitterli/cornell-box/scene_v3.xml"
W, H = 128, 72
COUNT = 8


SCENE_HASH = "E820C28A4A4B5E7A8B34038F5E5BA02BC63D94B74CCEA2C31C4E998688B3D1D6"
BUNDLED_HASH = "8C9050631D241B11C233A3A176E614EFBDAAC5FADB25D56FB561C3A7A4FD555A"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def shader_hashes(root):
    return {str(p.relative_to(root)): digest(p) for p in sorted((root / "Shader").rglob("*"))
            if p.suffix.lower() in (".h", ".hpp", ".hlsli", ".hlsl", ".slang") and p.is_file()}


def check(ok, message):
    if not ok:
        raise ValueError(message)


def save(path, result):
    path.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(path)


def jitter(out):
    """Reproduce native JIT camera sampling and change only the ordering of the two film draws."""
    import drjit as dr

    spp, seed = 16, 10007
    result = dict(version=mi.__version__, variant=mi.variant(), spp=spp, seed=seed)
    for depth in (1, 2, 65):
        scene = mi.load_file(str(SCENE), resx=W, resy=H, max_depth=depth)
        sensor = scene.sensors()[0]
        expected = np.array(mi.render(scene, spp=spp, seed=seed))
        result[depth] = {}
        for mode in ("xy", "yx"):
            sampler = sensor.sampler().clone()
            sampler.set_sample_count(spp)
            sampler.set_samples_per_wavefront(spp)
            sampler.seed(seed, W * H * spp)
            index = dr.arange(mi.UInt32, W * H * spp) // spp
            offset = sampler.next_2d()
            if mode == "yx":
                offset = mi.Point2f(offset.y, offset.x)
            film = (mi.Point2f(index % W, index // W) + offset) * mi.Vector2f(1 / W, 1 / H)
            rays, weight = sensor.sample_ray_differential(0, 0, film, (.5, .5))
            rays.scale_differential(spp**-.5)
            color, _, _ = scene.integrator().sample(scene, sampler, rays)
            actual = np.array(weight * color).T.reshape(H, W, spp, 3).mean(2)
            diff = abs(actual - expected)
            result[depth][mode] = dict(maxAbs=float(diff.max()), rmse=float(np.sqrt(np.mean(diff**2))),
                                       pixelsAbove1eMinus5=int((diff.max(2) > 1e-5).sum()))
    save(out / "jitter.json", result)
    for depth in (1, 2, 65):
        check(result[depth]["xy"]["maxAbs"] < 1e-5 < result[depth]["yx"]["maxAbs"],
              f"Unexpected film jitter behavior at depth {depth}")


def render(out):
    """Independent batches keep memory bounded. Every batch has its own wavefront seed."""
    scene = mi.load_file(str(SCENE), resx=W, resy=H)
    for group, batches in (("pilot", 2), ("native", 32)):
        for i in range(COUNT):
            dest = out / f"{group}-{i}"
            first = 10007 + 100 * (i if group == "pilot" else COUNT + i)
            seeds = list(range(first, first + batches))
            rgb = np.zeros((H, W, 3), dtype=np.float64)
            for seed in seeds:
                rgb += np.asarray(mi.render(scene, seed=seed, spp=128)) / batches
            check(np.isfinite(rgb).all(), dest)
            mi.Bitmap(np.float32(rgb)).write(str(dest.with_suffix(".exr")))
            save(dest.with_suffix(".json"), dict(
                version=mi.__version__, variant=mi.variant(), seeds=seeds, sppPerSeed=128,
                xmlSha256=SCENE_HASH, exrSha256=digest(dest.with_suffix(".exr")),
                spp=128 * batches, sensor=str(scene.sensors()[0]), integrator=str(scene.integrator())))


def read_samples(folder):
    layout = json.loads((folder / "probe.json").read_text(encoding="utf-8-sig"))
    check((layout["width"], layout["height"]) == (W, H), "Unexpected probe resolution")
    check(layout["fixtureSha256"] == SCENE_HASH, "Probe used a different Cornell scene")
    check(layout["rayQuerySha256"] == digest(ROOT / "Shader/Renderer/RayQuery.hpp"), "Changed RayQuery")
    check(layout["probeSha256"] == digest(ROOT / "Shader/Validation/CornellSamples.h")
          and layout["patchedShaderSha256"] == digest(folder / "shader-run/Shader/Renderer/RayQuery.hpp"),
          "Probe shader changed since capture")
    packed = folder / "packed"
    manifest = json.loads((packed / "manifest.json").read_text(encoding="utf-8-sig"))
    check(manifest["status"] == "complete" and manifest["width"] == W
          and manifest["height"] == H * len(layout["layers"])
          and manifest["captures"]["settled"]["accumulatedFrames"] == 2
          and not manifest["scene"]["dummyFallback"], "Incomplete packed probe")
    raw = (packed / "settled.rgba32f").read_bytes()
    check(raw == (packed / "first.rgba32f").read_bytes(), "Fixed layers changed between frames")
    stride = W * H * 16
    for i, field in enumerate(layout["layers"]):
        check(raw[i * stride:(i + 1) * stride] == (folder / field / "settled.rgba32f").read_bytes(),
              f"Stale extracted DXR layer {field}")
    return layout["cameraOffset"], layout["emitterUv"]


def fixed(out, folder):
    """Match explicit normalized camera/light samples. Light sampling only, no MIS."""
    scene = mi.load_file(str(SCENE), resx=W, resy=H)
    sensor, = scene.sensors()
    light, = scene.emitters()
    jitter, uv = read_samples(folder) if folder else ([.375, .4375], [.3125, .6875])
    ps = light.get_shape().sample_position(0, uv)
    context = mi.BSDFContext()
    # Replay one deterministic direct-light draw through the native integrator too.
    class FixedLight(mi.Sampler):
        def next_2d(self, active=True):
            return mi.Point2f(*uv)

        def next_1d(self, active=True):
            raise ValueError("Unexpected 1D sample for a single area light")

    sampler = FixedLight(mi.Properties())
    direct = mi.load_dict(dict(type="direct", emitter_samples=1, bsdf_samples=0))
    fields = "ray position normal emission direct estimated direction pdf mask combined"
    layers = {name: np.zeros((H, W, 3), np.float32) for name in fields.split()}
    for y in range(H):
        for x in range(W):
            film = ((x + jitter[0]) / W, (y + jitter[1]) / H)
            ray, weight = sensor.sample_ray_differential(0, 0, film, (.5, .5))
            layers["ray"][y, x] = ray.d
            value, _, _ = direct.sample(scene, sampler, ray)
            layers["combined"][y, x] = weight * value
            si = scene.ray_intersect(ray)
            if not si.is_valid():
                continue
            layers["position"][y, x] = si.p
            layers["normal"][y, x] = si.sh_frame.n if si.wi.z >= 0 else -si.sh_frame.n
            emitter = si.emitter(scene)
            if emitter is not None:
                layers["emission"][y, x] = weight * emitter.eval(si)
            ds, raw = scene.sample_emitter_direction(si, uv, False)
            _, tested = scene.sample_emitter_direction(si, uv, True)
            fcos, bsdf_pdf = si.bsdf(ray).eval_pdf(context, si, si.to_local(ds.d))
            if np.any(np.asarray(raw) > 0):
                delta = ps.p - si.p
                dist2 = float(np.dot(delta, delta))
                cosine = -float(np.dot(ps.n, ds.d))
                check(np.allclose(ds.p, ps.p, atol=1e-6), "Emitter sample moved")
                check(np.allclose(ds.d, delta / np.sqrt(dist2), atol=2e-6), "Light direction")
                check(np.isclose(ds.pdf, ps.pdf * dist2 / cosine, rtol=2e-5), "Solid-angle PDF")
            layers["direction"][y, x] = ds.d
            layers["pdf"][y, x] = (ds.pdf, bsdf_pdf, ps.pdf)
            layers["estimated"][y, x] = weight * raw * fcos
            layers["direct"][y, x] = weight * tested * fcos
            layers["mask"][y, x] = (1, emitter is not None, np.any(np.asarray(tested) > 0))
    layers["shadowed"] = layers["estimated"] - layers["direct"]
    residual = abs(layers["combined"] - (layers["emission"] + layers["direct"]))
    check(residual.max() < 1e-6, "Direct integrator differs from emission plus emitter sample")
    hashes = {}
    for name, image in layers.items():
        check(np.isfinite(image).all(), name)
        path = out / (name + ".exr")
        mi.Bitmap(image).write(str(path))
        hashes[name] = digest(path)
    save(out / "fixed.json", dict(version=mi.__version__, variant=mi.variant(), sensor=str(sensor),
                                  camera=jitter, emitterUV=uv, lightPosition=list(map(float, ps.p)),
                                  areaPdf=float(ps.pdf), directIntegratorMaxError=float(residual.max()),
                                  xmlSha256=SCENE_HASH, exrSha256=hashes))


def exr(path):
    a = np.array(mi.Bitmap(str(path)), dtype=np.float64)
    check(np.isfinite(a).all(), path)
    return a


def capture(folder):
    a = np.fromfile(folder / "settled.rgba32f", "<f4").reshape(H, W, 4)
    check(np.isfinite(a).all(), folder)
    return a[:, :, :3].astype(np.float64)


def run_dxr(args):
    import subprocess

    exe = args.exe.resolve(strict=True)
    folder = args.dxr.resolve()
    folder.mkdir(parents=True, exist_ok=False)
    work = args.workdir.resolve(strict=True)
    check(digest(work / SCENE.relative_to(ROOT)) == SCENE_HASH, "Wrong runtime scene")
    shaders = shader_hashes(work)
    check(shaders, "No shader sources")
    save(folder / "sources.json", dict(exeHash=digest(exe), shaderSourceSha256=shaders, xmlSha256=SCENE_HASH,
                                       width=W, height=H, settledFrames=args.frames, seeds=list(range(COUNT))))
    for seed in range(COUNT):
        subprocess.run([str(exe), "-headless", "--validate", "--output", str(folder / f"seed-{seed}"),
                        "--scene", "CornellBox", "--width", str(W), "--height", str(H),
                        "--max-depth", "65", "--settled-frames", str(args.frames), "--restir-enabled", "0",
                        "--sample-mode", "MIS", "--seed-index", str(seed)],
                       cwd=args.workdir, check=True, timeout=1200, creationflags=subprocess.CREATE_NO_WINDOW)
    check(shaders == shader_hashes(work), "Shader changed during capture")
    candidates(folder, args.frames)
    save(folder / "capture-summary.json", dict(status="PASS", captures=[
        dict(seed=i, sha256=digest(folder / f"seed-{i}/settled.rgba32f")) for i in range(COUNT)]))


def sources(folder, frames):
    path = folder / "sources.json"
    if not path.exists():
        path = folder / "provenance.json"  # Equivalent PowerShell capture provenance
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    check((data["width"], data["height"], data["settledFrames"]) == (W, H, frames)
          and data["seeds"] == list(range(COUNT)), "Wrong batch provenance")
    hashes = data["shaderSourceSha256"]
    for name in ("Context.h", "RayQuery.hpp"):
        shader = Path("Shader/Renderer") / name
        check(hashes[str(shader)] == digest(ROOT / shader), f"{name} changed since capture")
    summary_path = folder / "capture-summary.json"
    summary = json.loads(summary_path.read_text(encoding="utf-8-sig"))
    check(summary["status"] == "PASS" and len(summary["captures"]) == COUNT, "Incomplete DXR batch")
    for i, record in enumerate(summary["captures"]):
        check(record["seed"] == i and record["sha256"] == digest(folder / f"seed-{i}/settled.rgba32f"),
              f"DXR seed {i} changed after capture")
    return dict(exeSha256=data["exeHash"], provenanceSha256=digest(path), batchSha256=digest(summary_path),
                xmlSha256=SCENE_HASH, bundledSha256=BUNDLED_HASH)


def candidates(folder, frames):
    images = []
    for i in range(COUNT):
        path = folder / f"seed-{i}"
        m = json.loads((path / "manifest.json").read_text(encoding="utf-8-sig"))
        c, o, s = m["effectiveConfig"], m["output"], m["captures"]["settled"]
        check(digest(Path(m["scene"]["sourcePath"])) == SCENE_HASH, "Mismatched runtime XML")
        check(m["status"] == "complete" and m["scene"]["preset"] == "CornellBox"
              and not m["scene"]["dummyFallback"] and m["scene"]["lightCount"] == 1
              and (m["width"], m["height"]) == (W, H)
              and m["captures"]["first"]["frameIndex"] == 0 and s["frameIndex"] == frames - 1
              and m["settledFrames"] == s["accumulatedFrames"] == frames
              and abs(s["frameWeight"] * frames - 1) < 1e-4 and s["nonFiniteValues"] == 0
              and c["seedIndex"] == i and c["sampleMode"] == "MIS"
              and c["accumulationMode"] == "Average" and c["recursionDepthMax"] == 65
              and not c["restirEnabled"] and not c["directReference"]
              and abs(c["emissionBoost"] * o["preExposure"] - 1) < 1e-5
              and o["format"] == "rgba32f" and o["linear"] and o["channels"] == list("RGBA")
              and o["endianness"] == "little" and o["rowOrder"] == "top-left-first"
              and s["file"] == "settled.rgba32f", f"Unexpected configuration in {path}")
        images.append(capture(path))
    check(len({a.tobytes() for a in images}) == COUNT, "Duplicate DXR captures")
    return np.stack(images)


def reference(out, group, spp):
    images = []
    for i in range(COUNT):
        path = out / f"{group}-{i}"
        m = json.loads(path.with_suffix(".json").read_text())
        first = 10007 + 100 * (i if group == "pilot" else COUNT + i)
        check(m["xmlSha256"] == SCENE_HASH and m["exrSha256"] == digest(path.with_suffix(".exr")),
              f"Native reference changed: {path}")
        check(m["seeds"] == list(range(first, first + spp // 128))
              and m["variant"] == "llvm_ad_rgb" and m["version"] == mi.__version__
              and m["spp"] == spp and m["sppPerSeed"] == 128, path)
        images.append(exr(path.with_suffix(".exr")))
    return np.stack(images)


def error(a, b):
    # E||mean(a)-mean(b)||² = ||bias||² + var(a)/n_a + var(b)/n_b for independent groups.
    # For one frozen image, variance is conditional on that particular image.
    signal = np.mean(b.mean(0)**2)
    mse = np.mean((a.mean(0) - b.mean(0))**2)
    va = np.var(a, axis=0, ddof=1).mean()
    vb = np.var(b, axis=0, ddof=1).mean() if len(b) > 1 else 0.
    noise = va / len(a) + vb / len(b)
    return dict(rmse=np.sqrt(mse), nrmse=np.sqrt(mse / signal),
                spreadA=np.sqrt(va / signal), spreadB=np.sqrt(vb / signal),
                estimatedNoiseOfMeans=np.sqrt(noise / signal),
                residualNormalizedMSE=(mse - noise) / signal)


def intervals(dxr, native):
    """Nine two-sided tests. Each whole render is one replicate, never individual pixels."""
    from scipy.stats import ttest_ind

    regions = {"frame": np.s_[:, :, :, :], "interior": np.s_[:, 16:56, 44:84, :],
               "upperWall": np.s_[:, 24:30, 56:72, :]}
    result = {}
    for name, region in regions.items():
        a, b = [images[region].mean((1, 2)) for images in (dxr, native)]
        low, high = ttest_ind(a, b, equal_var=False).confidence_interval(1 - .05 / (3 * len(regions)))
        result[name] = dict(dxr=a.mean(0).tolist(), mitsuba=b.mean(0).tolist(),
                            difference=(a.mean(0) - b.mean(0)).tolist(),
                            lower=low.tolist(), upper=high.tolist(),
                            percent=(100 * (a.mean(0) - b.mean(0)) / b.mean(0)).tolist(),
                            lowerPercent=(100 * low / b.mean(0)).tolist(),
                            upperPercent=(100 * high / b.mean(0)).tolist())
    return result


def classify(family, tolerance):
    # Absolute radiance differences, shown as percentages of the observed native means.
    limits = np.array([[v["lowerPercent"], v["upperPercent"]] for v in family.values()])
    lo, hi = limits[:, 0], limits[:, 1]
    detected = bool(((lo > 0) | (hi < 0)).any())
    if tolerance is None:
        return "detected" if detected else "unresolved"
    if ((lo > tolerance) | (hi < -tolerance)).any():
        return "outside"
    if ((lo >= -tolerance) & (hi <= tolerance)).all():
        return "within"
    return "inconclusive"


def compare(out, folder, frames, report_path, tolerance):
    check(digest(SCENE.with_suffix(".exr")) == BUNDLED_HASH, "Bundled EXR changed")
    provenance = sources(folder, frames)
    dxr = candidates(folder, frames)
    pilot = reference(out, "pilot", 256)
    native = reference(out, "native", 4096)
    bundled = exr(SCENE.with_suffix(".exr")).reshape(1, H, 15, W, 15, 3).mean((2, 4))
    groups = {"dxr": dxr, "pilot": pilot, "native": native, "bundled": bundled}
    for name, group in groups.items():
        check(group.shape[1:] == (H, W, 3), name)
        check(len({v.tobytes() for v in group}) == len(group),
              f"Duplicate renders in {name}")
    report = dict(dxrFolder=str(folder.resolve()), version=mi.__version__, replicas=COUNT, dxrFrames=frames,
                  sources=provenance, intervals95BonferroniDXRMinusNative=intervals(dxr, native))
    tests = report["intervals95BonferroniDXRMinusNative"]
    report["statisticalResult"] = classify(tests, None)
    if tolerance is not None:
        check(0 < tolerance < np.inf, "Expected a positive finite percentage")
        report["tolerancePercent"] = tolerance
        report["practicalResult"] = classify(tests, tolerance)
        report["byRegion"] = {region: classify({region: interval}, tolerance)
                              for region, interval in tests.items()}
    # Controls on independent fresh Mitsuba renders, not on the candidate under test.
    blue = pilot.copy()
    blue[:, 24:30, 56:72, 2] *= 1.005
    report["controls"] = dict(clean=intervals(pilot, native),
                              plus1Percent=intervals(pilot * 1.01, native),
                              plusTenthPercent=intervals(pilot * 1.001, native),
                              upperWallBluePlusHalfPercent=intervals(blue, native))
    report["controls"]["dxrGain0.2Percent"] = intervals(dxr * 1.002, native)
    for percent in (.25, .5):
        blue = dxr.copy()
        blue[:, 16:56, 44:84, 2] *= 1 + percent / 100
        report["controls"][f"dxrInteriorBlue{percent}Percent"] = intervals(blue, native)
    for pair in ("dxr-pilot", "dxr-native", "dxr-bundled", "pilot-bundled", "native-bundled"):
        a, b = (groups[key] for key in pair.split("-"))
        tiles = [v.reshape(-1, 9, 8, 16, 8, 3).mean((2, 4)) for v in (a, b)]
        report[pair] = dict(full=error(a, b), tiles=error(*tiles),
                            interior=error(a[:, 16:56, 44:84], b[:, 16:56, 44:84]))
    save(report_path or out / ("comparison.json" if frames == 256 else "comparison-4096.json"), report)
    print("Signed difference", report["statisticalResult"], "| Practical band", report.get("practicalResult", "unspecified"))
    return {"inconclusive": 3, "outside": 4}.get(report.get("practicalResult"), 0)


def shift_control(out, folder, metadata):
    camera, light = read_samples(folder)
    check(camera == [metadata["camera"][0] + .5, metadata["camera"][1]]
          and light == metadata["emitterUV"], "Expected only a positive half-pixel shift in X")
    delta = capture(folder / "ray") - exr(out / "ray.exr")
    hit = np.any(capture(folder / "position") != 0, axis=2)
    ref = np.any(exr(out / "position.exr") != 0, axis=2)
    changed = int((abs(delta).max(2) > 1e-5).sum())
    result = dict(dxrFolder=str(folder.resolve()), dxrCamera=camera, nativeCamera=metadata["camera"],
                  changedRays=changed, hitDisagreements=int((hit != ref).sum()),
                  rayRmse=np.sqrt(np.mean(delta**2)))
    save(out / "shift-control.json", result)
    check(changed == W * H, "Half-pixel shift was not detected on every camera ray")


def audit(out, folder, shifted):
    """Only compare shading at corresponding surfaces; count excluded events separately."""
    metadata = json.loads((out / "fixed.json").read_text())
    check(metadata["version"] == mi.__version__ and metadata["xmlSha256"] == SCENE_HASH,
          "Reference version or scene changed")
    for field, expected in metadata["exrSha256"].items():
        check(digest(out / (field + ".exr")) == expected, f"Changed fixed reference layer {field}")
    if shifted:
        return shift_control(out, folder, metadata)
    check(read_samples(folder) == (metadata["camera"], metadata["emitterUV"]),
          "Sample pair differs. Regenerate with fixed --dxr <stage-folder>.")
    names = ["ray", "position", "normal", "emission", "combined", "direction", "estimated", "direct", "pdf"]
    native = {key: exr(out / (key + ".exr")) for key in names}
    dxr = {key: capture(folder / key) for key in names}

    def nonzero(a):
        return np.any(a > 0, axis=2)

    def hits(values):
        return np.any(values["position"] != 0, axis=2)

    def locations(mask):
        return np.argwhere(mask)[:, ::-1].tolist()

    common = hits(native) & hits(dxr)
    surface = common & (np.max(abs(native["normal"] - dxr["normal"]), 2) <= 1e-5)
    support = common & nonzero(native["estimated"]) & nonzero(dxr["estimated"])
    report = dict(dxrFolder=str(folder.resolve()), hits=int(hits(native).sum()),
                  normalDisagreements=locations(common & ~surface),
                  hitDisagreements=locations(hits(native) != hits(dxr)),
                  emissionDisagreements=locations(nonzero(native["emission"]) != nonzero(dxr["emission"])),
                  directSupportDisagreements=locations(nonzero(native["estimated"]) != nonzero(dxr["estimated"])),
                  comparableLightSamples=int(support.sum()),
                  visibilityDisagreements=locations(support & (nonzero(native["direct"]) != nonzero(dxr["direct"]))))
    check(common.any() and support.any(), "No comparable fixed ray or unoccluded light samples")
    for key in names:
        domain = support if key in ("pdf", "direction") else common if key in ("normal", "position") else np.s_[:, :]
        delta = dxr[key][domain] - native[key][domain]
        report[key] = dict(rmse=np.sqrt(np.mean(delta**2)), meanDelta=delta.reshape(-1, 3).mean(0).tolist(),
                           maxAbsolutePerChannel=np.max(abs(delta.reshape(-1, 3)), axis=0).tolist())
    # Report every mismatch first, then isolate the same-surface radiometry.
    for key in ("direct", "estimated", "emission", "combined"):
        delta = abs(dxr[key] - native[key])
        report[key]["failedPixels"] = locations(np.any(delta > 1e-5 * (1 + abs(native[key])), axis=2))
        report[key]["sameSurfaceMax"] = float(np.max(delta[surface]))
    light_pdf = native["pdf"][:, :, 0][support]
    report["pdf"]["lightMaxRelative"] = float(np.max(abs(dxr["pdf"][:, :, 0][support] / light_pdf - 1)))
    visible = nonzero(native["direct"])
    tests = capture(folder / "visibility")
    for channel, mode in enumerate(("stock", "closest", "segment")):
        report[mode] = locations(support & (visible != (tests[:, :, channel] > 0)))
    failed = [k for k in ("hitDisagreements", "normalDisagreements", "emissionDisagreements",
                          "directSupportDisagreements", "visibilityDisagreements", "stock", "closest", "segment")
              if report[k]]
    failed.extend(k for k in ("direct", "estimated", "emission", "combined") if report[k]["failedPixels"])
    for name, bound in (("ray", 1e-6), ("position", 3e-5), ("direction", 3e-5)):
        if max(report[name]["maxAbsolutePerChannel"]) > bound:
            failed.append(name)
    if report["pdf"]["lightMaxRelative"] > 1e-3 or max(report["pdf"]["maxAbsolutePerChannel"][1:]) > 1e-5:
        failed.append("pdf")
    report["failedChecks"] = failed
    save(out / "audit.json", report)
    if failed:
        raise SystemExit(f"Fixed probe discrepancies: {failed}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=["jitter", "render", "capture", "compare", "fixed", "audit"])
    parser.add_argument("--output", type=Path, default=ROOT / ".validation/mitsuba-error")
    parser.add_argument("--dxr", type=Path, help="Folder of seed-N or named stage captures")
    parser.add_argument("--exe", type=Path, help="DXRPlayground.exe for capture")
    parser.add_argument("--workdir", type=Path, default=ROOT, help="DXR checkout for capture")
    parser.add_argument("--frames", type=int, choices=[256, 4096], default=256, help="DXR capture and comparison budget")
    parser.add_argument("--report", type=Path, help="Optional comparison JSON destination")
    parser.add_argument("--tolerance-percent", type=float, help="Positive finite +/- percentage for all nine intervals")
    parser.add_argument("--shift-control", action="store_true", help="Audit an intentional +0.5 pixel DXR X shift")
    args = parser.parse_args()
    if args.shift_control and args.action != "audit":
        parser.error("--shift-control applies only to audit against an existing fixed reference")
    if args.tolerance_percent is not None:
        if args.action != "compare":
            parser.error("--tolerance-percent applies only to compare")
        if not 0 < args.tolerance_percent < np.inf:
            parser.error("--tolerance-percent must be finite and greater than zero")
    check(digest(SCENE) == SCENE_HASH, "Unexpected Cornell XML")
    if args.action == "capture":
        if not args.exe or not args.dxr:
            parser.error("Specify --exe and a new --dxr folder for capture")
        run_dxr(args)
        raise SystemExit(0)
    if args.action in ("compare", "audit") and not args.dxr:
        parser.error("Specify --dxr for comparisons")
    mi.set_variant("llvm_ad_rgb" if args.action in ("jitter", "render") else "scalar_rgb")
    args.output.mkdir(parents=True, exist_ok=True)
    if args.action == "jitter":
        jitter(args.output)
    elif args.action == "render":
        render(args.output)
    elif args.action == "compare":
        raise SystemExit(compare(args.output, args.dxr, args.frames, args.report, args.tolerance_percent))
    elif args.action == "fixed":
        (args.output / "fixed").mkdir(exist_ok=True)
        fixed(args.output / "fixed", args.dxr)
    else:
        audit(args.output / "fixed", args.dxr, args.shift_control)
