# HG Backward Scattering Sphere

The medium uses albedo = 0.8, sigma_t = 1, and Henyey-Greenstein g = -0.7.

All validation folders share the same non-medium scene:

- Mitsuba volpath, max_depth = -1, rr_depth = 8.
- Perspective camera at (0, 0, -4), FOV 35.
- 256 x 256 linear EXR, independent sampler, 8192 spp.
- Unit sphere at the origin with a null boundary BSDF.
- Visible green emissive backplate behind the sphere at (0, 0, 2.5), radiance 0, 3, 0.
- Shared red side/key rectangle light at (-1.5, 2, -2), radiance 20, 0, 0.

Only the medium block differs between XML files.

Run render_cuda.bat from this directory to regenerate the EXR output with Mitsuba cuda_ad_rgb.