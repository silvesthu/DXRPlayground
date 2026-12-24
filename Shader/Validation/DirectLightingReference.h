#pragma once

float3 EstimateDirectLightingReference(HitContext inHitContext, PathContext inPathContext, inout uint ioRandomState, uint inSampleCount)
{
	float3 estimate = 0.0;
	for (uint sample_index = 0; sample_index < inSampleCount; sample_index++)
	{
		LightContext light_context = LightEvaluation::UniformSelect(inHitContext.PositionWS(), ioRandomState);
		float source_pdf = light_context.SamplePDF();
		if (source_pdf <= 0.0f)
			continue;

		BSDFContext bsdf_context = BSDFEvaluation::GenerateContext(BSDFContext::Mode::Light, light_context.mL, inHitContext, inPathContext);
		BSDFResult bsdf_result = BSDFEvaluation::Evaluate(bsdf_context, inHitContext, inPathContext);
		if (bsdf_result.mMediumInstanceID != InvalidInstanceID)
			continue;

		RayDesc shadow_ray;
		shadow_ray.Origin = inHitContext.PositionWS();
		shadow_ray.Direction = light_context.mL;
		shadow_ray.TMin = 1E-4;
		shadow_ray.TMax = 10000;

		RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> shadow_query;
		TraceShadowRay(shadow_query, shadow_ray);
		if (!IsHit(shadow_query) || shadow_query.CommittedInstanceID() != light_context.GetLight().mInstanceID)
			continue;

		float3 emission = light_context.GetLight().mEmission * (mConstants.mEmissionBoost * kPreExposure);
		estimate += emission * bsdf_result.mBSDF * abs(bsdf_context.mNdotL) / source_pdf;
	}
	return estimate / float(inSampleCount);
}

void AccumulateDirectLightingReference(HitContext inHitContext, PixelContext inPixelContext, inout PathContext ioPathContext)
{
	if (inPixelContext.mReservoirUse &&
		ioPathContext.mRecursionDepth == 0 &&
		ioPathContext.mRecursionDepth < mConstants.mRecursionDepthCountMax &&
		ioPathContext.mMediumInstanceID == InvalidInstanceID &&
		!inHitContext.DiracDeltaDistribution())
	{
		float3 direct_emission					= EstimateDirectLightingReference(inHitContext, ioPathContext, ioPathContext.mRandomState, mConstants.mReSTIR.mDirectReferenceSampleCount);
		ioPathContext.mEmission					+= ioPathContext.mThroughput * direct_emission;
	}
}
