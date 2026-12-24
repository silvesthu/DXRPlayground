r"""Check a 1 spp DXR render against Mitsuba 3.8.0 llvm_ad_rgb on Windows.

Use the existing Python environment with DRJIT_LIBLLVM_PATH pointing to LLVM-C.dll.
Run from the checkout. Each output directory must be new.

  python Misc/MitsubaOneSample.py --scene CornellBox --seed 0 --output .validation/native
  python Misc/MitsubaOneSample.py --scene VeachMIS --seed 19 --output .validation/ggx

Append --exe build-cmake/Debug/DXRPlayground.exe for GPU capture. The default
--gate exact exits 1 on any bit difference, including signed zero, or if the
native camera or depth-limited replay fails its bitwise self-check. A depth-0
--gate samples checks both raw words and jitter/film on every pixel, then
checks emitter, BSDF and roulette draws where both renderers reached a hit.
Exit 0 means the chosen gate passed. Failed gates exit 1. A reference-only
run checks the native replay and makes no DXR claim. The report counts the first
bit difference per pixel and separately shows a diagnostic band.
The band is exact for RNG and sample fields, otherwise 1e-5*(1+abs(reference)).
The RGB reference is always the original mi.render output. A nonzero depth selects
one vertex after replaying prior draws. The negative control --inject-jitter
swaps just the captured jitter channels before analysis.

Only the original perspective, RGB, independent, box-filter fixtures are tested.
Use --full-frame to compare final RGB only at the original XML dimensions.
The default 128x72 diagnostic inspects a single path vertex and the full image.
comparison.html shows the comparison.png triptych and bit-differences.png.
The latter highlights every unequal pixel, even a signed-zero difference.
Use --dxr <folder> to read an existing capture without re-rendering on GPU.
The XML's path depth and roulette depth or direct sample counts are preserved.
Both renderers use 1 spp without exposure fitting.
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

import drjit as dr
import mitsuba as mi
import numpy as np

sys.dont_write_bytecode = True
from MitsubaCornell import ROOT, SCENE, SCENE_HASH, check, digest, save, shader_hashes


SCENES = {"CornellBox": SCENE, "VeachMIS": SCENE.parents[1] / "veach-mis/scene_ggx_v3.xml"}


def mis(a, b):
    weight = a * a / (a * a + b * b)
    return dr.select(dr.isfinite(weight), weight, 0)


def unequal_bits(a, b):
    check(a.dtype == b.dtype == np.float32 and a.shape == b.shape, "Expected matching float32 data")
    return a.view(np.uint32) != b.view(np.uint32)


def replay_error(report, name, reference, replay):
    report[name + "MaxAbs"] = float(abs(reference - replay).max())
    report[name + "UnequalPixels"] = int(unequal_bits(reference, replay).any(axis=2).sum())


def native(args, report):
    """Reference the native image first, then expose the selected vertex with the same plugins."""
    w, h = args.width, args.height
    direct = args.scene == "VeachMIS"
    xml = SCENES[args.scene]
    xml_hash = "1D674FE485D8A1C25FC0B516E7852BB78639C1A2067158E99C4A60DE9FAC226A" if direct else SCENE_HASH
    check(digest(xml) == xml_hash, "Expected the original pinned XML")
    kwargs = {} if args.full_frame else dict(resx=w, resy=h)
    scene = mi.load_file(str(xml), spp=1, **kwargs)
    sensor, = scene.sensors()
    integrator = scene.integrator()
    w, h = map(int, sensor.film().size())
    args.width, args.height = w, h
    check(sensor.sampler().class_name() == "IndependentSampler"
          and sensor.film().rfilter().class_name() == "BoxFilter"
          and integrator.class_name() == ("DirectIntegrator" if direct else "PathIntegrator"),
          "Unexpected sensor or integrator")
    report.update(xml=str(xml), xmlSha256=digest(xml), sensor=str(sensor), integrator=str(integrator),
                  version=mi.__version__, drjit=dr.__version__, variant=mi.variant(),
                  width=w, height=h, spp=1, seed=args.seed, scene=args.scene)
    image = np.array(mi.render(scene, spp=1, seed=args.seed))
    check(image.shape == (h, w, 3) and np.isfinite(image).all(), "Invalid native image")

    # sampler.cpp and integrator.cpp, JIT branch. PCG32's vector constructor
    # adds a lane offset. Call seed() explicitly, as in PCG32Sampler::seed.
    i = dr.arange(mi.UInt, w * h)
    sampler = sensor.sampler().clone()
    sampler.set_samples_per_wavefront(1)
    sampler.seed(args.seed, w * h)
    a, b = mi.sample_tea_32(mi.UInt(args.seed), i)
    pcg = mi.PCG32()
    pcg.seed(mi.UInt64(a), mi.UInt64(b))
    raw_rng = mi.PCG32(pcg)
    stream = sampler.clone()
    dimensions = 7 if direct else 2 + 6 * 6
    check(all(dr.all(stream.next_1d() == pcg.next_float32()) for _ in range(dimensions)),
          "Independent sampler stream differs from TEA/PCG32")
    report["rngScalarsChecked"] = w * h * dimensions
    jitter = sampler.next_2d()
    film = (mi.Point2f(i % w, i // w) + jitter) * mi.Vector2f(1 / w, 1 / h)
    ray, weight = sensor.sample_ray_differential(0, 0, film, (.5, .5))
    color, _, _ = integrator.sample(scene, sampler.clone(), ray)

    def rgb(value):
        return np.array(value).T.reshape(h, w, 3)

    replay = rgb(weight * color)
    # The native render remains the image oracle even if a diagnostic replay
    # diverges. Expose these separately, including differences in signed zero.
    report["miRenderSha256"] = hashlib.sha256(image.tobytes()).hexdigest()
    replay_error(report, "cameraReplay", image, replay)
    if args.full_frame:
        # Classify adjacent native primary rays by shape. This describes
        # silhouettes only, not shadow boundaries or later path decisions.
        si = scene.ray_intersect(ray, mi.RayFlags.All, True)
        ids = np.array(dr.reinterpret_array(mi.UInt, si.shape)).reshape(h, w)
        boundary = np.zeros_like(ids, dtype=bool)
        for grid, edge in ((ids, boundary), (ids.T, boundary.T)):
            changed = grid[1:] != grid[:-1]
            edge[1:] |= changed
            edge[:-1] |= changed
        return {"None": image, "shapeBoundary": boundary}



    raw_x, raw_y = raw_rng.next_uint32(), raw_rng.next_uint32()
    stages = {}

    def stage(name, *values, mask=True):
        v = dr.select(mask, mi.Vector4f(*values), 0)
        stages[name] = np.array(v).T.reshape(h, w, 4)

    if args.depth == 0:
        stage("Rng", raw_x & 65535, raw_x >> 16, raw_y & 65535, raw_y >> 16)
        stage("Jitter", *jitter, *film)
    active, throughput = mi.Bool(True), mi.Color3f(1)
    partial = mi.Color3f(0)
    ctx = mi.BSDFContext()
    si = scene.ray_intersect(ray, mi.RayFlags.All, True)
    for depth in range(args.depth + 1):
        hit = active & si.is_valid()
        emitter = si.emitter(scene)
        surface = hit & (emitter == None)
        uv = sampler.next_2d()
        ds, em = scene.sample_emitter_direction(si, uv, True, hit)
        bsdf = si.bsdf(ray)
        # direct.cpp passes both draws as arguments to sample(). On the tested
        # Windows wheel next_2d runs first. path.cpp sequences them explicitly.
        if direct:
            direction, lobe = sampler.next_2d(), sampler.next_1d()
        else:
            lobe, direction = sampler.next_1d(), sampler.next_2d()
        f, p = bsdf.eval_pdf(ctx, si, si.to_local(ds.d), hit)
        bs, beta = bsdf.sample(ctx, si, lobe, direction, hit)
        mis_weight = mis(ds.pdf, p)
        # Match direct.cpp and path.cpp separately, down to the RGB product
        # order. The path integrator fuses each accumulation with throughput.
        nee = dr.select(hit & (ds.pdf != 0), mis_weight * f * em if direct else f * em * mis_weight, 0)
        wo = si.to_world(bs.wo)
        next_ray = si.spawn_ray(wo)
        next_beta = throughput * beta
        alive = surface & dr.any(next_beta != 0)
        if not direct:
            draw = sampler.next_1d()
            prob = dr.minimum(dr.max(next_beta), .95)
            roulette = depth + 1 >= 5
            if roulette:
                alive &= draw < prob
                next_beta = dr.select(alive, next_beta * dr.rcp(prob), 0)

        if depth == 0:
            partial = emitter.eval(si, hit)
            report.update(primaryHits=dr.count(hit)[0], primarySurfaces=dr.count(surface)[0])
            if direct:
                report["ggx"] = {s.id(): dict(bsdf=str(s.bsdf()), hits=dr.count(si.shape == s)[0])
                                 for s in scene.shapes() if "RoughConductor" in str(s.bsdf())}
                check(len(report["ggx"]) == 4 and all(m["hits"] and "distribution = ggx" in m["bsdf"]
                      and "sample_visible = 0" in m["bsdf"] for m in report["ggx"].values()),
                      "Expected four visible non-VNDF GGX plates")

        # Include emission from the next vertex after the RR test. Compare
        # the traced prefix to a separate native integration with this depth.
        second = scene.ray_intersect(next_ray, alive)
        e = second.emitter(scene, alive)
        light_hit = alive & (e != None)
        pdf = scene.pdf_emitter_direction(si, mi.DirectionSample3f(scene, second, si), light_hit)
        radiance = e.eval(second, light_hit)
        if direct:
            partial += nee
            partial += dr.select(light_hit, next_beta * radiance * mis(bs.pdf, pdf), 0)
        else:
            partial = dr.fma(throughput, nee, partial)
            partial = dr.select(light_hit, dr.fma(next_beta, radiance * mis(bs.pdf, pdf), partial), partial)
        if depth == args.depth:
            # Check the joint dimension assignment against a native integrator.
            target = image
            if not direct:
                short = mi.load_dict(dict(type="path", max_depth=depth + 2))
                target = np.array(mi.render(scene, spp=1, seed=args.seed, integrator=short))
            replay_error(report, "prefixReplay", target, rgb(weight * partial))

            # DXR records the emitter density before testing visibility.
            raw, _ = scene.sample_emitter_direction(si, uv, False, hit)
            visible = dr.any(em != 0)
            index, _, _ = scene.sample_emitter(uv.x, hit)
            stage("RayOrigin", *ray.o, ray.maxt, mask=active)
            stage("RayDirection", *ray.d, 1, mask=active)
            stage("HitPosition", *si.p, 1, mask=hit)
            stage("Normal", *si.sh_frame.n, 1, mask=hit)
            stage("Tangent", *si.sh_frame.s, 1, mask=hit)
            stage("Throughput", *throughput, 1, mask=hit)
            stage("LightSample", *uv, index, 1, mask=hit)
            # Sampling the same emissive sphere can return a zero-length
            # segment with undefined direction in Mitsuba. Record every such
            # case and use zero for the absent direction when comparing.
            null_segment = hit & (ds.dist == 0)
            check(dr.all(~null_segment | ((raw.pdf == 0) & ~visible)), "Invalid light segment")
            report["zeroLengthLightSegmentsXY"] = np.argwhere(np.array(null_segment).reshape(h, w))[:, ::-1].tolist()
            stage("LightDirection", *ds.d, ds.dist, mask=hit & ~null_segment)
            stage("LightPdfs", raw.pdf, p, mis(raw.pdf, p), visible, mask=hit)
            stage("Direct", *(throughput * nee), visible, mask=hit)
            stage("BSDFSample", lobe, *direction, 1, mask=hit)
            stage("BSDFDirection", *wo, bs.pdf, mask=hit)
            stage("BSDFWeight", *beta, bs.eta, mask=hit)
            if not direct:
                stage("RussianRoulette", draw, prob, int(roulette), alive, mask=hit)

        active, ray, throughput, si = alive, next_ray, next_beta, second
    stages["None"] = image
    return stages


def render(args, folder, report):
    exe = args.exe.resolve(strict=True)
    sources = shader_hashes(ROOT)
    report.update(shaderSha256=sources, executableSha256=digest(exe))
    cmd = [str(exe), "-headless", "--validate", "--scene", args.scene, "--output", str(folder),
           "--sampling", "Mitsuba", "--seed-index", str(args.seed), "--settled-frames", "1"]
    if not args.full_frame:
        cmd += ["--width", str(args.width), "--height", str(args.height),
                "--mitsuba-inspect-all", "--mitsuba-inspect-depth", str(args.depth)]
    subprocess.run(cmd, cwd=ROOT, check=True, timeout=args.timeout, creationflags=subprocess.CREATE_NO_WINDOW)
    check(shader_hashes(ROOT) == sources and digest(exe) == report["executableSha256"], "Sources changed")


def capture(args, stages, report):
    folder = args.dxr or args.output.resolve() / "dxr"
    if args.exe:
        render(args, folder, report)
    report["captureFolder"] = str(folder.resolve())
    manifest = folder / "manifest.json"
    m = json.loads(manifest.read_text(encoding="utf-8-sig"))
    config, output, first = m["effectiveConfig"], m["output"], m["captures"]["first"]
    check(m["status"] == "complete" and m["scene"]["preset"] == args.scene
          and not m["scene"]["dummyFallback"] and digest(ROOT / m["scene"]["sourcePath"]) == report["xmlSha256"]
          and (m["width"], m["height"]) == (args.width, args.height)
          and config["seedIndex"] == args.seed and config["sampleMode"] == "MIS"
          and not config["restirEnabled"] and not config["directReference"]
          and np.float32(config["emissionBoost"]) * np.float32(output["preExposure"]) == 1
          and output["format"] == "rgba32f" and output["channels"] == list("RGBA") and output["linear"]
          and output["endianness"] == "little" and output["rowOrder"] == "top-left-first"
          and first["frameIndex"] == 0 and first["accumulatedFrames"] == first["frameWeight"] == 1
          and not first["nonFiniteValues"] and first["file"] == "first.rgba32f", "Invalid capture")
    metadata = m["mitsuba"]
    direct = args.scene == "VeachMIS"
    if "sha256" in metadata:
        check(metadata["sha256"]["sceneXml"].upper() == report["xmlSha256"], "Wrong captured XML hash")
        report["captureSources"] = metadata["sha256"]
    check(metadata["integrator"] == ("direct" if direct else "path")
          and config["accumulationMode"] == "Average" and config["recursionDepthMax"] == metadata["maxDepth"]
          and metadata["fovAxis"] == "x" and metadata["horizontalFov"] == (35 if direct else 45)
          and np.float32(metadata["nearClip"]) == np.float32(.01) and metadata["farClip"] == 10000
          and metadata["maxDepth"] == (2 if direct else 65) and (direct or metadata["rrDepth"] == 5)
          and metadata["sensor"] == "perspective" and metadata["filter"] == "box"
          and metadata["sampler"] == "independent" and metadata["effectiveSeed"] == args.seed
          and metadata["sampleCount"] == m["settledFrames"] == 1
          and (not args.full_frame or (metadata["xmlWidth"], metadata["xmlHeight"]) == (args.width, args.height))
          and metadata["inspectionDepth"] == args.depth and metadata["inspection"] == "None"
          and set(stages) - {"None"} <= set(metadata["inspectionLayers"]),
          "Incorrect integrator or inspection metadata")
    report["manifestSha256"] = digest(manifest)
    hashes = report["captureSha256"] = {}
    for name in stages:
        path = folder / ("first.rgba32f" if name == "None" else "mitsuba-" + name + ".rgba32f")
        check(path.stat().st_size == args.width * args.height * 16, f"Invalid RGBA32F length for {name}")
        hashes[name] = digest(path)
        image = np.fromfile(path, "<f4").reshape(args.height, args.width, 4)
        yield name, image[:, :, :3] if name == "None" else image


def visibility_replay(args, stages, dxr):
    """Does changing just the position reproduce a visibility disagreement?"""
    wrong = stages["Direct"][..., 3] != dxr["Direct"][..., 3]
    same_draw = np.all(stages["LightSample"] == dxr["LightSample"], axis=2)
    test = wrong & same_draw & (stages["HitPosition"][..., 3] != 0)
    count = int(test.sum())
    if not count:
        return {"tested": 0}
    scene = mi.load_file(str(SCENES[args.scene]), resx=args.width, resy=args.height, spp=1)
    uv = mi.Point2f(stages["LightSample"][test, :2].T)
    si = dr.zeros(mi.SurfaceInteraction3f, count)
    si.n = mi.Normal3f(stages["Normal"][test, :3].T)

    def visible(values):
        si.p = mi.Point3f(values["HitPosition"][test, :3].T)
        _, em = scene.sample_emitter_direction(si, uv, True)
        return np.array(dr.any(em != 0))

    control = visible(stages) == stages["Direct"][test, 3]
    reproduced = control & (visible(dxr) == dxr["Direct"][test, 3])
    return dict(tested=count, controlMatches=int(control.sum()), reproduced=int(reproduced.sum()),
                examplesXY=np.argwhere(test)[reproduced, ::-1][:12].tolist())


def sample_gate(native, dxr, records):
    # A different intersection can legitimately terminate one random stream.
    # Keep those lanes visible in both the full comparison and hit counts.
    a, b = (v["HitPosition"][..., 3] != 0 for v in (native, dxr))
    common = a & b
    draws = {"LightSample": 2, "BSDFSample": 3}
    if "RussianRoulette" in native:
        draws["RussianRoulette"] = 1
    mismatch = {}
    for name, count in draws.items():
        x, y = (v[name][common, :count].view(np.uint32) for v in (native, dxr))
        mismatch[name] = int(np.count_nonzero(x != y))
    camera = not (records["Rng"]["unequalPixels"] or records["Jitter"]["unequalPixels"])
    return dict(passed=bool(camera and common.any() and not any(mismatch.values())),
                rngAndFilmExact=camera, commonHits=int(common.sum()), differentHitMask=int((a != b).sum()),
                comparableDraws=int(common.sum()) * sum(draws.values()), unequalDraws=mismatch)


# Keep exact float mismatches separate from the diagnostic band. Samples
# and event flags must match exactly. The band is not a rendering tolerance.
SAMPLES = {"Rng", "Jitter", "LightSample", "BSDFSample"}


def compare(native, dxr):
    unmatched = np.ones(next(iter(dxr.values())).shape[:2], bool)
    first_bit = unmatched.copy()
    records = {}
    failures = {}
    for name, value in dxr.items():
        ref = native[name]
        check(value.shape == ref.shape and np.isfinite(value).all() and np.isfinite(ref).all(), name)
        delta = abs(value.astype(np.float64) - ref)
        bit_diff = unequal_bits(value, ref)
        different = np.any(bit_diff, axis=2)
        outside = different if name in SAMPLES else np.any(delta > 1e-5 * (1 + abs(ref)), axis=2)
        if name == "RussianRoulette":
            outside |= value[..., 0] != ref[..., 0]
        failures[name] = outside
        first = outside & unmatched
        unmatched &= ~outside
        y, x = np.unravel_index(delta.max(2).argmax(), outside.shape)
        records[name] = dict(unequalPixels=int(different.sum()), outsideBand=int(outside.sum()),
                             relativeL2=float(np.linalg.norm(delta) / np.linalg.norm(ref.astype(np.float64))) if ref.any() else None,
                             unequalByChannel=bit_diff.sum((0, 1)).tolist(),
                             maxAbsByChannel=delta.max((0, 1)).tolist(), firstOutsideBand=int(first.sum()), maxAbs=float(delta.max()),
                             rmse=float(np.sqrt(np.mean(delta**2))), worstXY=[int(x), int(y)],
                             native=ref[y, x].tolist(), dxr=value[y, x].tolist())
        records[name]["firstUnequalPixels"] = int((first_bit & different).sum())
        first_bit &= ~different
        if different.any():
            y, x = np.argwhere(different)[0]
            records[name]["firstBitDifference"] = dict(x=int(x), y=int(y), native=ref[y, x].tolist(), dxr=value[y, x].tolist())
        if first.any():
            y, x = np.argwhere(first)[0]
            records[name]["example"] = dict(x=int(x), y=int(y), native=ref[y, x].tolist(), dxr=value[y, x].tolist())
    # Keep all pixels in the primary comparison. This breakdown separates
    # changes in the first intersection from shadow decisions at matched hits.
    rgb_error = abs(native["None"].astype(np.float64) - dxr["None"]).max(2)
    image = records["None"]
    image["pixelMaxAbsQuantiles"] = {str(q): float(np.quantile(rgb_error, q)) for q in (.5, .95, .99, .999)}
    indices = np.argpartition(-rgb_error.ravel(), 9)[:10]
    image["topXY"] = np.stack(np.unravel_index(indices[np.argsort(-rgb_error.ravel()[indices])], rgb_error.shape), axis=1)[:, ::-1].tolist()
    if "HitPosition" not in failures:
        return records, {}
    hit = failures["HitPosition"]
    vis_a = native["Direct"][..., 3] != 0
    vis_b = dxr["Direct"][..., 3] != 0
    changed = vis_a != vis_b
    final = failures["None"]
    decision = dict(hitAndImage=int((hit & final).sum()),
                    visibilityAndImageAtMatchedPosition=int((~hit & changed & final).sum()),
                    otherImage=int((~hit & ~changed & final).sum()),
                    visibleOnlyNativeAtMatchedPosition=int((~hit & vis_a & ~vis_b).sum()),
                    visibleOnlyDXRAtMatchedPosition=int((~hit & ~vis_a & vis_b).sum()))
    return records, decision


def preview(out, expected, actual):
    # Left to right: native, candidate, and 32x absolute linear error.
    panel = np.concatenate((expected, actual, 32 * abs(expected - actual)), axis=1)
    mi.Bitmap(panel).convert(mi.Bitmap.PixelFormat.RGB, mi.Struct.Type.UInt8, True).write(str(out / "comparison.png"))
    del panel

    # A zero numerical error can still be a signed-zero mismatch. Give
    # every unequal RGB bit pattern a visible color, including those pixels.
    changed = unequal_bits(expected, actual).any(axis=2)
    error = np.max(abs(expected.astype(np.float64) - actual), axis=2)
    gain = np.clip(error * (2**22), 0, 1)
    heat = np.full(expected.shape, (13, 20, 30), dtype=np.uint8)
    heat[changed] = (255, 71, 54)
    heat[..., 1][changed] += (177 * gain[changed]).astype(np.uint8)
    heat[changed & (error == 0)] = (180, 124, 255)
    mi.Bitmap(heat).write(str(out / "bit-differences.png"))
    (out / "comparison.html").write_text(f"""<!doctype html>
<meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>Mitsuba 1 spp comparison</title>
<style>
body {{background:#121b25;color:#edf6ff;font:16px/1.5 system-ui;margin:3vw auto;max-width:1400px;padding:0 2vw}}
img {{display:block;width:100%;image-rendering:pixelated}}
h1,h2 {{font-weight:600;margin-bottom:0}}
p {{margin-top:.3em}}
i {{display:inline-block;width:.95em;height:.95em;margin:0 .4em 0 1em;vertical-align:-.1em;border:1px solid #798998}}
a {{color:#9dd9ff}}
</style>
<h1>Mitsuba and DXR at 1 spp</h1>
<p>From left to right, the native render, DXR, and 32× absolute linear RGB error.</p>
<img src="comparison.png" alt="Native render, DXR and 32× error">
<h2>{int(changed.sum()):,} of {changed.size:,} pixels differ in raw RGB</h2>
<p><i style="background:#0d141e"></i>Bit exact
<i style="background:#b47cff"></i>Signed zero only
<i style="width:4em;background:linear-gradient(to right,#ff4736,#fff836)"></i>
Largest channel error, from above zero to 2⁻²² or larger (4,194,304× gain)</p>
<a href="bit-differences.png"><img src="bit-differences.png" alt="Raw RGB mismatch map"></a>
<p><a href="report.json">Open the numerical report</a></p>
""", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--scene", choices=SCENES, default="CornellBox")
    parser.add_argument("--full-frame", action="store_true", help="Use the original XML film size and compare final RGB only.")
    parser.add_argument("--width", type=int)
    parser.add_argument("--height", type=int)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--depth", type=int, default=0)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--dxr", type=Path, help="Read an existing capture. Recorded executable hashes are not rechecked.")
    source.add_argument("--exe", type=Path, help="Launch the built renderer and compare all stages.")
    parser.add_argument("--timeout", type=int, default=600, help="Renderer process timeout in seconds with --exe (default 600).")
    parser.add_argument("--inject-jitter", action="store_true", help="Negative control. Swap captured film draws in memory.")
    parser.add_argument("--gate", choices=["exact", "samples"], default="exact")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.gate == "samples" and (args.full_frame or args.depth or not (args.exe or args.dxr)):
        parser.error("--gate samples requires --exe or --dxr with stage inspection at depth zero")
    if args.full_frame and (args.width or args.height or args.depth or args.inject_jitter):
        parser.error("--full-frame uses native dimensions without stage inspection")
    if any(size is not None and not 8 <= size <= 4096 for size in (args.width, args.height)):
        parser.error("Expected each stage dimension in [8, 4096]")
    args.width = args.width or 128
    args.height = args.height or 72
    if args.depth not in range(6) or (args.depth and args.scene == "VeachMIS"):
        parser.error("Inspect Cornell depths 0..5 or Veach direct depth 0")
    if not 0 <= args.seed <= 2147483647:
        parser.error("Expected seed in [0, 2147483647]")
    if args.inject_jitter and (not (args.exe or args.dxr) or args.depth):
        parser.error("The negative control requires --exe or --dxr and --depth 0")
    mi.set_variant("llvm_ad_rgb")
    check(mi.__version__ == "3.8.0" and dr.__version__ == "1.3.1", "Expected Mitsuba 3.8.0 and Dr.Jit 1.3.1")
    report = dict(inspectionDepth=args.depth, scriptSha256=digest(Path(__file__)))
    stages = native(args, report)
    report["nativeSelfCheckBitExact"] = not (report["cameraReplayUnequalPixels"]
                                             or report.get("prefixReplayUnequalPixels", 0))
    print("Native self-check bit exact", report["nativeSelfCheckBitExact"])
    check(all(np.isfinite(v).all() for v in stages.values()), "Invalid native stages")
    args.output.mkdir(exist_ok=False, parents=True)
    np.savez(args.output / "native.npz", **stages)
    # Same bytes as the DXR inspection dumps, independent of the npz container.
    report["nativeLayerSha256"] = {name: hashlib.sha256(layer.astype("<f4", copy=False).tobytes()).hexdigest()
                                   for name, layer in stages.items() if layer.ndim == 3 and layer.shape[2] == 4}
    if args.exe or args.dxr:
        edges = stages.pop("shapeBoundary", None)
        dxr = dict(capture(args, stages, report))
        if args.inject_jitter:
            dxr["Jitter"][..., :2] = dxr["Jitter"][..., 1::-1].copy()
            report["negativeControl"] = "Swapped captured film draws in memory"
        records, report["decisionCounts"] = compare(stages, dxr)
        report["comparison"] = records

        if args.full_frame:
            reference = stages["None"]
            failed = np.any(abs(dxr["None"].astype(np.float64) - reference) > 1e-5 * (1 + abs(reference)), axis=2)
            report["nativeShapeBoundary"] = dict(pixels=int(edges.sum()), outsideBand=int((edges & failed).sum()),
                                                  otherOutsideBand=int((~edges & failed).sum()))
        else:
            exact_draws = all(not records[name]["unequalPixels"] for name in SAMPLES & records.keys())
            report["positionOnlyVisibilityReplay"] = visibility_replay(args, stages, dxr)
            report["samplingBitExact"] = exact_draws and not records.get("RussianRoulette", {}).get("unequalByChannel", [0])[0]
        report["miRenderBitExact"] = not records["None"]["unequalPixels"]
        report["bitExact"] = not any(m["unequalPixels"] for m in records.values())
        report["firstBitDifference"] = next((name for name, m in records.items() if m["unequalPixels"]), None)
        report["firstOutsideBand"] = next((name for name, m in records.items() if m["firstOutsideBand"]), None)
        if not args.full_frame and args.depth == 0:
            report["sampleGate"] = sample_gate(stages, dxr, records)
        passed = (report["bitExact"] and report["nativeSelfCheckBitExact"] if args.gate == "exact"
                  else report["sampleGate"]["passed"])
        report["gate"] = dict(name=args.gate, passed=passed)
        print("Gate", args.gate, "PASS" if passed else "FAIL", "| All bits exact", report["bitExact"],
              "| mi.render RGB exact", report["miRenderBitExact"])
        preview(args.output, stages["None"], dxr["None"])
        for name, m in records.items():
            print(f"{name:20} unequal {m['unequalPixels']:6} first-bit {m['firstUnequalPixels']:6} outside {m['outsideBand']:6} first {m['firstOutsideBand']:6} max {m['maxAbs']:.8g}")
    save(args.output / "report.json", report)
    if not (args.exe or args.dxr):
        passed = report["nativeSelfCheckBitExact"]
    if not passed:
        raise SystemExit(1)
