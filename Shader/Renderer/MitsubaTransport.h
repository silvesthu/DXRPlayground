#pragma once

#include "Renderer/MitsubaSampling.h"
#include "Renderer/MitsubaIntersection.h"
#include "Validation/MitsubaInspect.h"

namespace MitsubaTransport
{
	// Preserve the product and addition rounding errors until the final
	// sum. A bare mad can be split into two rounded operations in DXIL.
	float3 AffinePoint(float3 a, float b, float3 c)
	{
		precise float3 product = a * b;
		precise float3 product_error = mad(a, b, -product);
		precise float3 sum = product + c;
		precise float3 delta = sum - product;
		precise float3 sum_error = (product - (sum - delta)) + (c - delta);
		precise float3 result = sum + (sum_error + product_error);
		return result;
	}

	// Mitsuba 3.8.0, Dr.Jit 1.3.1 LLVM RGB. Keep each rounding point from
	// the native sincos range reduction and polynomial for sampled angles.
	float2 CosSin(float inPhi)
	{
		precise float angle = abs(inPhi);
		uint sector = (uint(angle * asfloat(0x3fa2f983u)) + 1u) & ~1u;
		precise float r = angle - float(sector) * asfloat(0x3f490000u);
		r -= float(sector) * asfloat(0x397da000u);
		r -= float(sector) * asfloat(0x33222169u);
		precise float x = r * r;
		precise float xx = x * x;
		precise float c = mad(xx, asfloat(0x37ccf5ceu), mad(x, asfloat(0xbab6061au), asfloat(0x3d2aaaa5u)));
		precise float s = mad(xx, asfloat(0xb94ca1f9u), mad(x, asfloat(0x3c08839eu), asfloat(0xbe2aaaa3u)));
		precise float tail = c * x;
		precise float base = mad(-0.5, x, 1.0);
		// FastTwoSum applies because the constant term dominates on
		// the reduced interval. Preserve the multiply residual as well.
		precise float product = tail * x;
		precise float residual = mad(tail, x, -product);
		precise float sum = product + base;
		precise float error = (base - sum) + product;
		c = sum + (error + residual);
		s = mad(s * x, r, r);
		float2 result = (sector & 2u) != 0 ? float2(s, c) : float2(c, s);
		uint2 signs = uint2((sector + 2u) << 29, (sector << 29) ^ asuint(inPhi));
		return asfloat(asuint(result) ^ (signs & 0x80000000u));
	}

	float3 CosineHemisphere(float2 inSample)
	{
		precise float2 p = mad(2.0, inSample, -1.0);
		bool swap_axes = abs(p.x) < abs(p.y);
		precise float r = swap_axes ? p.y : p.x;
		precise float phi = MitsubaSampling::Div(asfloat(0x3f490fdbu) * (swap_axes ? p.x : p.y), r);
		if (swap_axes)
			phi = asfloat(0x3fc90fdbu) - phi;
		precise float2 disk = r * CosSin(r == 0 ? 0 : phi);
		precise float z2 = 1.0 - mad(disk.y, disk.y, disk.x * disk.x);
		return float3(disk, MitsubaSampling::Sqrt(max(z2, 0)));
	}

	float PowerWeight(float inA, float inB)
	{
		precise float a = inA * inA;
		precise float b = inB * inB;
		precise float w = MitsubaSampling::Div(a, a + b);
		return isfinite(w) ? w : 0;
	}

	float3 Offset(float3 inPosition, float3 inNormal, float3 inDirection)
	{
		precise float magnitude = (1.0 + MaxComponent(abs(inPosition))) * MitsubaSampling::kRayEpsilon;
		float cosine = MitsubaSampling::Dot(inNormal, inDirection);
		float side = asfloat(asuint(magnitude) ^ (asuint(cosine) & 0x80000000u));
		return mad(side, inNormal, inPosition);
	}

	struct EmitterSample
	{
		float3 mPosition;
		float3 mDirection;
		float mDistance;
		float mPDF;
		float mEmitterWeight;
		bool mFrontFacing;
	};

	float3 SphereNormal(float3 dc, float radius, float2 xi, out float outPDF)
	{
		precise float d2 = MitsubaSampling::Dot(dc, dc);
		precise float threshold = radius * (1.0 - MitsubaSampling::kRayEpsilon);
		if (d2 <= threshold * threshold)
		{
			// Inside a one-sided sphere use uniform area sampling. The
			// direction sample remains defined even if the light is black.
			precise float z = mad(-2.0, xi.y, 1.0);
			precise float r = MitsubaSampling::Sqrt(max(0, mad(-z, z, 1.0)));
			outPDF = 0;
			return float3(CosSin((2.0 * MATH_PI) * xi.x) * r, z);
		}

		precise float inv_distance = MitsubaSampling::RSqrt(d2);
		precise float sin_max = radius * inv_distance;
		precise float sin2_max = sin_max * sin_max;
		precise float cos_max = MitsubaSampling::Sqrt(max(0, 1.0 - sin2_max));
		outPDF = MitsubaSampling::Div(asfloat(0x3e22f983u), 1.0 - cos_max);
		precise float c = mad(cos_max - 1.0, xi.x, 1.0);
		precise float s2 = sin2_max > 0.00068523f ? 1.0 - c * c : sin2_max * xi.x;
		precise float inv_sin = MitsubaSampling::Rcp(sin_max);
		precise float cos_theta = MitsubaSampling::Sqrt(max(0, 1.0 - s2));
		precise float cos_alpha = s2 * inv_sin + cos_theta * MitsubaSampling::Sqrt(max(0, mad(s2, -(inv_sin * inv_sin), 1.0)));
		precise float sin_alpha = MitsubaSampling::Sqrt(max(0, mad(-cos_alpha, cos_alpha, 1.0)));
		precise float3 n = -dc * inv_distance;
		float3x3 frame = MitsubaSampling::CoordinateSystem(n);
		precise float3 local = float3(CosSin((2.0 * MATH_PI) * xi.y) * sin_alpha, cos_alpha);
		return MitsubaSampling::FrameToWorld(frame, local);
	}

	float EmitterPDF(Light inLight, float3 inOrigin, float3 inPosition, float3 inNormal, bool inSampled)
	{
		if (inLight.mType == LightType::Sphere)
		{
			precise float3 dc = inLight.mPosition - inOrigin;
			precise float radius = inLight.mHalfExtends.x;
			precise float distance = MitsubaSampling::Sqrt(MitsubaSampling::Dot(dc, dc));
			precise float sin_max = radius * MitsubaSampling::Rcp(distance);
			precise float pdf;
			if (sin_max < asfloat(0x3f7fffffu))
			{
				precise float cos_max = MitsubaSampling::Sqrt(max(0, 1.0 - sin_max * sin_max));
				pdf = MitsubaSampling::Div(asfloat(0x3e22f983u), 1.0 - cos_max);
			}
			else
			{
				precise float3 d = inPosition - inOrigin;
				precise float dist = MitsubaSampling::Sqrt(MitsubaSampling::Dot(d, d));
				precise float cosine = MitsubaSampling::Dot(d * MitsubaSampling::Rcp(dist), inNormal);
				precise float inv_area = MitsubaSampling::Rcp(4.0 * MATH_PI * radius * radius);
				pdf = cosine < 0 ? MitsubaSampling::Div(inv_area * (dist * dist), -cosine) : 0;
			}
			return pdf * MitsubaSampling::Rcp(mConstants.mLightCount);
		}

		precise float3 delta = inPosition - inOrigin;
		precise float dist2 = MitsubaSampling::Dot(delta, delta);
		precise float distance = MitsubaSampling::Sqrt(dist2);
		precise float3 direction = delta * MitsubaSampling::Rcp(distance);
		precise float cosine = MitsubaSampling::Dot(direction, inNormal);
		if (cosine == 0 || (!inSampled && cosine > 0))
			return 0;

		// sample_direction uses the squared norm. pdf_direction receives
		// the rounded distance in a DirectionSample and squares it again.
		precise float area = 4.0 * inLight.mHalfExtends.x * inLight.mHalfExtends.y;
		precise float jacobian = MitsubaSampling::Div(inSampled ? dist2 : distance * distance, abs(cosine));
		return isfinite(jacobian) ? MitsubaSampling::Rcp(area) * jacobian * MitsubaSampling::Rcp(mConstants.mLightCount) : 0;
	}

	EmitterSample SampleEmitter(Light inLight, float3 inOrigin, float2 inSample)
	{
		EmitterSample sample = (EmitterSample)0;
		float3 normal = inLight.mNormal;
		if (inLight.mType == LightType::Sphere)
		{
			precise float radius = inLight.mHalfExtends.x;
			normal = SphereNormal(inLight.mPosition - inOrigin, radius, inSample, sample.mPDF);
			precise float3 sphere_p = AffinePoint(normal, radius, inLight.mPosition);
			sample.mPosition = sphere_p;
		}
		else
		{
			precise float2 uv = mad(2.0, inSample, -1.0);
			precise float3 s = inLight.mTangent * inLight.mHalfExtends.x;
			precise float3 t = inLight.mBitangent * inLight.mHalfExtends.y;
			// Round each affine coordinate once, as in transform_affine.
			precise float3 p = AffinePoint(s, uv.x, inLight.mPosition);
			precise float3 q = AffinePoint(t, uv.y, p);
			sample.mPosition = q;
		}

		precise float3 delta = sample.mPosition - inOrigin;
		sample.mDistance = MitsubaSampling::Sqrt(MitsubaSampling::Dot(delta, delta));
		if (sample.mDistance > 0)
		{
			sample.mDirection = delta * MitsubaSampling::Rcp(sample.mDistance);
			sample.mFrontFacing = MitsubaSampling::Dot(sample.mDirection, normal) < 0;
			if (inLight.mType == LightType::Sphere)
			{
				if (sample.mPDF == 0)
				{
					precise float radius = inLight.mHalfExtends.x;
					precise float inv_area = MitsubaSampling::Rcp(4.0 * MATH_PI * radius * radius);
					sample.mPDF = MitsubaSampling::Div(inv_area * MitsubaSampling::Dot(delta, delta), abs(MitsubaSampling::Dot(sample.mDirection, normal)));
				}
				sample.mEmitterWeight = MitsubaSampling::Rcp(sample.mPDF);
				sample.mPDF *= MitsubaSampling::Rcp(mConstants.mLightCount);
			}
			else
			{
				sample.mPDF = EmitterPDF(inLight, inOrigin, sample.mPosition, normal, true);
				sample.mEmitterWeight = MitsubaSampling::Rcp(sample.mPDF);
			}
		}
		else
			sample.mPDF = 0;
		return sample;
	}

	float SmithG1(float3 d, float inDotHalf, float alpha)
	{
		if (inDotHalf * d.z <= 0)
			return 0;
		precise float2 scaled = alpha * d.xy;
		precise float xy2 = scaled.x * scaled.x + scaled.y * scaled.y;
		precise float tan2 = MitsubaSampling::Div(xy2, d.z * d.z);
		return xy2 == 0 ? 1 : MitsubaSampling::Div(2.0, 1.0 + MitsubaSampling::Sqrt(1.0 + tan2));
	}

	float Fresnel(float eta, float k, float cosine)
	{
		// Unpolarized conductor Fresnel in the RGB plugin's operation order.
		precise float c2 = cosine * cosine;
		precise float s2 = 1.0 - c2;
		precise float temp = eta * eta - k * k - s2;
		// The nonnegative intermediate must round before the final eta
		// factor. Reusing eta*eta from temp changes the optical response.
		precise float k2_eta = abs(4.0 * k * k * eta);
		precise float sum = MitsubaSampling::Sqrt(max(temp * temp + k2_eta * eta, 0));
		precise float a = MitsubaSampling::Sqrt(max(0.5 * (sum + temp), 0));
		precise float t1 = sum + c2;
		precise float t2 = 2.0 * cosine * a;
		precise float rs = MitsubaSampling::Div(t1 - t2, t1 + t2);
		precise float t3 = sum * c2 + s2 * s2;
		precise float t4 = t2 * s2;
		precise float rp = MitsubaSampling::Div(rs * (t3 - t4), t3 + t4);
		return 0.5 * (rs + rp);
	}

	float3 Conductor(HitContext inHit, float cosine, float scale)
	{
		float3 eta = inHit.Eta();
		float3 k = inHit.K();
		precise float3 F = float3(Fresnel(eta.x, k.x, cosine), Fresnel(eta.y, k.y, cosine), Fresnel(eta.z, k.z, cosine));
		precise float3 value = F * (scale * inHit.SpecularReflectance());
		return value;
	}

	float3 EvaluateBSDF(HitContext inHit, float3 inWi, float3 inWo, out float outPDF)
	{
		outPDF = 0;
		if (inWi.z <= 0 || inWo.z <= 0)
			return 0;

		if (inHit.BSDF() == BSDF::RoughConductor)
		{
			precise float3 h = MitsubaSampling::Normalize(inWi + inWo);
			precise float wi_h = MitsubaSampling::Dot(inWi, h);
			precise float wo_h = MitsubaSampling::Dot(inWo, h);
			if (wo_h <= 0 || wi_h <= 0)
				return 0;

			precise float alpha = max(inHit.RoughnessAlpha(), 1.0e-4);
			precise float x = MitsubaSampling::Div(h.x, alpha);
			precise float y = MitsubaSampling::Div(h.y, alpha);
			precise float norm2 = x * x + y * y + h.z * h.z;
			precise float D = MitsubaSampling::Rcp(MATH_PI * (alpha * alpha) * (norm2 * norm2));
			if (D * h.z <= 1.0e-20)
				return 0;

			precise float G = SmithG1(inWi, wi_h, alpha) * SmithG1(inWo, wo_h, alpha);
			outPDF = MitsubaSampling::Div(D * h.z, 4.0 * wo_h);
			return Conductor(inHit, wi_h, MitsubaSampling::Div(D * G, 4.0 * inWi.z));
		}

		outPDF = inWo.z * asfloat(0x3ea2f983u);
		precise float3 diffuse = (inHit.Albedo() * asfloat(0x3ea2f983u)) * inWo.z;
		return inHit.BSDF() == BSDF::Light ? 0 : diffuse;
	}

	float3 SampleBSDF(HitContext inHit, float3 inWi, float2 inSample, out float3 outWo, out float outPDF)
	{
		outWo = 0;
		outPDF = 0;

		if (inHit.BSDF() == BSDF::RoughConductor)
		{
			// Isotropic GGX NDF sampling, sample_visible=false.
			precise float alpha = max(inHit.RoughnessAlpha(), 1.0e-4);
			precise float alpha2 = alpha * alpha;
			precise float tan2 = MitsubaSampling::Div(alpha2 * inSample.x, 1.0 - inSample.x);
			precise float cos_theta = MitsubaSampling::RSqrt(1.0 + tan2);
			precise float cos2 = cos_theta * cos_theta;
			precise float sin_theta = MitsubaSampling::Sqrt(1.0 - cos2);
			precise float3 h = float3(CosSin((2.0 * MATH_PI) * inSample.y) * sin_theta, cos_theta);
			precise float wi_h = MitsubaSampling::Dot(inWi, h);
			outWo = mad(h, 2.0 * wi_h, -inWi);

			precise float root = 1.0 + MitsubaSampling::Div(tan2, alpha2);
			precise float normal_pdf = MitsubaSampling::Rcp(MATH_PI * alpha * alpha * max(cos2 * cos_theta, 1.0e-20) * (root * root));
			precise float wo_h = MitsubaSampling::Dot(outWo, h);
			outPDF = MitsubaSampling::Div(normal_pdf, 4.0 * wo_h);
			if (inWi.z <= 0 || normal_pdf == 0 || outWo.z <= 0)
				return 0;
			precise float G = SmithG1(inWi, wi_h, alpha) * SmithG1(outWo, wo_h, alpha);
			return Conductor(inHit, wi_h, MitsubaSampling::Div(G * wi_h, inWi.z * cos_theta));
		}

		outWo = CosineHemisphere(inSample);
		outPDF = outWo.z * asfloat(0x3ea2f983u);
		return inHit.BSDF() == BSDF::Light || inWi.z <= 0 || outPDF == 0 ? 0 : inHit.Albedo();
	}

	bool Scatter(HitContext inHit, inout RayDesc ioRay, inout PathContext ioPath, inout float3 ioPreviousPosition, inout MitsubaPCG32 ioSampler, inout float4 ioProbe)
	{
		USING_RESOURCE(StructuredBuffer<Light>, RaytraceLightsSRV);
		uint depth = ioPath.mRecursionDepth;
		float3 position = MitsubaIntersection::Position(inHit);
		float3x3 frame = MitsubaSampling::ShadingFrame(inHit);
		float3 normal = frame[2];
		float3 geometry_normal = MitsubaIntersection::GeometricNormal(inHit);
		float3 wi = MitsubaSampling::FrameToLocal(frame, inHit.ViewWS());
		bool emitter = inHit.BSDF() == BSDF::Light;
		float side = inHit.mInstanceData.mFlags.mMitsubaTwoSided && wi.z < 0 ? -1.0 : 1.0;
		wi.z *= side;

		RecordMitsuba(MitsubaInspect::HitPosition, depth, float4(position, 1), ioProbe);
		RecordMitsuba(MitsubaInspect::Normal, depth, float4(normal, 1), ioProbe);
		RecordMitsuba(MitsubaInspect::Tangent, depth, float4(frame[0], 1), ioProbe);
		RecordMitsuba(MitsubaInspect::Throughput, depth, float4(ioPath.mThroughput, 1), ioProbe);

		float emission_gain = mConstants.mEmissionBoost * kPreExposure;
		if (emitter && MitsubaSampling::Dot(normal, inHit.ViewWS()) > 0)
		{
			float mis_weight = 1;
			if (depth != 0)
			{
				Light light = RaytraceLightsSRV[inHit.LightIndex()];
				float light_pdf = EmitterPDF(light, ioPreviousPosition, position, normal, false);
				mis_weight = PowerWeight(ioPath.mPrevBSDFSamplePDF, light_pdf);
			}
			precise float3 emitted = inHit.Emission() * emission_gain;
			precise float3 result = mConstants.mMitsubaSampling == 1
				? mad(ioPath.mThroughput, emitted * mis_weight, ioPath.mEmission)
				: ioPath.mEmission + ioPath.mThroughput * emitted * mis_weight;
			ioPath.mEmission = result;
		}

		if (depth + 1 >= mConstants.mRecursionDepthCountMax)
			return false;

		float2 light_sample = ioSampler.Next2();
		if (mConstants.mLightCount > 0)
		{
			float light_coordinate = light_sample.x * mConstants.mLightCount;
			uint light_index = min(uint(light_coordinate), mConstants.mLightCount - 1);
			float2 emitter_sample = float2(light_coordinate - float(light_index), light_sample.y);
			Light light = RaytraceLightsSRV[light_index];
			EmitterSample sample = SampleEmitter(light, position, emitter_sample);
			float3 wo = MitsubaSampling::FrameToLocal(frame, sample.mDirection);
			wo.z *= side;
			float bsdf_pdf;
			float3 f_cos = EvaluateBSDF(inHit, wi, wo, bsdf_pdf);
			bool visible = false;
			float mis_weight = sample.mPDF > 0 ? PowerWeight(sample.mPDF, bsdf_pdf) : 0;
			precise float3 direct = 0;
			if (sample.mPDF > 0 && sample.mFrontFacing)
			{
				RayDesc shadow_ray;
				shadow_ray.Origin = Offset(position, geometry_normal, sample.mPosition - position);
				precise float3 to_sample = sample.mPosition - shadow_ray.Origin;
				precise float distance = MitsubaSampling::Sqrt(MitsubaSampling::Dot(to_sample, to_sample));
				shadow_ray.Direction = to_sample * MitsubaSampling::Rcp(distance);
				shadow_ray.TMin = 0;
				shadow_ray.TMax = distance * (1.0 - MitsubaSampling::kShadowEpsilon);
				visible = !MitsubaIntersection::Occluded(shadow_ray);
				if (visible)
				{
					precise float3 em = light.mEmission * emission_gain * sample.mEmitterWeight;
					if (light.mType == LightType::Sphere)
						em *= mConstants.mLightCount;
					// path.cpp fuses accumulation with the throughput.
					// direct.cpp applies the MIS weight to the BSDF first.
					precise float3 first = mConstants.mMitsubaSampling == 1 ? em : mis_weight.xxx;
					precise float3 second = mConstants.mMitsubaSampling == 1 ? mis_weight.xxx : em;
					precise float3 nee = (f_cos * first) * second;
					direct = ioPath.mThroughput * nee;
					precise float3 result = mad(ioPath.mThroughput, nee, ioPath.mEmission);
					ioPath.mEmission = result;
				}
			}
			RecordMitsuba(MitsubaInspect::LightSample, depth, float4(light_sample, light_index, 1), ioProbe);
			RecordMitsuba(MitsubaInspect::LightDirection, depth, float4(sample.mDirection, sample.mDistance), ioProbe);
			RecordMitsuba(MitsubaInspect::LightPdfs, depth, float4(sample.mPDF, bsdf_pdf, mis_weight, visible), ioProbe);
			RecordMitsuba(MitsubaInspect::Direct, depth, float4(direct, visible), ioProbe);
		}

		float lobe_sample;
		float2 bsdf_sample;
		if (mConstants.mMitsubaSampling == 2)
		{
			// Mitsuba 3.8 Windows direct plugin evaluates its 2D argument first.
			bsdf_sample = ioSampler.Next2();
			lobe_sample = ioSampler.Next();
		}
		else
		{
			lobe_sample = ioSampler.Next();
			bsdf_sample = ioSampler.Next2();
		}
		float3 wo;
		float bsdf_pdf;
		float3 weight = SampleBSDF(inHit, wi, bsdf_sample, wo, bsdf_pdf);
		wo.z *= side;
		float3 direction = MitsubaSampling::FrameToWorld(frame, wo);
		precise float3 throughput = ioPath.mThroughput * weight;
		ioPath.mThroughput = throughput;

		RecordMitsuba(MitsubaInspect::BSDFSample, depth, float4(lobe_sample, bsdf_sample, 1), ioProbe);
		RecordMitsuba(MitsubaInspect::BSDFDirection, depth, float4(direction, bsdf_pdf), ioProbe);
		RecordMitsuba(MitsubaInspect::BSDFWeight, depth, float4(weight, 1), ioProbe);

		bool survived = MaxComponent(ioPath.mThroughput) > 0;
		if (mConstants.mMitsubaSampling == 1)
		{
			float draw = ioSampler.Next();
			float probability = min(MaxComponent(ioPath.mThroughput) * Sqr(ioPath.mEtaScale), 0.95f);
			bool apply_roulette = depth + 1 >= mConstants.mRussianRouletteDepth;
			survived = survived && (!apply_roulette || draw < probability);
			if (apply_roulette && survived)
				ioPath.mThroughput *= MitsubaSampling::Rcp(probability);
			RecordMitsuba(MitsubaInspect::RussianRoulette, depth, float4(draw, probability, apply_roulette, survived), ioProbe);
		}
		if (!survived)
			return false;

		ioPreviousPosition = position;
		ioPath.mPrevBSDFSamplePDF = bsdf_pdf;
		ioRay.Origin = Offset(position, geometry_normal, direction);
		ioRay.Direction = direction;
		ioRay.TMin = 0;
		ioRay.TMax = 3.402823466e+38f;
		return true;
	}
}
