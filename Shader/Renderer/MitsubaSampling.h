#pragma once

// Mitsuba's independent sampler uses Dr.Jit PCG32 and TEA4 to seed each JIT lane.
struct MitsubaPCG32
{
	static MitsubaPCG32 Generate(uint inSeed, uint inLane)
	{
		uint v0 = inSeed;
		uint v1 = inLane;
		uint sum = 0;
		[unroll]
		for (uint round = 0; round < 4; ++round)
		{
			sum += 0x9e3779b9u;
			v0 += ((v1 << 4) + 0xa341316cu) ^ (v1 + sum) ^ ((v1 >> 5) + 0xc8013ea4u);
			v1 += ((v0 << 4) + 0xad90777du) ^ (v0 + sum) ^ ((v0 >> 5) + 0x7e95761eu);
		}

		MitsubaPCG32 sampler;
		sampler.mIncrement						= (uint64_t(v1) << 1) | 1u;
		sampler.mState							= (sampler.mIncrement + uint64_t(v0)) * kMultiplier + sampler.mIncrement;
		return sampler;
	}

	uint NextUInt()
	{
		uint64_t previous						= mState;
		mState									= previous * kMultiplier + mIncrement;
		uint xorshifted							= uint(((previous >> 18) ^ previous) >> 27);
		uint rotation							= uint(previous >> 59);
		return (xorshifted >> rotation) | (xorshifted << ((0u - rotation) & 31u));
	}

	float Next()
	{
		return asfloat((NextUInt() >> 9) | 0x3f800000u) - 1.0;
	}

	float2 Next2()
	{
		float x									= Next();
		float y									= Next();
		return float2(x, y);
	}

	static const uint64_t kMultiplier			= 6364136223846793005ull;
	uint64_t mState;
	uint64_t mIncrement;
};

namespace MitsubaSampling
{
	// Dr.Jit's single-precision epsilon is 2^-24.
	static const float kRayEpsilon				= 1500.0 / 16777216.0;
	static const float kShadowEpsilon			= 10.0 * kRayEpsilon;

	float3x3 CoordinateSystem(float3 inNormal)
	{
		float sign								= asfloat(asuint(1.0f) | (asuint(inNormal.z) & 0x80000000u));
		float a									= -1.0 / (sign + inNormal.z);
		float b									= inNormal.x * inNormal.y * a;
		float3 tangent							= float3(1.0 + sign * inNormal.x * inNormal.x * a, sign * b, -sign * inNormal.x);
		float3 bitangent						= float3(b, sign + inNormal.y * inNormal.y * a, -inNormal.y);
		return float3x3(tangent, bitangent, inNormal);
	}

	float3 FrameToWorld(float3x3 inFrame, float3 inDirection)
	{
		return mul(inDirection, inFrame);
	}

	float3 FrameToLocal(float3x3 inFrame, float3 inDirection)
	{
		return mul(inFrame, inDirection);
	}

	float3x3 ShadingFrame(HitContext inHit)
	{
		float3 normal							= inHit.mVertexNormalWS;
		float3 tangent_os						= 0;
		switch (inHit.mInstanceData.mFlags.mMitsubaShape)
		{
		case 1: tangent_os						= float3(1, 0, 0); break;
		case 2:
			// Mitsuba's cube has a separate [0,1]^2 UV chart on each face.
			if (inHit.mVertexNormalOS.y < -0.5) tangent_os = float3(0, 0, 1);
			else if (inHit.mVertexNormalOS.y > 0.5) tangent_os = float3(-1, 0, 0);
			else if (inHit.mVertexNormalOS.z < -0.5) tangent_os = float3(0, -1, 0);
			else tangent_os = float3(0, 1, 0);
			break;
		case 3: tangent_os						= float3(-inHit.mVertexNormalOS.y, inHit.mVertexNormalOS.x, 0); break;
		default:
			if (inHit.mInstanceData.mFlags.mUV)
			{
				float2 uv1						= inHit.mVertexUVs[1] - inHit.mVertexUVs[0];
				float2 uv2						= inHit.mVertexUVs[2] - inHit.mVertexUVs[0];
				float determinant				= uv1.x * uv2.y - uv1.y * uv2.x;
				if (determinant != 0)
					tangent_os					= ((inHit.mVertexPositions[1] - inHit.mVertexPositions[0]) * uv2.y -
													(inHit.mVertexPositions[2] - inHit.mVertexPositions[0]) * uv1.y) / determinant;
			}
			break;
		}

		float3 tangent							= mul((float3x3)inHit.mInstanceData.mTransform, tangent_os);
		if (all(tangent == 0))
			return CoordinateSystem(normal);
		tangent									= normalize(tangent - normal * dot(normal, tangent));
		return float3x3(tangent, cross(normal, tangent), normal);
	}

	float3 CosineHemisphere(float2 inSample)
	{
		float2 p								= 2.0 * inSample - 1.0;
		if (all(p == 0))
			return float3(0, 0, 1);
		bool swap_axes							= abs(p.x) < abs(p.y);
		float r									= swap_axes ? p.y : p.x;
		float phi								= (MATH_PI / 4.0) * (swap_axes ? p.x : p.y) / r;
		if (swap_axes)
			phi									= (MATH_PI / 2.0) - phi;
		float2 disk								= r * float2(cos(phi), sin(phi));
		return float3(disk, SafeSqrt(1.0 - dot(disk, disk)));
	}

	float3 OffsetPosition(float3 inPosition, float3 inNormal, float3 inDirection)
	{
		float magnitude							= (1.0 + MaxComponent(abs(inPosition))) * kRayEpsilon;
		float side								= dot(inNormal, inDirection) < 0.0 ? -1.0 : 1.0;
		return mad(magnitude * side, inNormal, inPosition);
	}
}
