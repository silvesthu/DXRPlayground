#pragma once

// Loaded only from an agent-created shadow Shader directory.
#include "Rtxdi/DI/Reservoir.hlsli"
#define RTXDI_ORACLE_ACTIVE 1

struct Reservoir
{
    static const uint kLightValidBit = 0x80000000;
    static const uint kLightIndexMask = 0x7fffffff;

    uint mLightIndex;
    float2 mUV;
    float mTargetFunction;
    float mContributionWeight;
    float mWeightSum;
    bool mRawCandidate;
    RTXDI_DIReservoir mRTXDI;

    bool IsValid() { return mLightIndex != ContextConstant::sLightIndexInvalid; }

    static Reservoir Generate()
    {
        Reservoir result;
        result.mLightIndex = ContextConstant::sLightIndexInvalid;
        result.mUV = 0;
        result.mTargetFunction = 0;
        result.mContributionWeight = 0;
        result.mWeightSum = 0;
        result.mRawCandidate = false;
        result.mRTXDI = RTXDI_EmptyDIReservoir();
        return result;
    }

    static Reservoir FromLight(LightContext inLightContext, float inTargetFunction, float inContributionWeight)
    {
        Reservoir result = Generate();
        result.mLightIndex = inLightContext.mLightIndex;
        result.mUV = inLightContext.mUV;
        result.mTargetFunction = inTargetFunction;
        result.mContributionWeight = inContributionWeight;
        result.mRawCandidate = true;
        return result;
    }

    bool Stream(Reservoir inReservoir, float inMISWeight, float inRandom01)
    {
        if (!inReservoir.IsValid())
            return false;

        bool selected = false;
        if (inReservoir.mRawCandidate)
        {
            selected = RTXDI_StreamSample(
                mRTXDI, inReservoir.mLightIndex, inReservoir.mUV, inRandom01,
                inReservoir.mTargetFunction, inMISWeight * inReservoir.mContributionWeight);
        }
        else
        {
            RTXDI_DIReservoir candidate = RTXDI_EmptyDIReservoir();
            candidate.lightData = inReservoir.mLightIndex | RTXDI_DIReservoir_LightValidBit;
            candidate.uvData = uint(saturate(inReservoir.mUV.x) * 0xffff)
                | (uint(saturate(inReservoir.mUV.y) * 0xffff) << 16);
            candidate.weightSum = inMISWeight * inReservoir.mContributionWeight;
            candidate.M = 1;
            selected = RTXDI_CombineDIReservoirs(
                mRTXDI, candidate, inRandom01, inReservoir.mTargetFunction);
        }

        mWeightSum = mRTXDI.weightSum;
        if (selected)
        {
            mLightIndex = inReservoir.mLightIndex;
            mUV = inReservoir.mUV;
            mTargetFunction = inReservoir.mTargetFunction;
        }
        return selected;
    }

    void ComputeContributionWeight(float inNormalizationDenominator)
    {
        RTXDI_FinalizeResampling(mRTXDI, 1.0, inNormalizationDenominator);
        mContributionWeight = mRTXDI.weightSum;
    }

    uint4 Pack()
    {
        uint4 packed = 0;
        packed.x = mLightIndex;
        packed.y = asuint(mContributionWeight);
        packed.z = uint(saturate(mUV.x) * 0xffff) | (uint(saturate(mUV.y) * 0xffff) << 16);
        return packed;
    }

    void Unpack(uint4 inPacked)
    {
        mLightIndex = inPacked.x;
        mContributionWeight = asfloat(inPacked.y);
        mUV = float2((inPacked.z & 0xffff) * (1.0 / 0xffff),
            (inPacked.z >> 16) * (1.0 / 0xffff));
        mTargetFunction = 0;
        mWeightSum = 0;
        mRawCandidate = false;
        mRTXDI = RTXDI_EmptyDIReservoir();
    }
};
