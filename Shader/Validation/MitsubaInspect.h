#pragma once

void RecordMitsuba(MitsubaInspect inStage, uint inDepth, float4 inValue, inout float4 ioProbe)
{
	if (mConstants.mMitsubaInspect == inStage && mConstants.mMitsubaInspectDepth == inDepth)
		ioProbe = inValue;
}
