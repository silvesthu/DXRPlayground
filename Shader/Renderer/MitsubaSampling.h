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

namespace MitsubaIntersection
{
	float3 WorldVertex(float4x4 inTransform, float3 inPosition);
}

namespace MitsubaSampling
{
	// Dr.Jit's single-precision epsilon is 2^-24.
	static const float kRayEpsilon				= 1500.0 / 16777216.0;
	static const float kShadowEpsilon			= 10.0 * kRayEpsilon;

	// Dr.Jit's LLVM backend refines the host AVX reciprocal-square-root estimate.
	float RSqrt(float inValue)
	{
		USING_RESOURCE(StructuredBuffer<uint>, MitsubaRSqrtTable);
		uint bits						= asuint(inValue);
		int exponent					= int(bits >> 23) - 127;
		if (bits >= 0x7f800000u || bits < 0x00800000u)
			return rsqrt(inValue);

		uint index						= (uint(exponent & 1) << 10) | ((bits >> 13) & 1023u);
		precise float estimate			= asfloat(MitsubaRSqrtTable[index] - uint((exponent >> 1) * 0x800000));
		precise float product			= inValue * estimate;
		return (0.5f * estimate) * mad(-product, estimate, 3.0f);
	}

	float Rcp(float inValue)
	{
		float estimate					= rcp(inValue);
		if (!isfinite(estimate) || estimate == 0.0f)
			return estimate;
		return mad(estimate, mad(-estimate, inValue, 1.0f), estimate);
	}

	float Div(float inNumerator, float inDenominator)
	{
		precise float inverse			= Rcp(inDenominator);
		precise float quotient			= inNumerator * inverse;
		if (!isfinite(quotient) || quotient == 0.0f)
			return inNumerator / inDenominator;
		return mad(inverse, mad(-quotient, inDenominator, inNumerator), quotient);
	}

	float Sqrt(float inValue)
	{
		uint bits						= asuint(inValue);
		if (bits >= 0x7f800000u || bits < 0x00800000u)
			return sqrt(inValue);

		// Work in [1, 4) so the Newton residual remains normal at every scale.
		int exponent					= int(bits >> 23) - 127;
		float normal					= asfloat((bits & 0x7fffffu) | (uint(127 + (exponent & 1)) << 23));
		precise float estimate			= sqrt(normal);
		float corrected					= mad(0.5f * rcp(estimate), mad(-estimate, estimate, normal), estimate);
		return corrected * asfloat(uint(127 + (exponent >> 1)) << 23);
	}

	float Dot(float3 inA, float3 inB)
	{
		return mad(inA.z, inB.z, mad(inA.y, inB.y, inA.x * inB.x));
	}

	float3 Cross(float3 inA, float3 inB)
	{
		return mad(inA.yzx, inB.zxy, -(inA.zxy * inB.yzx));
	}

	float3 Normalize(float3 inValue)
	{
		return inValue * RSqrt(Dot(inValue, inValue));
	}


	float3x3 CoordinateSystem(float3 inNormal)
	{
		float sign						= asfloat(asuint(1.0f) | (asuint(inNormal.z) & 0x80000000u));
		precise float a					= -Rcp(sign + inNormal.z);
		// Preserve the rounded x*y and x*x products used by Dr.Jit.
		precise float xy				= inNormal.x * inNormal.y;
		precise float xx				= max(inNormal.x * inNormal.x, 0.0f);
		precise float b					= asfloat(asuint(abs(xy) * a) ^ (asuint(xy) & 0x80000000u));
		precise float tangent_x			= 1.0f + sign * (xx * a);
		float3 tangent					= float3(tangent_x, sign * b, -sign * inNormal.x);
		float3 bitangent				= float3(b, mad(inNormal.y, inNormal.y * a, sign), -inNormal.y);
		return float3x3(tangent, bitangent, inNormal);
	}

	float3 FrameToWorld(float3x3 inFrame, float3 inDirection)
	{
		return mad(inDirection.z, inFrame[2], mad(inDirection.y, inFrame[1], inDirection.x * inFrame[0]));
	}

	float3 FrameToLocal(float3x3 inFrame, float3 inDirection)
	{
		return float3(Dot(inFrame[0], inDirection), Dot(inFrame[1], inDirection), Dot(inFrame[2], inDirection));
	}

	float3x3 ShadingFrame(HitContext inHit)
	{
		float3 normal					= inHit.mVertexNormalWS;
		uint shape						= inHit.mInstanceData.mFlags.mMitsubaShape;
		if (shape == 1 || shape == 2)
		{
			USING_RESOURCE(StructuredBuffer<float3>, MitsubaVertexNormalsSRV);
			uint face					= 5; // Rectangle +Z.
			if (shape == 2)
			{
				float3 normal_os		= inHit.mVertexNormalOS;
				uint axis				= abs(normal_os.x) > 0.5f ? 0 : (abs(normal_os.y) > 0.5f ? 1 : 2);
				face					= axis * 2 + uint(normal_os[axis] > 0);
			}
			precise float3 vertex		= MitsubaVertexNormalsSRV[inHit.mInstanceID * 6 + face];
			precise float3 b			= inHit.mBarycentrics;
			normal						= Normalize(mad(vertex, b.z, mad(vertex, b.y, vertex * b.x)));
		}
		float3 dp_du					= CoordinateSystem(normal)[0];
		if (shape == 3)
		{
			float3 local				= inHit.mVertexPositionOS;
			float3 tangent_os			= float3(-local.y, local.x, 0);
			float3x3 to_world			= (float3x3)inHit.mInstanceData.mTransform;
			precise float3 tangent_ws	= float3(Dot(to_world[0], tangent_os), Dot(to_world[1], tangent_os), Dot(to_world[2], tangent_os));
			dp_du						= tangent_ws * (2.0f * MATH_PI);
		}
		else if (shape == 1 || shape == 2 || inHit.mInstanceData.mFlags.mUV)
		{
			float4x4 transform			= inHit.mInstanceData.mTransform;
			float3 p0					= MitsubaIntersection::WorldVertex(transform, inHit.mVertexPositions[0]);
			float3 p1					= MitsubaIntersection::WorldVertex(transform, inHit.mVertexPositions[1]);
			float3 p2					= MitsubaIntersection::WorldVertex(transform, inHit.mVertexPositions[2]);
			precise float3 dp0			= p1 - p0;
			precise float3 dp1			= p2 - p0;
			precise float2 duv0			= inHit.mVertexUVs[1] - inHit.mVertexUVs[0];
			precise float2 duv1			= inHit.mVertexUVs[2] - inHit.mVertexUVs[0];
			precise float det			= mad(duv0.x, duv1.y, -(duv0.y * duv1.x));
			if (det != 0)
				dp_du					= mad(duv1.y, dp0, -(duv0.y * dp1)) * Rcp(det);
		}
		float3 tangent					= all(dp_du == 0) ? CoordinateSystem(normal)[0] : Normalize(mad(normal, -Dot(normal, dp_du), dp_du));
		return float3x3(tangent, Cross(normal, tangent), normal);
	}
}
