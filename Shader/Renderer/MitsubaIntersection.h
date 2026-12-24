#pragma once

namespace MitsubaIntersection
{
	bool Sphere(RayDesc inRay, Light inLight, out float outT)
	{
		// Shift the quadratic to the plane through the sphere center, as Mitsuba does.
		float plane_t = dot(inLight.mPosition - inRay.Origin, inRay.Direction) / length(inRay.Direction);
		float3 origin = mad(inRay.Direction, plane_t, inRay.Origin) - inLight.mPosition;
		float a = dot(inRay.Direction, inRay.Direction);
		float b = 2.0 * dot(origin, inRay.Direction);
		float c = dot(origin, origin) - Sqr(inLight.mHalfExtends.x);
		float discriminant = mad(-4.0 * a, c, b * b);
		outT = 0;
		if (discriminant < 0)
			return false;

		float root = sqrt(discriminant);
		float q = -0.5 * (b + (b < 0 ? -root : root));
		float t0 = plane_t + q / a;
		float t1 = q != 0 ? plane_t + c / q : t0;
		float near_t = min(t0, t1);
		float far_t = max(t0, t1);
		outT = near_t >= inRay.TMin ? near_t : far_t;
		return outT >= inRay.TMin && outT <= inRay.TMax;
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
		RayDesc sphere_ray = inRay;
		sphere_ray.TMax = triangle_hit ? query.CommittedRayT() : inRay.TMax;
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
			float3 normal = normalize(position - light.mPosition);
			outHit.mVertexNormalWS = normal;
			outHit.mVertexNormalOS = float3(dot(light.mTangent, normal), dot(light.mBitangent, normal), dot(light.mNormal, normal));
			return true;
		}
		if (triangle_hit)
		{
			outHit = HitContext::Generate(inRay, query);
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
		float3 p0 = mul(inHit.mInstanceData.mTransform, float4(inHit.mVertexPositions[0], 1)).xyz;
		float3 p1 = mul(inHit.mInstanceData.mTransform, float4(inHit.mVertexPositions[1], 1)).xyz;
		float3 p2 = mul(inHit.mInstanceData.mTransform, float4(inHit.mVertexPositions[2], 1)).xyz;
		return p0 * inHit.mBarycentrics.x + p1 * inHit.mBarycentrics.y + p2 * inHit.mBarycentrics.z;
	}
}
