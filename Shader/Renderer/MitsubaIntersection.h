#pragma once

namespace MitsubaIntersection
{
	// Positive normal inputs, using the host's packed AVX reciprocal estimate.
	float AVXReciprocalEstimate(float inValue)
	{
		USING_RESOURCE(StructuredBuffer<uint>, MitsubaRSqrtTable);
		uint bits = asuint(inValue);
		int exponent = int(bits >> 23) - 127;
		uint index = 2048u + ((bits >> 12) & 2047u);
		return asfloat(MitsubaRSqrtTable[index] - uint(exponent * 0x800000));
	}

	float EmbreeReciprocal(float inValue)
	{
		precise float estimate = AVXReciprocalEstimate(inValue);
		return mad(estimate, mad(-inValue, estimate, 1.0), estimate);
	}

	float3 WorldVertex(float4x4 inTransform, float3 inPosition)
	{
		float3 column_x = float3(inTransform[0][0], inTransform[1][0], inTransform[2][0]);
		float3 column_y = float3(inTransform[0][1], inTransform[1][1], inTransform[2][1]);
		float3 column_z = float3(inTransform[0][2], inTransform[1][2], inTransform[2][2]);
		float3 translation = float3(inTransform[0][3], inTransform[1][3], inTransform[2][3]);
		return mad(column_z, inPosition.z, mad(column_y, inPosition.y, mad(column_x, inPosition.x, translation)));
	}

	float3 EmbreeCross(float3 inA, float3 inB)
	{
		precise float3 product = inA.zxy * inB.yzx;
		return mad(inA.yzx, inB.zxy, -product);
	}

	float3 GeometricNormal(HitContext inHit)
	{
		const uint shape = inHit.mInstanceData.mFlags.mMitsubaShape;
		if (shape != 1 && shape != 2)
			return inHit.mVertexNormalWS;

		const float4x4 transform = inHit.mInstanceData.mTransform;
		float3 p0 = WorldVertex(transform, inHit.mVertexPositions[0]);
		float3 p1 = WorldVertex(transform, inHit.mVertexPositions[1]);
		float3 p2 = WorldVertex(transform, inHit.mVertexPositions[2]);
		return MitsubaSampling::Normalize(EmbreeCross(p1 - p0, p2 - p0));
	}

	float EmbreeDot(float3 inA, float3 inB)
	{
		precise float z = inA.z * inB.z;
		return mad(inA.x, inB.x, mad(inA.y, inB.y, z));
	}

	bool ReplayTriangle(RayDesc inRay, float3 inV0, float3 inV1, float3 inV2, out float3 outUVT)
	{
		// Moeller packet test in Embree 97d0e31d, with its arithmetic order.
		precise float3 e1 = inV0 - inV1;
		precise float3 e2 = inV2 - inV0;
		precise float3 c = inV0 - inRay.Origin;
		precise float3 ng = EmbreeCross(e2, e1);
		precise float3 r = EmbreeCross(c, inRay.Direction);
		precise float den = EmbreeDot(ng, inRay.Direction);
		precise float abs_den = abs(den);
		uint sign = asuint(den) & 0x80000000u;
		precise float u = asfloat(asuint(EmbreeDot(r, e2)) ^ sign);
		precise float v = asfloat(asuint(EmbreeDot(r, e1)) ^ sign);
		precise float t = asfloat(asuint(EmbreeDot(ng, c)) ^ sign);
		outUVT = 0;
		precise float barycentric_sum = u + v;
		if (u < 0 || v < 0 || barycentric_sum > abs_den || den == 0 || t <= abs_den * inRay.TMin || t > abs_den * inRay.TMax)
			return false;
		precise float inverse_den = EmbreeReciprocal(abs_den);
		outUVT = float3(u, v, t) * inverse_den;
		return true;
	}


	float ReplayInverseDirection(float inDirection)
	{
		if (inDirection == 0)
			return 0;
		uint sign = asuint(inDirection) & 0x80000000u;
		return asfloat(asuint(EmbreeReciprocal(abs(inDirection))) | sign);
	}

	bool ReplayBounds(RayDesc inRay, float3 inInverseDirection, float3 inScaledOrigin, float3 inA, float3 inB, float3 inC)
	{
		float3 lower = min(inA, min(inB, inC));
		float3 upper = max(inA, max(inB, inC));
		bool3 parallel = inRay.Direction == 0;
		bool3 outside = (inRay.Origin < lower) | (inRay.Origin > upper);
		if (any(parallel & outside))
			return false;

		precise float3 a = mad(lower, inInverseDirection, -inScaledOrigin);
		precise float3 b = mad(upper, inInverseDirection, -inScaledOrigin);
		float3 near_t = min(a, b);
		float3 far_t = max(a, b);
		near_t = select(parallel, inRay.TMin, near_t);
		far_t = select(parallel, inRay.TMax, far_t);
		return max(inRay.TMin, max(near_t.x, max(near_t.y, near_t.z))) <= min(inRay.TMax, min(far_t.x, min(far_t.y, far_t.z)));
	}

	bool ReplayFace(RayDesc inRay, inout HitContext ioHit)
	{
		uint shape = ioHit.mInstanceData.mFlags.mMitsubaShape;
		if (shape != 1 && shape != 2)
			return true;

		static const float3 kCubeVertices[24] = {
			float3(1, -1, -1), float3(1, -1, 1), float3(-1, -1, 1), float3(-1, -1, -1),
			float3(1, 1, -1), float3(-1, 1, -1), float3(-1, 1, 1), float3(1, 1, 1),
			float3(1, -1, -1), float3(1, 1, -1), float3(1, 1, 1), float3(1, -1, 1),
			float3(1, -1, 1), float3(1, 1, 1), float3(-1, 1, 1), float3(-1, -1, 1),
			float3(-1, -1, 1), float3(-1, 1, 1), float3(-1, 1, -1), float3(-1, -1, -1),
			float3(1, 1, -1), float3(1, -1, -1), float3(-1, -1, -1), float3(-1, 1, -1)
		};
		static const uint kFaceByAxisAndSign[6] = { 4, 2, 0, 1, 5, 3 };
		float3 vertices[4] = {
			float3(-1, -1, 0), float3(1, -1, 0), float3(-1, 1, 0), float3(1, 1, 0)
		};
		float2 uvs[4] = { float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1) };
		uint3 first = uint3(1, 2, 0);
		uint3 second = uint3(1, 3, 2);
		uint nominated_face = 0;
		if (shape == 2)
		{
			float3 a = ioHit.mVertexPositions[0];
			float3 b = ioHit.mVertexPositions[1];
			float3 c = ioHit.mVertexPositions[2];
			uint axis = a.x == b.x && a.x == c.x ? 0 : a.y == b.y && a.y == c.y ? 1 : 2;
			nominated_face = kFaceByAxisAndSign[axis * 2 + uint(a[axis] > 0)];
			uvs[0] = float2(0, 1);
			uvs[1] = float2(1, 1);
			uvs[2] = float2(1, 0);
			uvs[3] = float2(0, 0);
			first = uint3(0, 1, 2);
			second = uint3(3, 0, 2);
		}

		// Replay only the instance found by DXR. Visit its nominated face first, then
		// test other native face packets against the closest saved hit interval.
		float3 inverse_direction = 0;
		if (shape == 2)
			inverse_direction = float3(ReplayInverseDirection(inRay.Direction.x), ReplayInverseDirection(inRay.Direction.y), ReplayInverseDirection(inRay.Direction.z));
		precise float3 scaled_origin = inRay.Origin * inverse_direction;
		RayDesc test_ray = inRay;
		float3 uvt = 0;
		uint3 chosen_vertices = 0;
		uint chosen_face = nominated_face;
		bool hit = false;
		uint face_count = shape == 2 ? 6 : 1;

		[loop]
		for (uint attempt = 0; attempt < face_count; ++attempt)
		{
			uint face = (nominated_face + attempt) % face_count;
			float3 world[4];
			[unroll]
			for (uint i = 0; i < 4; ++i)
			{
				float3 local = shape == 2 ? kCubeVertices[face * 4 + i] : vertices[i];
				world[i] = WorldVertex(ioHit.mInstanceData.mTransform, local);
			}
			float3 uvt_first = 0, uvt_second = 0;
			bool hit_first = (attempt == 0 || ReplayBounds(test_ray, inverse_direction, scaled_origin, world[first.x], world[first.y], world[first.z])) &&
				ReplayTriangle(test_ray, world[first.x], world[first.y], world[first.z], uvt_first);
			bool hit_second = (attempt == 0 || ReplayBounds(test_ray, inverse_direction, scaled_origin, world[second.x], world[second.y], world[second.z])) &&
				ReplayTriangle(test_ray, world[second.x], world[second.y], world[second.z], uvt_second);
			if (!hit_first && !hit_second)
				continue;
			bool use_second = hit_second && (!hit_first || uvt_second.z <= uvt_first.z);
			chosen_vertices = use_second ? second : first;
			uvt = use_second ? uvt_second : uvt_first;
			chosen_face = face;
			test_ray.TMax = uvt.z;
			hit = true;
		}
		if (!hit)
			return false;
		precise float b0 = 1.0 - uvt.x - uvt.y;
		ioHit.mBarycentrics = float3(b0, uvt.x, uvt.y);
		ioHit.mRayWS.mTCurrent = uvt.z;
		[unroll]
		for (uint i = 0; i < 3; ++i)
		{
			uint vertex = chosen_vertices[i];
			ioHit.mVertexPositions[i] = shape == 2 ? kCubeVertices[chosen_face * 4 + vertex] : vertices[vertex];
			ioHit.mVertexUVs[i] = uvs[vertex];
		}
		if (shape == 2 && chosen_face != nominated_face)
		{
			float3 e1 = ioHit.mVertexPositions[1] - ioHit.mVertexPositions[0];
			float3 e2 = ioHit.mVertexPositions[2] - ioHit.mVertexPositions[0];
			ioHit.mVertexNormalOS = EmbreeCross(e1, e2) * 0.25f;
			ioHit.mVertexNormalWS = GeometricNormal(ioHit);
		}
		return true;
	}

	float SphereDot(float3 inA, float3 inB)
	{
		// Embree calls the scalar analytic shape code for sphere intersections.
		precise float result = (inA.x * inB.x + inA.y * inB.y) + inA.z * inB.z;
		return result;
	}

	bool Sphere(RayDesc inRay, Light inLight, out float outT)
	{
		precise float3 offset = inRay.Origin - inLight.mPosition;
		precise float a = SphereDot(inRay.Direction, inRay.Direction);
		precise float plane_t = MitsubaSampling::Div(SphereDot(-offset, inRay.Direction), MitsubaSampling::Sqrt(a));
		precise float3 shifted = inRay.Direction * plane_t + inRay.Origin;
		precise float3 origin = shifted - inLight.mPosition;
		precise float b = 2.0 * SphereDot(origin, inRay.Direction);
		precise float c = SphereDot(origin, origin) - Sqr(inLight.mHalfExtends.x);
		precise float discriminant = b * b - (4.0 * a) * c;
		outT = 0;
		if (discriminant < 0 || a == 0)
			return false;

		float root = MitsubaSampling::Sqrt(discriminant);
		float signed_root = asfloat((asuint(root) & 0x7fffffffu) | (asuint(b) & 0x80000000u));
		precise float q = -0.5 * (b + signed_root);
		float t0 = MitsubaSampling::Div(q, a);
		float t1 = MitsubaSampling::Div(c, q);
		float near_t = min(t0, t1) + plane_t;
		float far_t = max(t0, t1) + plane_t;
		bool near_outside = near_t < inRay.TMin;
		outT = near_outside ? far_t : near_t;
		return near_t <= inRay.TMax && far_t >= inRay.TMin && !(near_outside && far_t > inRay.TMax);
	}

	template<typename T>
	void TraceTriangles(inout T ioQuery, RayDesc inRay)
	{
		USING_RESOURCE(RaytracingAccelerationStructure, RaytraceTLASSRV);
		ioQuery.TraceRayInline(RaytraceTLASSRV, 0, 0xff, inRay);
		while (ioQuery.Proceed())
		{
			if (ioQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
				continue;

			// The XML sphere light has an analytic surface; skip its legacy mesh.
			InstanceData instance = InstanceDataCache::Load(ioQuery.CandidateInstanceID());
			if (instance.mFlags.mMitsubaShape != 3 || instance.mBSDF != BSDF::Light)
				ioQuery.CommitNonOpaqueTriangleHit();
		}
	}

	bool Intersect(RayDesc inRay, out HitContext outHit)
	{
		USING_RESOURCE(StructuredBuffer<Light>, RaytraceLightsSRV);
		RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> query;
		TraceTriangles(query, inRay);
		bool triangle_hit = IsHit(query);
		HitContext face_hit = (HitContext)0;
		if (triangle_hit)
		{
			face_hit = HitContext::Generate(inRay, query);
			triangle_hit = ReplayFace(inRay, face_hit);
		}
		RayDesc sphere_ray = inRay;
		sphere_ray.TMax = triangle_hit ? face_hit.mRayWS.mTCurrent : inRay.TMax;
		uint sphere_index = InvalidInstanceID;
		for (uint index = 0; index < mConstants.mLightCount; index++)
		{
			Light light = RaytraceLightsSRV[index];
			float t;
			if (light.mType == LightType::Sphere && Sphere(sphere_ray, light, t))
			{
				sphere_index = index;
				sphere_ray.TMax = t;
			}
		}

		if (sphere_index != InvalidInstanceID)
		{
			Light light = RaytraceLightsSRV[sphere_index];
			outHit = (HitContext)0;
			outHit.mInstanceID = light.mInstanceID;
			outHit.mInstanceData = InstanceDataCache::Load(light.mInstanceID);
			outHit.mRayWS = Ray::Generate(inRay, sphere_ray.TMax);
			float3 position = mad(inRay.Direction, sphere_ray.TMax, inRay.Origin);
			float3 normal = MitsubaSampling::Normalize(position - light.mPosition);
			// Native sphere to_object uses the affine inverse transpose and LLVM packet RCP.
			precise float radius = light.mHalfExtends.x;
			precise float cofactor = radius * radius;
			precise float determinant = cofactor * radius;
			precise float estimate = AVXReciprocalEstimate(determinant);
			precise float scaled = determinant * estimate;
			precise float determinant_inverse = mad(-scaled, estimate, estimate + estimate);
			precise float inverse_radius = cofactor * determinant_inverse;
			precise float3 inverse_translation = -light.mPosition * inverse_radius;
			outHit.mVertexPositionOS = mad(inverse_radius, position, inverse_translation);
			outHit.mVertexNormalWS = normal;
			outHit.mVertexNormalOS = float3(dot(light.mTangent, normal), dot(light.mBitangent, normal), dot(light.mNormal, normal));
			return true;
		}
		if (triangle_hit)
		{
			outHit = face_hit;
			return true;
		}
		outHit = (HitContext)0;
		return false;
	}

	bool Occluded(RayDesc inRay)
	{
		USING_RESOURCE(StructuredBuffer<Light>, RaytraceLightsSRV);
		RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
		TraceTriangles(query, inRay);
		if (IsHit(query))
			return true;

		for (uint index = 0; index < mConstants.mLightCount; index++)
		{
			Light light = RaytraceLightsSRV[index];
			float t;
			if (light.mType == LightType::Sphere && Sphere(inRay, light, t))
				return true;
		}
		return false;
	}

	float3 Position(HitContext inHit)
	{
		if (inHit.mInstanceData.mFlags.mMitsubaShape == 3)
			return mad(inHit.mRayWS.mDirection, inHit.mRayWS.mTCurrent, inHit.mRayWS.mOrigin);

		// Mitsuba's mesh interactions reconstruct the position from world vertices.
		float3 p0 = WorldVertex(inHit.mInstanceData.mTransform, inHit.mVertexPositions[0]);
		float3 p1 = WorldVertex(inHit.mInstanceData.mTransform, inHit.mVertexPositions[1]);
		float3 p2 = WorldVertex(inHit.mInstanceData.mTransform, inHit.mVertexPositions[2]);
		precise float3 p2_weighted = p2 * inHit.mBarycentrics.z;
		return mad(p0, inHit.mBarycentrics.x, mad(p1, inHit.mBarycentrics.y, p2_weighted));
	}
}
