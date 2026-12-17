#pragma once

#include "Renderer/Context.h"
#include "Features/Volume/NanoVDB.h"

struct MediumContext
{
	void SampleNanoVDB(inout PathContext ioPathContext)
	{
		if (!mNanoVDBContext.mValid)
			return;

		float density							= mNanoVDBContext.Sample(PositionOS());
		mSigmaT									*= density * mConstants.mDensityBoost;
		mSigmaT									= min(mSigmaT, mMajorantSigmaT); // using SigmaT in xml as majorant, clamp with it as max is ignored

		// Inspect::Update(InspectMode::Manual, ioPathContext, normalized_coords);
		// Inspect::Update(InspectMode::Manual, ioPathContext, ijk);
		// Inspect::Update(InspectMode::Manual, ioPathContext, density);
		// Inspect::Update(InspectMode::Manual, ioPathContext, mMajorantSigmaT);
		// Inspect::Update(InspectMode::Manual, ioPathContext, mInstanceData.mMediumSigmaT);
	}

	template<RAY_FLAG RayFlags>
	static MediumContext Generate(RayDesc inRayDesc, RayQuery<RayFlags> inRayQuery)
	{
		MediumContext medium_context;
		medium_context.mInstanceData			= InstanceDataCache::Load(inRayQuery.CommittedInstanceID());
		medium_context.mInstanceID				= inRayQuery.CommittedInstanceID();

		medium_context.mRayWS.mOrigin			= inRayDesc.Origin;
		medium_context.mRayWS.mDirection		= inRayDesc.Direction;
		medium_context.mRayWS.mTCurrent			= inRayQuery.CommittedRayT();

		medium_context.mRayOS.mOrigin			= inRayQuery.CommittedObjectRayOrigin();
		medium_context.mRayOS.mDirection		= inRayQuery.CommittedObjectRayDirection();
		medium_context.mRayOS.mTCurrent			= inRayQuery.CommittedRayT();

		medium_context.mMajorantSigmaT			= medium_context.mInstanceData.mMediumSigmaT;
		if (medium_context.mInstanceData.mMediumNanoVBD.mBufferIndex != (uint)ViewDescriptorIndex::Invalid)
			medium_context.mMajorantSigmaT		*= mConstants.mDensityBoost;
		medium_context.mSigmaT					= 0;

		medium_context.mNanoVDBContext.Initialize(medium_context.mInstanceData.mMediumNanoVBD);

		return medium_context;
	}

	void			ScatterAt(float inT, inout PathContext ioPathContext)
	{
		mSigmaT									= mInstanceData.mMediumSigmaT;

		mRayWS.mTCurrent						= inT;
		mRayOS.mTCurrent						= inT;

		SampleNanoVDB(ioPathContext);
	}

	float3			PositionWS()				{ return mRayWS.Target(); }
	float3			DirectionWS()				{ return mRayWS.mDirection; }
	float3			ViewWS()					{ return -mRayWS.mDirection; }

	float3			PositionOS()				{ return mRayOS.Target(); }
	float3			DirectionOS()				{ return mRayOS.mDirection; }
	float3			ViewOS()					{ return -mRayOS.mDirection; }

	float3			Albedo()					{ return mInstanceData.mMediumAlbedo; }
	float3			SigmaT()					{ return mSigmaT; }
	float			Phase()						{ return mInstanceData.mMediumPhase; }

	float3			Transmittance(float inDistance) { return exp(-SigmaT() * inDistance); }

	InstanceData	mInstanceData;

	uint			mInstanceID;

	Ray				mRayWS;
	Ray				mRayOS;

	float3			mMajorantSigmaT;
	float3			mSigmaT;

	NanoVDBContext	mNanoVDBContext;
};
