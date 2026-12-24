#pragma once

static const uint kCornellFilmHeight			= CORNELL_FILM_HEIGHT;
static const uint kCornellLayers[CORNELL_LAYER_COUNT] = { CORNELL_LAYERS };

static const float2 kCornellCameraSample		= float2(CORNELL_CAMERA_X, CORNELL_CAMERA_Y);
static const float2 kCornellEmitterSample		= float2(CORNELL_EMITTER_U, CORNELL_EMITTER_V);

float4 CornellSample(RayDesc inRay, RayQuery<RAY_FLAG_FORCE_OPAQUE> inQuery, inout PathContext ioPathContext, uint inLayer)
{
	if (inLayer == 0)
		return float4(inRay.Direction, 1);
	if (!IsHit(inQuery))
		return 0;

	HitContext hit_context						= HitContext::Generate(inRay, inQuery);
	bool emitter								= hit_context.BSDF() == BSDF::Light;
	if (inLayer == 1)
		return float4(hit_context.PositionWS(), 1);
	if (inLayer == 10)
		return float4(hit_context.NormalWS(), 1);

	float emission_gain							= mConstants.mEmissionBoost * kPreExposure;
	float3 emission								= dot(hit_context.mVertexNormalWS, hit_context.ViewWS()) >= 0 ? hit_context.Emission() * emission_gain : 0;
	if (inLayer == 2)
		return float4(emission, 1);
	if (emitter)
	{
		if (inLayer == 4)
			return float4(emission, 1);
		if (inLayer == 9)
			return float4(1, 1, 0, 1);
		return 0;
	}

	LightContext light_context					= LightEvaluation::GenerateContext(LightEvaluation::ContextType::UV, ContextConstant::sDirectionUnused, kCornellEmitterSample, 0, hit_context.PositionWS());
	Light light									= light_context.GetLight();
	BSDFContext bsdf_context					= BSDFEvaluation::GenerateContext(BSDFContext::Mode::Light, light_context.mL, hit_context, ioPathContext);
	BSDFResult bsdf_result						= BSDFEvaluation::Evaluate(bsdf_context, hit_context, ioPathContext);
	float light_pdf								= light_context.SamplePDF();
	float area_pdf								= 1.0 / (4.0 * light.mHalfExtends.x * light.mHalfExtends.y);
	float3 estimated							= light_pdf > 0 ? light.mEmission * emission_gain * bsdf_result.mBSDF * abs(bsdf_context.mNdotL) / light_pdf : 0;

	RayDesc shadow_ray;
	shadow_ray.Origin							= hit_context.PositionWS();
	shadow_ray.Direction						= light_context.mL;
	shadow_ray.TMin								= 1.0e-4;
	shadow_ray.TMax								= 10000.0;
	RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> shadow_query;
	TraceShadowRay(shadow_query, shadow_ray);
	bool visible								= IsHit(shadow_query) && shadow_query.CommittedInstanceID() == light.mInstanceID;
	float3 direct								= visible ? estimated : 0;

	switch (inLayer)
	{
	case 3: return float4(direct, 1);
	case 4: return float4(emission + direct, 1);
	case 5: return float4(estimated, 1);
	case 6: return float4(estimated - direct, 1);
	case 7: return float4(light_context.mL, 1);
	case 8: return float4(light_pdf, bsdf_result.mBSDFSamplePDF, area_pdf, bsdf_context.mNdotL);
	case 9: return float4(1, 0, visible && light_pdf > 0, 1);
	}

	RayQuery<RAY_FLAG_FORCE_OPAQUE> closest_query;
	TraceShadowRay(closest_query, shadow_ray);
	bool closest_visible						= IsHit(closest_query) && closest_query.CommittedInstanceID() == light.mInstanceID;

	float distance_to_sample					= dot(light.mPosition - shadow_ray.Origin, light.mNormal) / dot(shadow_ray.Direction, light.mNormal);
	float t_max									= distance_to_sample - max(1.0e-4, distance_to_sample * 1.0e-5);
	bool segment_visible						= false;
	if (t_max > shadow_ray.TMin)
	{
		shadow_ray.TMax							= t_max;
		RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> segment_query;
		TraceShadowRay(segment_query, shadow_ray);
		segment_visible							= !IsHit(segment_query);
	}
	return float4(visible, closest_visible, segment_visible, IsHit(shadow_query) ? shadow_query.CommittedRayT() : -1.0);
}
