#include "Core/Binding.h"

// A periodic unit square. Each texel stores u on its right face and v on its
// positive-y face. Dye, divergence and pressure live at cell centers.
// See Stam, Real-Time Fluid Dynamics for Games (2003), and Bridson &
// Mueller-Fischer, Fluid Simulation (2007), section 2.2 for MAC staggering.
static const int N = int(mRootConstants.mData0.x);
static const float h = 1.0 / N;
static const float dt = asfloat(mRootConstants.mData0.y);
static const float viscosity = asfloat(mRootConstants.mData0.z);
static const float strength = asfloat(mRootConstants.mData0.w);
static const uint parity = mRootConstants.mData1.x;
static const bool afterAdvection = mRootConstants.mData1.y != 0;
static const uint view = mRootConstants.mData1.z;

static const int2 X = int2(1, 0);
static const int2 Y = int2(0, 1);

int2 Wrap(int2 i)
{
	return i & (N - 1);
}

// Two opposed jets with distinct dye colors. Source coordinates are in [0,1].
float2 Jets(float2 p)
{
	float2 a = p - float2(0.30, 0.5);
	float2 b = p - float2(0.70, 0.5);
	return exp(-70.0 * float2(dot(a, a), dot(b, b)));
}

float4 DyeSource(float2 p)
{
	float2 jets = Jets(p);
	return jets.x * float4(1, 0.17, 0.015, 1) + jets.y * float4(0.01, 0.65, 1, 1);
}

[numthreads(8, 8, 1)]
void SeedCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDyeUAV);
	USING_RESOURCE(RWTexture2D<float>, FluidPressureUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDivergenceUAV);

	int2 i = inDispatchThreadID.xy;
	float2 p = (i + 0.5) * h;
	// Each component is independent of its own axis, so D(u) is exactly zero.
	FluidVelocityUAV[i] = float4(0.22 * sin(4.0 * MATH_PI * p.yx) * float2(1, -1), 0, 0);
	FluidDyeUAV[i] = DyeSource(p);
	FluidPressureUAV[i] = 0;
	FluidDivergenceUAV[i] = 0;
}

[numthreads(8, 8, 1)]
void AddSourcesCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityRHSUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDyeUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDyeTempUAV);

	int2 i = inDispatchThreadID.xy;
	float2 p = (i + 0.5) * h;
	float2 jets = Jets(p + 0.5 * h * Y);
	float2 velocity = FluidVelocityUAV[i].xy + dt * strength * float2(0, jets.x - jets.y);
	FluidVelocityRHSUAV[i] = float4(velocity, 0, 0);
	FluidVelocityUAV[i] = float4(velocity, 0, 0);
	float4 source = DyeSource(p);
	FluidDyeTempUAV[i] = lerp(FluidDyeUAV[i], source, saturate(dt * strength * 4.0 * source.a));
}

// Each dispatch updates one checkerboard color. On an even periodic grid all
// four neighbors have the opposite color. A UAV barrier separates the colors.
[numthreads(8, 8, 1)]
void DiffuseCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityRHSUAV);

	int2 i = inDispatchThreadID.xy;
	if (((i.x + i.y) & 1) != parity)
		return;

	// Backward Euler: (I - dt * viscosity * Laplacian) u = u_forced.
	float a = dt * viscosity / (h * h);
	float4 sum = FluidVelocityUAV[Wrap(i - X)] + FluidVelocityUAV[Wrap(i + X)]
			   + FluidVelocityUAV[Wrap(i - Y)] + FluidVelocityUAV[Wrap(i + Y)];
	FluidVelocityUAV[i] = (FluidVelocityRHSUAV[i] + a * sum) / (1 + 4 * a);
}

float Divergence(RWTexture2D<float4> velocity, int2 i)
{
	float2 u = velocity[i].xy;
	return ((u.x - velocity[Wrap(i - X)].x) + (u.y - velocity[Wrap(i - Y)].y)) / h;
}

[numthreads(8, 8, 1)]
void DivergenceCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityRHSUAV);
	USING_RESOURCE(RWTexture2D<float>, FluidPressureUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDivergenceUAV);

	int2 i = inDispatchThreadID.xy;
	float d = afterAdvection ? Divergence(FluidVelocityRHSUAV, i) : Divergence(FluidVelocityUAV, i);
	FluidDivergenceUAV[i] = float4(d, 0, 0, 0);
	FluidPressureUAV[i] = 0;
}

[numthreads(8, 8, 1)]
void PressureCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float>, FluidPressureUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDivergenceUAV);

	int2 i = inDispatchThreadID.xy;
	if (((i.x + i.y) & 1) != parity)
		return;

	// Solve D G p = D u with red-black SOR. p is pressure scaled by dt/rho.
	float sum = FluidPressureUAV[Wrap(i - X)] + FluidPressureUAV[Wrap(i + X)]
			  + FluidPressureUAV[Wrap(i - Y)] + FluidPressureUAV[Wrap(i + Y)];
	float p = (sum - h * h * FluidDivergenceUAV[i].x) * 0.25;
	FluidPressureUAV[i] = lerp(FluidPressureUAV[i], p, 1.85);
}

[numthreads(8, 8, 1)]
void ProjectCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityRHSUAV);
	USING_RESOURCE(RWTexture2D<float>, FluidPressureUAV);

	int2 i = inDispatchThreadID.xy;
	float2 u = afterAdvection ? FluidVelocityRHSUAV[i].xy : FluidVelocityUAV[i].xy;
	float2 p = float2(FluidPressureUAV[Wrap(i + X)], FluidPressureUAV[Wrap(i + Y)]);
	FluidVelocityUAV[i] = float4(u - (p - FluidPressureUAV[i]) / h, 0, 0);
}

// Bilinear interpolation in grid units. Integer coordinates denote samples
// of the particular component being interpolated, including across the seam.
float2 SampleFaces(float2 q)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
	int2 i = int2(floor(q));
	float2 f = frac(q);
	return lerp(lerp(FluidVelocityUAV[Wrap(i)], FluidVelocityUAV[Wrap(i + X)], f.x),
				lerp(FluidVelocityUAV[Wrap(i + Y)], FluidVelocityUAV[Wrap(i + X + Y)], f.x), f.y).xy;
}

float2 Velocity(float2 cell)
{
	return float2(SampleFaces(cell - 0.5 * X).x, SampleFaces(cell - 0.5 * Y).y);
}

[numthreads(8, 8, 1)]
void AdvectVelocityCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityRHSUAV);

	// Trace each face with the velocity at that face. Diffusion is complete,
	// so its RHS texture can hold the new field while we read the old one.
	int2 i = inDispatchThreadID.xy;
	float2 fromX = i - dt / h * Velocity(i + 0.5 * X);
	float2 fromY = i - dt / h * Velocity(i + 0.5 * Y);
	FluidVelocityRHSUAV[i] = float4(SampleFaces(fromX).x, SampleFaces(fromY).y, 0, 0);
}

[numthreads(8, 8, 1)]
void AdvectDyeCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDivergenceUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDyeTempUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDyeUAV);

	int2 cell = inDispatchThreadID.xy;
	float2 from = cell - dt / h * Velocity(cell);
	int2 i = int2(floor(from));
	float2 f = frac(from);
	float4 dye = lerp(lerp(FluidDyeTempUAV[Wrap(i)], FluidDyeTempUAV[Wrap(i + X)], f.x),
					  lerp(FluidDyeTempUAV[Wrap(i + Y)], FluidDyeTempUAV[Wrap(i + X + Y)], f.x), f.y);
	FluidDyeUAV[cell] = dye;
	FluidDivergenceUAV[cell].y = Divergence(FluidVelocityUAV, cell);
}

[numthreads(8, 8, 1)]
void DisplayCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, FluidDyeUAV);
	USING_RESOURCE(RWTexture2D<float>, FluidPressureUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDivergenceUAV);
	USING_RESOURCE(RWTexture2D<float4>, FluidDisplayUAV);

	int2 i = inDispatchThreadID.xy;
	float3 rgb;
	if (view == 0)
		rgb = float3(0.025, 0.035, 0.075) + 1.6 * FluidDyeUAV[i].rgb;
	else if (view == 1)
		rgb = float3(0.5 + Velocity(i), 0.5);
	else
	{
		float2 d = FluidDivergenceUAV[i].xy;
		float value = view == 2 ? FluidPressureUAV[i] * 1000.0 : (view == 3 ? d.x : d.y);
		rgb = float3(0.12, 0.12, 0.12) + float3(max(value, 0), 0, max(-value, 0));
	}
	FluidDisplayUAV[i] = float4(saturate(rgb), 1);

	// Record the selected cell in physical units before the display mapping.
	if (uint(i.y * N + i.x) == mRootConstants.mData1.w)
	{
		USING_RESOURCE(RWStructuredBuffer<float4>, FluidInspectUAV);
		USING_RESOURCE(RWTexture2D<float4>, FluidVelocityUAV);
		FluidInspectUAV[0] = float4(i, FluidPressureUAV[i], mRootConstants.mData1.x);
		FluidInspectUAV[1] = float4(FluidVelocityUAV[i].xy, FluidDivergenceUAV[i].xy);
		FluidInspectUAV[2] = FluidDyeUAV[i];
	}
}
