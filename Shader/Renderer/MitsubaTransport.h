#pragma once

#include "Renderer/MitsubaSampling.h"
#include "Renderer/MitsubaIntersection.h"
#include "Validation/MitsubaInspect.h"

namespace MitsubaTransport
{
	struct EmitterSample
	{
		float3 mPosition;
		float3 mDirection;
		float mDistance;
		float mPDF;
		bool mFrontFacing;
	};

	float EmitterPDF(Light inLight, float3 inOrigin, float3 inPosition, float3 inNormal)
	{
		if (inLight.mType == LightType::Sphere)
		{
			float3 dc = inLight.mPosition - inOrigin;
			float sin_max = inLight.mHalfExtends.x * rsqrt(dot(dc, dc));
			float cos_max = SafeSqrt(1.0 - sin_max * sin_max);
			return 1.0 / (2.0 * MATH_PI * (1.0 - cos_max) * mConstants.mLightCount);
		}

		float3 delta = inPosition - inOrigin;
		float distance_squared = dot(delta, delta);
		float cosine = abs(dot(delta, inNormal)) * rsqrt(distance_squared);
		float area = 4.0 * inLight.mHalfExtends.x * inLight.mHalfExtends.y;
		return cosine > 0 ? distance_squared / (area * cosine * mConstants.mLightCount) : 0;
	}

	EmitterSample SampleEmitter(Light inLight, float3 inOrigin, float2 inSample)
	{
		EmitterSample sample = (EmitterSample)0;
		float3 normal = inLight.mNormal;
		if (inLight.mType == LightType::Sphere)
		{
			float3 dc = inLight.mPosition - inOrigin;
			float inverse_distance = rsqrt(dot(dc, dc));
			float radius = inLight.mHalfExtends.x;
			float sin_max = radius * inverse_distance;
			if (sin_max >= 1)
				return sample; // One-sided emitter is black inside.

			float sin_max_squared = sin_max * sin_max;
			float cos_max = SafeSqrt(1.0 - sin_max_squared);
			float cos_initial = mad(cos_max - 1.0, inSample.x, 1.0);
			float sin_theta_squared = sin_max_squared > 0.00068523f ? 1.0 - cos_initial * cos_initial : sin_max_squared * inSample.x;
			float cos_theta = SafeSqrt(1.0 - sin_theta_squared);
			float inverse_sin_max = 1.0 / sin_max;
			float cos_alpha = sin_theta_squared * inverse_sin_max +
				cos_theta * SafeSqrt(1.0 - sin_theta_squared * inverse_sin_max * inverse_sin_max);
			float sin_alpha = SafeSqrt(1.0 - cos_alpha * cos_alpha);
			float phi = (2.0 * MATH_PI) * inSample.y;
			float3x3 frame = MitsubaSampling::CoordinateSystem(-dc * inverse_distance);
			normal = MitsubaSampling::FrameToWorld(frame, float3(cos(phi) * sin_alpha, sin(phi) * sin_alpha, cos_alpha));
			sample.mPosition = mad(normal, radius, inLight.mPosition);
		}
		else
		{
			float2 uv = 2.0 * inSample - 1.0;
			sample.mPosition = inLight.mPosition +
				inLight.mTangent * (uv.x * inLight.mHalfExtends.x) +
				inLight.mBitangent * (uv.y * inLight.mHalfExtends.y);
		}

		float3 delta = sample.mPosition - inOrigin;
		sample.mDistance = length(delta);
		if (sample.mDistance > 0)
		{
			sample.mDirection = delta / sample.mDistance;
			sample.mFrontFacing = dot(sample.mDirection, normal) < 0;
			sample.mPDF = EmitterPDF(inLight, inOrigin, sample.mPosition, normal);
		}
		return sample;
	}

	float SmithG1(float3 inDirection, float3 inHalf, float inAlpha)
	{
		if (dot(inDirection, inHalf) * inDirection.z <= 0)
			return 0;
		float2 scaled = inAlpha * inDirection.xy;
		float tan_alpha_squared = dot(scaled, scaled) / (inDirection.z * inDirection.z);
		return 2.0 / (1.0 + sqrt(1.0 + tan_alpha_squared));
	}

	float3 EvaluateBSDF(HitContext inHit, float3 inWi, float3 inWo, out float outPDF)
	{
		outPDF = 0;
		if (inWi.z <= 0 || inWo.z <= 0)
			return 0;

		if (inHit.BSDF() == BSDF::RoughConductor)
		{
			float3 half_vector = normalize(inWi + inWo);
			float wo_dot_half = dot(inWo, half_vector);
			float wi_dot_half = dot(inWi, half_vector);
			if (wo_dot_half <= 0 || wi_dot_half <= 0 || half_vector.z <= 0)
				return 0;

			float alpha = max(inHit.RoughnessAlpha(), 1.0e-4);
			float3 scaled = float3(half_vector.xy / alpha, half_vector.z);
			float norm_squared = dot(scaled, scaled);
			float D = 1.0 / (MATH_PI * alpha * alpha * norm_squared * norm_squared);
			if (D * half_vector.z <= 1.0e-20)
				return 0;

			float G = SmithG1(inWi, half_vector, alpha) * SmithG1(inWo, half_vector, alpha);
			float3 F = F_Conductor_Mitsuba(inHit.Eta(), inHit.K(), wi_dot_half) * inHit.SpecularReflectance();
			outPDF = D * half_vector.z / (4.0 * wo_dot_half);
			return F * (D * G / (4.0 * inWi.z));
		}

		outPDF = inWo.z / MATH_PI;
		return inHit.BSDF() == BSDF::Light ? 0 : inHit.Albedo() * outPDF;
	}

	float3 SampleBSDF(HitContext inHit, float3 inWi, float2 inSample, out float3 outWo, out float outPDF)
	{
		outWo = 0;
		outPDF = 0;
		if (inWi.z <= 0)
			return 0;

		if (inHit.BSDF() == BSDF::RoughConductor)
		{
			float alpha = max(inHit.RoughnessAlpha(), 1.0e-4);
			float tan_squared = alpha * alpha * inSample.x / (1.0 - inSample.x);
			float cos_theta = rsqrt(1.0 + tan_squared);
			float sin_theta = SafeSqrt(1.0 - cos_theta * cos_theta);
			float phi = (2.0 * MATH_PI) * inSample.y;
			float3 half_vector = float3(cos(phi) * sin_theta, sin(phi) * sin_theta, cos_theta);
			outWo = reflect(-inWi, half_vector);

			float wi_dot_half = dot(inWi, half_vector);
			float root = 1.0 + tan_squared / (alpha * alpha);
			float normal_pdf = 1.0 / (MATH_PI * alpha * alpha * max(cos_theta * cos_theta * cos_theta, 1.0e-20) * root * root);
			float wo_dot_half = dot(outWo, half_vector);
			outPDF = wo_dot_half != 0 ? normal_pdf / (4.0 * wo_dot_half) : 0;
			if (wi_dot_half <= 0 || outWo.z <= 0)
				return 0;
			float G = SmithG1(inWi, half_vector, alpha) * SmithG1(outWo, half_vector, alpha);
			float3 F = F_Conductor_Mitsuba(inHit.Eta(), inHit.K(), wi_dot_half) * inHit.SpecularReflectance();
			return F * (G * wi_dot_half / (inWi.z * cos_theta));
		}

		outWo = MitsubaSampling::CosineHemisphere(inSample);
		outPDF = outWo.z / MATH_PI;
		return inHit.BSDF() == BSDF::Light ? 0 : inHit.Albedo();
	}

	bool Scatter(HitContext inHit, inout RayDesc ioRay, inout PathContext ioPath, inout float3 ioPreviousPosition, inout MitsubaPCG32 ioSampler, inout float4 ioProbe)
	{
		USING_RESOURCE(StructuredBuffer<Light>, RaytraceLightsSRV);
		uint depth = ioPath.mRecursionDepth;
		float3 position = MitsubaIntersection::Position(inHit);
		float3x3 frame = MitsubaSampling::ShadingFrame(inHit);
		float3 normal = frame[2];
		float3 wi = MitsubaSampling::FrameToLocal(frame, inHit.ViewWS());
		bool emitter = inHit.BSDF() == BSDF::Light;
		float side = inHit.mInstanceData.mFlags.mMitsubaTwoSided && wi.z < 0 ? -1.0 : 1.0;
		wi.z *= side;

		RecordMitsuba(MitsubaInspect::HitPosition, depth, float4(position, 1), ioProbe);
		RecordMitsuba(MitsubaInspect::Normal, depth, float4(normal, 1), ioProbe);
		RecordMitsuba(MitsubaInspect::Tangent, depth, float4(frame[0], 1), ioProbe);
		RecordMitsuba(MitsubaInspect::Throughput, depth, float4(ioPath.mThroughput, 1), ioProbe);

		float emission_gain = mConstants.mEmissionBoost * kPreExposure;
		if (emitter && dot(normal, inHit.ViewWS()) > 0)
		{
			float mis_weight = 1;
			if (depth != 0)
			{
				Light light = RaytraceLightsSRV[inHit.LightIndex()];
				float light_pdf = EmitterPDF(light, ioPreviousPosition, position, normal);
				mis_weight = MIS::PowerHeuristic(1, ioPath.mPrevBSDFSamplePDF, 1, light_pdf);
			}
			ioPath.mEmission += ioPath.mThroughput * (inHit.Emission() * emission_gain) * mis_weight;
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
			float mis_weight = sample.mPDF > 0 ? MIS::PowerHeuristic(1, sample.mPDF, 1, bsdf_pdf) : 0;
			float3 direct = 0;
			if (sample.mPDF > 0 && sample.mFrontFacing)
			{
				RayDesc shadow_ray;
				shadow_ray.Origin = MitsubaSampling::OffsetPosition(position, normal, sample.mPosition - position);
				float3 to_sample = sample.mPosition - shadow_ray.Origin;
				float distance = length(to_sample);
				shadow_ray.Direction = to_sample / distance;
				shadow_ray.TMin = 0;
				shadow_ray.TMax = distance * (1.0 - MitsubaSampling::kShadowEpsilon);
				visible = !MitsubaIntersection::Occluded(shadow_ray);
				if (visible)
					direct = ioPath.mThroughput * ((light.mEmission * emission_gain / sample.mPDF) * f_cos) * mis_weight;
			}
			ioPath.mEmission += direct;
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
		ioPath.mThroughput *= weight;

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
				ioPath.mThroughput /= probability;
			RecordMitsuba(MitsubaInspect::RussianRoulette, depth, float4(draw, probability, apply_roulette, survived), ioProbe);
		}
		if (!survived)
			return false;

		ioPreviousPosition = position;
		ioPath.mPrevBSDFSamplePDF = bsdf_pdf;
		ioRay.Origin = MitsubaSampling::OffsetPosition(position, normal, direction);
		ioRay.Direction = direction;
		ioRay.TMin = 0;
		ioRay.TMax = 3.402823466e+38f;
		return true;
	}
}
