#include "Scene.h"
#include "Support/GUI/GUI.h"

#include "Core/Common.h"
#include "Renderer/Renderer.h"
#include "Features/Atmosphere/Atmosphere.h"
#include "Features/Cloud/Cloud.h"

#include "Thirdparty/glm/glm/gtx/matrix_decompose.hpp"
#include "Thirdparty/tinyxml2/tinyxml2.h"
#include "Thirdparty/tinygltf/stb_image.h"
#include "Thirdparty/tinyobjloader/tiny_obj_loader.h"
#include "Thirdparty/tiny_gltf.h"
#include "Thirdparty/tinyexr.h"

Scene gScene;

void BLAS::Initialize(const Initializer& inInitializer)
{
	const InstanceInfo& instance_info				= inInitializer.mInstanceInfo;
	const InstanceData& instance_data				= inInitializer.mInstanceData;

	if (gNVAPI.mClusterSupported && gNVAPI.mClusterEnabled)
	{
		InitializeCLAS(inInitializer);
		return;
	}

	// [NOTE] StartAddress = 0 cause GPU crash on Nvidia, but non-zero address don't (not always). Likely null check on driver side.
	mDesc = {};
	mDesc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
	mDesc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
	mDesc.Triangles.VertexBuffer.StartAddress = inInitializer.mVerticesBaseAddress + instance_data.mVertexOffset * sizeof(VertexType);
	mDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(VertexType);
	mDesc.Triangles.VertexFormat = gGetDXGIFormat<VertexType>();
	mDesc.Triangles.VertexCount = instance_data.mVertexCount;
	if (instance_data.mIndexCount > 0)
	{
		mDesc.Triangles.IndexBuffer = inInitializer.mIndicesBaseAddress + instance_data.mIndexOffset * sizeof(IndexType);
		mDesc.Triangles.IndexCount = instance_data.mIndexCount;
		mDesc.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
	}

	mInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
	mInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
	mInputs.NumDescs = 1;
	mInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	mInputs.pGeometryDescs = &mDesc;

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};

	if (gNVAPI.mLinearSweptSpheresSupported)
	{
		// D3D12_RAYTRACING_GEOMETRY_DESC -> NVAPI_D3D12_RAYTRACING_GEOMETRY_DESC_EX
		if (instance_info.mGeometryType == GeometryType::Triangles)
		{
			mDescEx.type = NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES_EX;
			mDescEx.flags = mDesc.Flags;
			mDescEx.triangles = mDesc.Triangles;
		}
		else if (instance_info.mGeometryType == GeometryType::Sphere)
		{
			mDescEx.type = NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_SPHERES_EX;
			mDescEx.flags = mDesc.Flags;

			mDescEx.spheres.vertexCount = instance_data.mLSSVertexCount;
			mDescEx.spheres.indexCount = instance_data.mLSSIndexCount;

			mDescEx.spheres.vertexPositionBuffer.StartAddress = inInitializer.mLSSVerticesBaseAddress + instance_data.mLSSVertexOffset * sizeof(VertexType);
			mDescEx.spheres.vertexPositionBuffer.StrideInBytes = sizeof(VertexType);
			mDescEx.spheres.vertexPositionFormat = gGetDXGIFormat<VertexType>();

			mDescEx.spheres.vertexRadiusBuffer.StartAddress = inInitializer.mLSSRadiiBaseAddress + instance_data.mLSSRadiusOffset * sizeof(RadiusType);
			mDescEx.spheres.vertexRadiusBuffer.StrideInBytes = sizeof(RadiusType);
			mDescEx.spheres.vertexRadiusFormat = DXGI_FORMAT_R32_FLOAT;

			// The API comment says "May be set to NULL", but show nothing if no index buffer...
			mDescEx.spheres.indexBuffer.StartAddress = inInitializer.mLSSIndicesBaseAddress + instance_data.mLSSIndexOffset * sizeof(IndexType);
			mDescEx.spheres.indexBuffer.StrideInBytes = sizeof(IndexType);
			mDescEx.spheres.indexFormat = DXGI_FORMAT_R32_UINT;
		}
		else if (instance_info.mGeometryType == GeometryType::LSS || instance_info.mGeometryType == GeometryType::TriangleAsLSS)
		{
			mDescEx.type = NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_LSS_EX; // see fillD3dLssDesc
			mDescEx.flags = mDesc.Flags;

			mDescEx.lss.vertexCount = instance_data.mLSSVertexCount;
			mDescEx.lss.indexCount = instance_data.mLSSIndexCount;
			mDescEx.lss.primitiveCount = instance_data.mLSSIndexCount / 2; // NVAPI_D3D12_RAYTRACING_LSS_PRIMITIVE_FORMAT_LIST

			mDescEx.lss.vertexPositionBuffer.StartAddress = inInitializer.mLSSVerticesBaseAddress + instance_data.mLSSVertexOffset * sizeof(VertexType);
			mDescEx.lss.vertexPositionBuffer.StrideInBytes = sizeof(VertexType);
			mDescEx.lss.vertexPositionFormat = gGetDXGIFormat<VertexType>();

			mDescEx.lss.vertexRadiusBuffer.StartAddress = inInitializer.mLSSRadiiBaseAddress + instance_data.mLSSRadiusOffset * sizeof(RadiusType);
			mDescEx.lss.vertexRadiusBuffer.StrideInBytes = sizeof(RadiusType);
			mDescEx.lss.vertexRadiusFormat = DXGI_FORMAT_R32_FLOAT;

			mDescEx.lss.indexBuffer.StartAddress = inInitializer.mLSSIndicesBaseAddress + instance_data.mLSSIndexOffset * sizeof(IndexType);
			mDescEx.lss.indexBuffer.StrideInBytes = sizeof(IndexType);
			mDescEx.lss.indexFormat = DXGI_FORMAT_R32_UINT;

			mDescEx.lss.endcapMode = instance_info.mGeometryType == GeometryType::TriangleAsLSS ? gNVAPI.mLSSWireframeEndcapMode : gNVAPI.mEndcapMode;
			// mDescEx.lss.endcapMode = NVAPI_D3D12_RAYTRACING_LSS_ENDCAP_MODE_CHAINED;
			mDescEx.lss.primitiveFormat = NVAPI_D3D12_RAYTRACING_LSS_PRIMITIVE_FORMAT_LIST;
			// mDescEx.lss.primitiveFormat = NVAPI_D3D12_RAYTRACING_LSS_PRIMITIVE_FORMAT_SUCCESSIVE_IMPLICIT;
		}
		
		// D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS -> NVAPI_D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_EX
		mInputsEx.type = mInputs.Type;
		mInputsEx.flags = (NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS_EX)mInputs.Flags; // EX used by OMM
		mInputsEx.numDescs = mInputs.NumDescs;
		mInputsEx.geometryDescStrideInBytes = sizeof(NVAPI_D3D12_RAYTRACING_GEOMETRY_DESC_EX);
		mInputsEx.descsLayout = mInputs.DescsLayout;
		mInputsEx.pGeometryDescs = &mDescEx;

		NVAPI_GET_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_EX_PARAMS params;
		params.version = NVAPI_GET_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_EX_PARAMS_VER;
		params.pDesc = &mInputsEx;
		params.pInfo = &info;

		gVerify(NvAPI_D3D12_GetRaytracingAccelerationStructurePrebuildInfoEx(gDevice, &params) == NVAPI_OK);
	}
	else
	{
		gDevice->GetRaytracingAccelerationStructurePrebuildInfo(&mInputs, &info);
	}

	D3D12_HEAP_PROPERTIES props = gGetDefaultHeapProperties();
	D3D12_RESOURCE_DESC desc = gGetUAVResourceDesc(info.ScratchDataSizeInBytes);

	gValidate(gDevice->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mScratch)));
	gSetName(mScratch, "Scene.", instance_info.mName, ".[BLAS].Scratch");

	desc = gGetUAVResourceDesc(info.ResultDataMaxSizeInBytes);
	gValidate(gDevice->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr, IID_PPV_ARGS(&mDest)));
	gSetName(mDest, "Scene.", instance_info.mName, ".[BLAS].Dest");

	instance_info.mStats.mScratchDataSizeInBytes = info.ScratchDataSizeInBytes;
	instance_info.mStats.mResultDataSizeInBytes = info.ResultDataMaxSizeInBytes;
}

void BLAS::InitializeCLAS(const Initializer& inInitializer)
{
	// Overall
	// - The "operation" abstraction make the API unnecessarily complex... (why memmove needs to be part of API?)
	// - For pre-generated meshlets, NvRTX (transcode from Nanite) is more straightforward than RTXMG (tessellation and template)
	// - Whole API is designed around "indirect" fashion

	// .mode: related to memory granularity
	// - NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_IMPLICIT_DESTINATIONS, caller provide 1 VA for all clusters, i.e. batched operation
	// - NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_EXPLICIT_DESTINATIONS, caller provide VA for each cluster
	// - NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_GET_SIZES: for explicit only

	// Memory management in NvRTX, managed in pages
	// - <Build>: Multiple pages of CLAS for build in a single frame
	// - <Root>: Resident? Huge
	// - <Streaming>: Streaming? Difference?
	// - <Aux>: Globals, PageData, etc.
	// Not handling streaming here, so allocate one big array both for build and for storage

	// Operation usage in NvRTX
	// - [Build, Implicit] Build, see NaniteRT::CLAS::Build <indirect>
	//   - Input => <Build>
	// - [Move, Explicit] Compaction, see NaniteRT::CLAS::Compaction::Move Root <indirect>, NaniteRT::CLAS::Compaction::Move Streaming <indirect>
	//   - <Build> => <Root> / <Streaming>
	// - [Move, Explicit] Defrag, see NaniteRT::CLAS::Defrag::Move <indirect>

	// [TODO] About CLAS_BUILD_TEMPLATES / CLAS_INSTANTIATE_TEMPLATES

	const InstanceInfo& instance_info				= inInitializer.mInstanceInfo;
	const InstanceData& instance_data				= inInitializer.mInstanceData;

	D3D12_RESOURCE_DESC desc_upload					= gGetBufferResourceDesc(0);
	D3D12_RESOURCE_DESC desc_uav					= gGetUAVResourceDesc(0);
	D3D12_HEAP_PROPERTIES props_upload				= gGetUploadHeapProperties();
	D3D12_HEAP_PROPERTIES props_default				= gGetDefaultHeapProperties();

	uint32_t clas_count								= static_cast<uint32_t>(instance_info.mCluster.mMeshlets.size());

	// CLAS
	mClusterCLAS.mBuildDesc.inputs = 
	{
		.maxArgCount								= clas_count,
		.flags										= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_FLAG_NONE,
		.type										= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_TYPE_BUILD_CLAS_FROM_TRIANGLES,
		.mode										= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_IMPLICIT_DESTINATIONS,
		.trianglesDesc								=
		{
			.vertexFormat							= (NvU32)gGetDXGIFormat<VertexType>(),
			.maxGeometryIndexValue					= kClusterGeometryIndexMax,							// GeometryIndex not used, See NANITE_RAYTRACING_CLAS_MAX_GEOMETRY_INDEX
			.maxUniqueGeometryCountPerArg			= kClusterUniqueGeometriesMax,						// GeometryIndex not used, See NANITE_RAYTRACING_CLAS_MAX_UNIQUE_GEOMETRIES
			.maxTriangleCountPerArg					= kClusterTriangleCountMax,							// ?, See NANITE_MAX_CLUSTER_TRIANGLES
			.maxVertexCountPerArg					= kClusterVertexCountMax,							// ?, See NANITE_MAX_CLUSTER_VERTICES
			.maxTotalTriangleCount					= UINT32_MAX,										// ?, See CLASBuildMaxTotalTriangles
			.maxTotalVertexCount					= UINT32_MAX,										// ?, See CLASBuildMaxTotalVertices
			.minPositionTruncateBitCount			= kClusterMinPostTruncateBitCount,					// See NANITE_RAYTRACING_CLAS_MIN_POS_TRUNCATE_BIT_COUNT
		},
	};
	
	// CLAS Buffers
	{
		// See GetCLASArraySizeInBytes
		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO build_clas_requirements_info = {};
		NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS build_clas_requirements_info_params;
		build_clas_requirements_info_params.version = NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS_VER;
		build_clas_requirements_info_params.pInput = &mClusterCLAS.mBuildDesc.inputs;
		build_clas_requirements_info_params.pInfo = &build_clas_requirements_info;
		gVerify(NvAPI_D3D12_GetRaytracingMultiIndirectClusterOperationRequirementsInfo(gDevice, &build_clas_requirements_info_params) == NVAPI_OK);

		// See Transient.RDG.BuildCLASScratch
		desc_uav.Width = build_clas_requirements_info.scratchDataSizeInBytes;
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterCLAS.mScratch)));
		gSetName(mClusterCLAS.mScratch, "Scene.", instance_info.mName, ".[ClusterCLAS].Scratch");
		instance_info.mStats.mClusterCLAS.mScratchSizeInBytes = desc_uav.Width;

		// See Persistent.CLAS.Build.Buffer, GetCLASBuildArraySizesInBytes
		desc_uav.Width = build_clas_requirements_info.resultDataMaxSizeInBytes;
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr, IID_PPV_ARGS(&mClusterCLAS.mBuild)));
		gSetName(mClusterCLAS.mBuild, "Scene.", instance_info.mName, ".[ClusterCLAS].Build");
		instance_info.mStats.mClusterCLAS.mBuildSizeInBytes = desc_uav.Width;

		// See Transient.RDG.BuildCLASAddresses
		desc_uav.Width = clas_count * sizeof(uint64_t);
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterCLAS.mAddress)));
		gSetName(mClusterCLAS.mAddress, "Scene.", instance_info.mName, ".[ClusterCLAS].Address");
		instance_info.mStats.mClusterCLAS.mAddressSizeInBytes = desc_uav.Width;

		// See Transient.RDG.BuildCLASSizes
		desc_uav.Width = clas_count * sizeof(uint32_t);
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterCLAS.mSize)));
		gSetName(mClusterCLAS.mSize, "Scene.", instance_info.mName, ".[ClusterCLAS].Size");
		instance_info.mStats.mClusterCLAS.mSizeSizeInBytes = desc_uav.Width;

		desc_upload.Width = clas_count * sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS);
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterCLAS.mIndirectArgArray)));
		gSetName(mClusterCLAS.mIndirectArgArray, "Scene.", instance_info.mName, ".[ClusterCLAS].IndirectArgArray");
		instance_info.mStats.mClusterCLAS.mIndirectArgArraySizeInBytes = desc_upload.Width;
	}

	// CLAS IndirectArgArray
	{
		// See NaniteRayTracingDecodePageClusters.usf
		std::vector<NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS> args;
		args.resize(clas_count);
		for (uint32_t clas_index = 0; clas_index < clas_count; ++clas_index)
		{
			const meshopt_Meshlet& meshlet = instance_info.mCluster.mMeshlets[clas_index];
			args[clas_index] =
			{
				.clusterId							= clas_index,
				.clusterFlags						= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_CLUSTER_FLAG_NONE,
				.triangleCount						= meshlet.triangle_count,
				.vertexCount						= meshlet.vertex_count,
				.positionTruncateBitCount			= 0,						// Not used
				.indexFormat						= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INDEX_FORMAT_32BIT,
				.opacityMicromapIndexFormat			= 0,						// Not used
				.baseGeometryIndexAndFlags			= 0 | NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_GEOMETRY_FLAG_NONE, // Not used
				.indexBufferStride					= sizeof(IndexType),
				.vertexBufferStride					= sizeof(VertexType),
				.geometryIndexAndFlagsBufferStride	= sizeof(uint32_t),			// Not used
				.opacityMicromapIndexBufferStride	= 0,						// Not used
				.indexBuffer						= instance_info.mCluster.mIndexBuffer.mResource->GetGPUVirtualAddress() + meshlet.triangle_offset * sizeof(IndexType),		// Index buffer for cluster
				.vertexBuffer						= inInitializer.mVerticesBaseAddress + instance_data.mVertexOffset * sizeof(VertexType),									// Vertex buffer same as non-cluster build
				.geometryIndexAndFlagsBuffer		= 0,						// Not used
				.opacityMicromapArray				= 0,						// Not used
				.opacityMicromapIndexBuffer			= 0,						// Not used
			};
		}

		void* target = nullptr;
		mClusterCLAS.mIndirectArgArray->Map(0, nullptr, reinterpret_cast<void**>(&target));
		memcpy(target, args.data(), clas_count * sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS));
		mClusterCLAS.mIndirectArgArray->Unmap(0, nullptr);
	}

	// CLAS Build Desc
	mClusterCLAS.mBuildDesc =
	{
		.inputs = mClusterCLAS.mBuildDesc.inputs,
		.addressResolutionFlags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE, // can interpret parameter as void**
		.batchResultData = mClusterCLAS.mBuild->GetGPUVirtualAddress(),
		.batchScratchData = mClusterCLAS.mScratch->GetGPUVirtualAddress(),
		.destinationAddressArray =
		{
			.StartAddress = mClusterCLAS.mAddress->GetGPUVirtualAddress(),
			.StrideInBytes = sizeof(uint64_t), // Address (Pointer)
		},
		.resultSizeArray =
		{
			.StartAddress = mClusterCLAS.mSize->GetGPUVirtualAddress(),
			.StrideInBytes = sizeof(uint32_t), // Size
		},
		.indirectArgArray = 
		{
			.StartAddress = mClusterCLAS.mIndirectArgArray->GetGPUVirtualAddress(),
			.StrideInBytes = sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS),
		},
		.indirectArgCount = 0, // use inputs.maxArgCount, i.e. Count is decided on CPU side
	};

	// BLAS
	mClusterBLAS.mBuildDesc.inputs = 
	{
		.maxArgCount								= kClusterBLASCountMax,
		.flags										= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_FLAG_NONE,
		.type										= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS,
		.mode										= NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_IMPLICIT_DESTINATIONS,
		.clasDesc									=
		{
			.maxTotalClasCount						= kClusterBLASCLASCountMax,
			.maxClasCountPerArg						= kClusterBLASCLASAddressCountMax,
		},
	};

	// BLAS Buffers
	{
		// See GetBLASArraySizesInBytes
		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO build_blas_requirements_info = {};
		NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS build_blas_requirements_info_params;
		build_blas_requirements_info_params.version = NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS_VER;
		build_blas_requirements_info_params.pInput = &mClusterBLAS.mBuildDesc.inputs;
		build_blas_requirements_info_params.pInfo = &build_blas_requirements_info;
		gVerify(NvAPI_D3D12_GetRaytracingMultiIndirectClusterOperationRequirementsInfo(gDevice, &build_blas_requirements_info_params) == NVAPI_OK);

		desc_uav.Width = build_blas_requirements_info.scratchDataSizeInBytes;
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterBLAS.mScratch)));
		gSetName(mClusterBLAS.mScratch, "Scene.", instance_info.mName, ".[ClusterBLAS].Scratch");
		instance_info.mStats.mClusterBLAS.mScratchSizeInBytes = desc_uav.Width;

		desc_uav.Width = build_blas_requirements_info.resultDataMaxSizeInBytes;
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr, IID_PPV_ARGS(&mClusterBLAS.mBuild)));
		gSetName(mClusterBLAS.mBuild, "Scene.", instance_info.mName, ".[ClusterBLAS].Build");
		instance_info.mStats.mClusterBLAS.mBuildSizeInBytes = desc_uav.Width;

		desc_uav.Width = kClusterBLASCountMax * sizeof(uint64_t);
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterBLAS.mAddress)));
		gSetName(mClusterBLAS.mAddress, "Scene.", instance_info.mName, ".[ClusterBLAS].Address");
		instance_info.mStats.mClusterBLAS.mAddressSizeInBytes = desc_uav.Width;

		desc_uav.Width = kClusterBLASCountMax * sizeof(uint32_t);
		gValidate(gDevice->CreateCommittedResource(&props_default, D3D12_HEAP_FLAG_NONE, &desc_uav, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterBLAS.mSize)));
		gSetName(mClusterBLAS.mSize, "Scene.", instance_info.mName, ".[ClusterBLAS].Size");
		instance_info.mStats.mClusterBLAS.mSizeSizeInBytes = desc_uav.Width;

		desc_upload.Width = kClusterBLASCountMax * sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_CLUSTER_ARGS);
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mClusterBLAS.mIndirectArgArray)));
		gSetName(mClusterBLAS.mIndirectArgArray, "Scene.", instance_info.mName, ".[ClusterBLAS].IndirectArgArray");
		instance_info.mStats.mClusterBLAS.mIndirectArgArraySizeInBytes = desc_upload.Width;
	}

	// BLAS IndirectArgArray
	{
		NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_CLUSTER_ARGS* indirect_arg_array = nullptr;
		mClusterBLAS.mIndirectArgArray->Map(0, nullptr, reinterpret_cast<void**>(&indirect_arg_array));
		indirect_arg_array[0] =
		{
			.clusterCount = clas_count,
			.clusterVAs = mClusterCLAS.mAddress->GetGPUVirtualAddress(),
		};
		mClusterBLAS.mIndirectArgArray->Unmap(0, nullptr);
	}

	// BLAS Build Desc
	mClusterBLAS.mBuildDesc =
	{
		.inputs = mClusterBLAS.mBuildDesc.inputs,
		.addressResolutionFlags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE,
		.batchResultData = mClusterBLAS.mBuild->GetGPUVirtualAddress(),
		.batchScratchData = mClusterBLAS.mScratch->GetGPUVirtualAddress(),
		.destinationAddressArray =
		{
			.StartAddress = mClusterBLAS.mAddress->GetGPUVirtualAddress(),
			.StrideInBytes = sizeof(uint64_t), // Address (Pointer)
		},
		.resultSizeArray =
		{
			.StartAddress = mClusterBLAS.mSize->GetGPUVirtualAddress(),
			.StrideInBytes = sizeof(uint32_t), // Size
		},
		.indirectArgArray =
		{
			.StartAddress = mClusterBLAS.mIndirectArgArray->GetGPUVirtualAddress(),
			.StrideInBytes = sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_CLUSTER_ARGS),
		},
		.indirectArgCount = 0, // use inputs.maxArgCount, i.e. Count is decided on CPU side
	};
}

void BLAS::Build(ID3D12GraphicsCommandList4* inCommandList)
{
	if (mBuilt)
		return;

	if (mClusterCLAS.mBuild != nullptr)
	{
		// CLAS
		{
			NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS params = {};
			params.version = NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS_VER;
			params.pDesc = &mClusterCLAS.mBuildDesc;
			gVerify(NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation(gCommandList, &params) == NVAPI_OK);
		}

		gBarrierUAV(inCommandList, nullptr);

		// BLAS
		{
			NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS params = {};
			params.version = NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS_VER;
			params.pDesc = &mClusterBLAS.mBuildDesc;
			gVerify(NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation(gCommandList, &params) == NVAPI_OK);
		}
	} 
	else if (gNVAPI.mLinearSweptSpheresSupported)
	{
		// [NOTE] destAccelerationStructureData = 0/Reserved/Placed/Evicted and doubled call to Build cause GPU crash on Nvidia, other address don't (not always).
		NVAPI_D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC_EX desc = {};
		desc.inputs = mInputsEx;
		desc.destAccelerationStructureData = mDest->GetGPUVirtualAddress();
		desc.sourceAccelerationStructureData = 0;
		desc.scratchAccelerationStructureData = mScratch->GetGPUVirtualAddress();

		NVAPI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_EX_PARAMS params = {};
		params.version = NVAPI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_EX_PARAMS_VER;
		params.pDesc = &desc;
		params.numPostbuildInfoDescs = 0;
		params.pPostbuildInfoDescs = nullptr;
		gVerify(NvAPI_D3D12_BuildRaytracingAccelerationStructureEx(inCommandList, &params) == NVAPI_OK);
	}
	else
	{
		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
		desc.Inputs = mInputs;
		desc.DestAccelerationStructureData = mDest->GetGPUVirtualAddress();
		desc.SourceAccelerationStructureData = 0;
		desc.ScratchAccelerationStructureData = mScratch->GetGPUVirtualAddress();
		inCommandList->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
	}

	mBuilt = true;
}

void TLAS::Build(ID3D12GraphicsCommandList4* inCommandList)
{
	// [NOTE] DestAccelerationStructureData = 0/Reserved cause GPU crash on Nvidia, Placed/Evicted and other address don't (not always).
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
	desc.Inputs = mInputs;
	desc.Inputs.InstanceDescs = mInstanceDescs->GetGPUVirtualAddress();
	desc.DestAccelerationStructureData = mDest->GetGPUVirtualAddress();
	desc.ScratchAccelerationStructureData = mScratch->GetGPUVirtualAddress();
	inCommandList->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
}

void TLAS::Initialize(const std::string& inName, const std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& inInstanceDescs)
{
	mInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	mInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
	mInputs.NumDescs = static_cast<UINT>(inInstanceDescs.size());
	mInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
	gDevice->GetRaytracingAccelerationStructurePrebuildInfo(&mInputs, &info);

	{
		D3D12_HEAP_PROPERTIES props = gGetDefaultHeapProperties();
		D3D12_RESOURCE_DESC desc = gGetUAVResourceDesc(info.ScratchDataSizeInBytes);
		gValidate(gDevice->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&mScratch)));
		gSetName(mScratch, "Scene", inName, ".[TLAS].Scratch");
	}

	{
		D3D12_HEAP_PROPERTIES props = gGetDefaultHeapProperties();
		D3D12_RESOURCE_DESC desc = gGetUAVResourceDesc(info.ResultDataMaxSizeInBytes);
		gValidate(gDevice->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr, IID_PPV_ARGS(&mDest)));
		gSetName(mDest, "Scene", inName, ".[TLAS].Dest");
	}

	{
		D3D12_HEAP_PROPERTIES props = gGetUploadHeapProperties();
		D3D12_RESOURCE_DESC desc = gGetBufferResourceDesc(sizeof(D3D12_RAYTRACING_INSTANCE_DESC) * inInstanceDescs.size());
		gValidate(gDevice->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mInstanceDescs)));
		gSetName(mInstanceDescs, "Scene", inName, ".[TLAS].InstanceDescs");

		uint8_t* pData = nullptr;
		mInstanceDescs->Map(0, nullptr, reinterpret_cast<void**>(&pData));
		memcpy(pData, inInstanceDescs.data(), desc.Width);
		mInstanceDescs->Unmap(0, nullptr);
	}
}

std::vector<ScenePreset> ScenePreset::sPresets =
{
	ScenePreset().Name("None"),

	// Basic
	ScenePreset().Name("Basic").Path("Asset/Basic/basic/scene_v3.xml").EmissionBoost(1E4f),

	// CornellBox
	ScenePreset().Name("CornellBox").Path("Asset/Comparison/benedikt-bitterli/cornell-box/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("CornellBoxSphere").Path("Asset/Comparison/benedikt-bitterli/cornell-box-sphere/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("CornellBoxDielectric").Path("Asset/Comparison/benedikt-bitterli/cornell-box-dielectric/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("CornellBoxTeapot").Path("Asset/Comparison/benedikt-bitterli/cornell-box-teapot/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("CornellBoxMonkey").Path("Asset/Comparison/benedikt-bitterli/cornell-box-monkey/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("CornellBoxDragon").Path("Asset/Comparison/benedikt-bitterli/cornell-box-dragon/scene_v3.xml").EmissionBoost(1E4f).DensityBoost(150.0f).CameraAnimationPath("Asset/Comparison/benedikt-bitterli/cornell-box-dragon/camera_animation.gltf"),
	ScenePreset().Name("CornellBoxStanfordDragon").Path("Asset/Comparison/benedikt-bitterli/cornell-box-stanford-dragon/scene.xml").EmissionBoost(1E4f).DensityBoost(150.0f),
	ScenePreset().Name("CornellBoxVDB").Path("Asset/Comparison/benedikt-bitterli/cornell-box-vdb/scene_v3.xml").EmissionBoost(1E4f).DensityBoost(10.0f),
	ScenePreset().Name("CornellBoxLSS").Path("Asset/Comparison/benedikt-bitterli/cornell-box-lss/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("CornellBoxSphereSurface").Path("Asset/Comparison/benedikt-bitterli/cornell-box-spheresurface/scene_v3.xml").EmissionBoost(1E4f),

	// MIS
	ScenePreset().Name("VeachMIS").Path("Asset/Comparison/benedikt-bitterli/veach-mis/scene_ggx_v3.xml").EmissionBoost(1E4f),

	// RIS and ReSTIR
	ScenePreset().Name("VeachMISManyLight").Path("Asset/Comparison/benedikt-bitterli/veach-mis-manylight/scene_ggx_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("ReSTIRBiasTemporal").Path("Asset/Test/restir-bias-temporal/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("ReSTIRBiasSpatialSupport").Path("Asset/Test/restir-bias-spatial-support/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("Arcade").Path("Asset/Comparison/RTXDI-Assets/Arcade/Arcade.gltf").CameraPosition(glm::vec4(-1.658f, 1.577f, 1.69f, 0.0f)).CameraDirection(glm::vec4(-0.9645f, 1.2672f, 1.0396f, 0.0f) - glm::vec4(-1.658f, 1.577f, 1.69f, 0.0f)).EmissionBoost(1E6f),

	// Complex scenes
	ScenePreset().Name("LivingRoom2").Path("Asset/Comparison/benedikt-bitterli/living-room-2/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("VeachAjar").Path("Asset/Comparison/benedikt-bitterli/veach-ajar/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("VeachBidir").Path("Asset/Comparison/benedikt-bitterli/veach-bidir/scene_v3.xml").EmissionBoost(1E4f),
	ScenePreset().Name("Sponza").Path("Asset/glTF-Sample-Assets/Sponza/glTF/Sponza.gltf").CameraPosition(glm::vec4(5.401f, 3.615f, -1.425f, 0.0f)).CameraDirection(glm::vec4(-0.969f, 0.033f, 0.246f, 0.0f)).EmissionBoost(1E6f).ConstantColor(glm::vec4(1.0f)),
	ScenePreset().Name("PicaPica").Path("Asset/Sketchfab/pica-pica-mini-diorama-01/scene.gltf").CameraPosition(glm::vec4(-20.588f, 2.453f, 13.020f, 0.0f)).CameraDirection(glm::vec4(0.983f, -0.168f, 0.071f, 0.0f)).EmissionBoost(1E6f).ConstantColor(glm::vec4(0.1f)),
	ScenePreset().Name("Bistro").Path("Asset/Comparison/RTXDI-Assets/bistro/bistro.gltf").CameraPosition(glm::vec4(-20.588f, 2.453f, 13.020f, 0.0f)).CameraDirection(glm::vec4(0.983f, -0.168f, 0.071f, 0.0f)).EmissionBoost(1E6f),

	// Atmosphere
	ScenePreset().Name("Bruneton17").Path("Asset/primitives/sphere.obj").CameraPosition(glm::vec4(0.0f, 0.0f, 9.0f, 0.0f)).CameraDirection(glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)).Transform(glm::translate(glm::vec3(0.0f, 1.0f, 0.0f))).Atmosphere(AtmosphereMode::Bruneton17),
	ScenePreset().Name("Bruneton17_Artifact_Mu").Path("Asset/primitives/sphere.obj").CameraPosition(glm::vec4(0.0f, 80.0f, 150.0f, 0.0f)).CameraDirection(glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)).Transform(glm::scale(glm::vec3(100.0f, 100.0f, 100.0f))).Atmosphere(AtmosphereMode::Bruneton17),
	ScenePreset().Name("Hillaire20").CameraPosition(glm::vec4(0.0f, 0.5, -1.0f, 0.0f)).CameraDirection(glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)).HorizontalFovDegree(98.8514328f).Transform(glm::translate(glm::vec3(0.0f, 1.0f, 0.0f))).SunZenith(glm::pi<float>() / 2.0f - 0.45f).Atmosphere(AtmosphereMode::Hillaire20),

	// IES
	ScenePreset().Name("IES").Path("Asset/IES/007cfb11e343e2f42e3b476be4ab684e/scene_v3.xml"),
};

int ScenePreset::sCurrentIndex = sFindIndex("VeachMISManyLight");
int ScenePreset::sPreviousIndex = ScenePreset::sCurrentIndex;

void gLoadCamera()
{
	auto& preset = ScenePreset::sCurrent();

	gConstants.CameraPosition() = preset.mCameraPosition;
	gConstants.CameraFront() = preset.mCameraDirection;
	gConstants.mEmissionBoost = preset.mEmissionBoost;
	gConstants.mDensityBoost = preset.mDensityBoost;
	gCameraSettings.mHorizontalFovDegree = preset.mHorizontalFovDegree;

	if (gScene.GetSceneContent().mCameraTransform.has_value())
	{
		gConstants.CameraPosition() = gScene.GetSceneContent().mCameraTransform.value()[3];
		gConstants.CameraFront() = gScene.GetSceneContent().mCameraTransform.value()[2];
	}

	gConstants.CameraFront() = glm::normalize(gConstants.CameraFront());
	gConstants.CameraUp() = float4(0, 1, 0, 0);
	gConstants.CameraLeft() = float4(glm::cross(float3(gConstants.CameraUp()), float3(gConstants.CameraFront())), 0.0f);

	if (gScene.GetSceneContent().mFov.has_value())
		gCameraSettings.mHorizontalFovDegree = gScene.GetSceneContent().mFov.value();
}

bool Scene::LoadDummy(SceneContent& ioSceneContent)
{
	ioSceneContent = SceneContent();

	ioSceneContent.mIndices.push_back(0);
	ioSceneContent.mIndices.push_back(0);
	ioSceneContent.mIndices.push_back(0);

	ioSceneContent.mVertices.push_back({ 0, 0, 0 });
	ioSceneContent.mNormals.push_back({ 0, 0, 0 });
	ioSceneContent.mUVs.push_back({ 0, 0 });

	InstanceInfo instance_info = {};
	InstanceData instance_data = {};
	FillDummyMaterial(instance_info, instance_data);

	instance_info.mName = "DummyInstance";
	ioSceneContent.mInstanceInfos.push_back(instance_info);

	instance_data.mTransform = glm::mat4(1);
	instance_data.mInverseTranspose = glm::mat4(1);
	instance_data.mVertexOffset = 0;
	instance_data.mVertexCount = 1;
	instance_data.mVertexOffset = 0;
	instance_data.mIndexCount = 3;
	ioSceneContent.mInstanceDatas.push_back(instance_data);
	ioSceneContent.mBSDFs.insert(instance_data.mBSDF);

	return true;
}

bool Scene::LoadObj(const std::string& inFilename, const glm::mat4x4& inTransform, bool inFlipV, SceneContent& ioSceneContent)
{
	tinyobj::ObjReader reader;
	if (!reader.ParseFromFile(inFilename))
		return false;

	if (!reader.Warning().empty())
		gTrace(reader.Warning().c_str());

	if (!reader.Error().empty())
		gTrace(reader.Error().c_str());

	// Fetch indices, attributes
	gAssert(reader.GetShapes().size() == 1);
	bool has_normal = false;
	bool has_uv = false;
	uint32_t index = 0;
	for (auto&& shape : reader.GetShapes())
	{
		has_normal = reader.GetAttrib().normals.size() > 0;
		has_uv = reader.GetAttrib().texcoords.size() > 0;

		bool vertex_only = !has_normal && !has_uv;

		uint32_t index_offset = static_cast<uint32_t>(ioSceneContent.mIndices.size());
		uint32_t vertex_offset = static_cast<uint32_t>(ioSceneContent.mVertices.size());
		
		uint32_t index_count = static_cast<uint32_t>(shape.mesh.num_face_vertices.size()) * kVertexCountPerTriangle;
		ioSceneContent.mIndices.reserve(ioSceneContent.mIndices.size() + index_count);

		// [NOTE] Not trivial to de-duplication. Need to use vertex_index/normal_index/texcoord_index as key
		// Only try to reduce vertex_count if vertex_only
		uint32_t vertex_count = 0;
		if (!vertex_only)
		{
			// Add new vertex for each index
			vertex_count = index_count;
			ioSceneContent.mVertices.reserve(ioSceneContent.mVertices.size() + vertex_count);
			ioSceneContent.mNormals.reserve(ioSceneContent.mNormals.size() + vertex_count);
			ioSceneContent.mUVs.reserve(ioSceneContent.mUVs.size() + vertex_count);

			for (size_t face_index = 0; face_index < shape.mesh.num_face_vertices.size(); face_index++)
			{
				assert(shape.mesh.num_face_vertices[face_index] == kVertexCountPerTriangle);
				for (size_t face_vertex_index = 0; face_vertex_index < kVertexCountPerTriangle; face_vertex_index++)
				{
					tinyobj::index_t idx = shape.mesh.indices[face_index * kVertexCountPerTriangle + face_vertex_index];
					ioSceneContent.mIndices.push_back(static_cast<IndexType>(index++));

					ioSceneContent.mVertices.push_back(VertexType(
						reader.GetAttrib().vertices[3 * idx.vertex_index + 0],
						reader.GetAttrib().vertices[3 * idx.vertex_index + 1],
						reader.GetAttrib().vertices[3 * idx.vertex_index + 2]
					));

					if (idx.normal_index == -1)
					{
						// Dummy normal if not available
						gAssert(!has_normal);
						ioSceneContent.mNormals.push_back(NormalType(0, 0, 0));
					}
					else
					{
						ioSceneContent.mNormals.push_back(NormalType(
							reader.GetAttrib().normals[3 * idx.normal_index + 0],
							reader.GetAttrib().normals[3 * idx.normal_index + 1],
							reader.GetAttrib().normals[3 * idx.normal_index + 2]
						));
					}

					if (idx.texcoord_index == -1)
					{
						// Dummy uv if not available
						gAssert(!has_uv);
						ioSceneContent.mUVs.push_back(UVType(0, 0));
					}
					else
					{
						ioSceneContent.mUVs.push_back(UVType(
							reader.GetAttrib().texcoords[2 * idx.texcoord_index + 0],
							inFlipV ? 1.0f - reader.GetAttrib().texcoords[2 * idx.texcoord_index + 1] : reader.GetAttrib().texcoords[2 * idx.texcoord_index + 1]
						));
					}
				}
			}
		}
		else
		{
			// Only vertex (position) is available, no need to duplicate vertex
			vertex_count = static_cast<uint32_t>(reader.GetAttrib().vertices.size() / 3); // 3 as xyz
			ioSceneContent.mVertices.reserve(ioSceneContent.mVertices.size() + vertex_count);
			ioSceneContent.mNormals.reserve(ioSceneContent.mNormals.size() + vertex_count);
			ioSceneContent.mUVs.reserve(ioSceneContent.mUVs.size() + vertex_count);

			for (size_t vertex_index = 0; vertex_index < vertex_count; vertex_index++)
			{
				ioSceneContent.mVertices.push_back(VertexType(
					reader.GetAttrib().vertices[3 * vertex_index + 0],
					reader.GetAttrib().vertices[3 * vertex_index + 1],
					reader.GetAttrib().vertices[3 * vertex_index + 2]
				));

				ioSceneContent.mNormals.push_back({});
				ioSceneContent.mUVs.push_back({});
			}

			for (size_t face_index = 0; face_index < shape.mesh.num_face_vertices.size(); face_index++)
			{
				assert(shape.mesh.num_face_vertices[face_index] == kVertexCountPerTriangle);
				for (size_t face_vertex_index = 0; face_vertex_index < kVertexCountPerTriangle; face_vertex_index++)
				{
					tinyobj::index_t idx = shape.mesh.indices[face_index * kVertexCountPerTriangle + face_vertex_index];
					ioSceneContent.mIndices.push_back(static_cast<IndexType>(idx.vertex_index));
				}
			}
		}

		InstanceInfo instance_info = {};
		InstanceData instance_data = {};
		instance_info.mName = shape.name;
		if (shape.mesh.material_ids.size() == 0 || shape.mesh.material_ids[0] == -1)
		{
			FillDummyMaterial(instance_info, instance_data);
		}
		else
		{
			const tinyobj::material_t& material = reader.GetMaterials()[shape.mesh.material_ids[0]];
			instance_info.mMaterial.mMaterialName = material.name;

			BSDF type = BSDF::Unsupported;
			switch (material.illum)
			{
			case 0: [[fallthrough]];
			case 1: type = BSDF::Diffuse; break;
			case 2: type = BSDF::RoughConductor; break;
			default: break;
			}
			instance_data.mBSDF = type;
			instance_data.mAlbedo = glm::vec3(material.diffuse[0], material.diffuse[1], material.diffuse[2]);
			instance_data.mOpacity = 1.0f;
			instance_data.mEmission = glm::vec3(material.emission[0], material.emission[1], material.emission[2]);
			instance_data.mRoughnessAlpha = material.roughness; // To match Mitsuba2 and PBRT (remaproughness = false)
			instance_data.mReflectance = glm::vec3(material.specular[0], material.specular[1], material.specular[2]);
			instance_data.mSpecularTransmittance = glm::vec3(material.transmittance[0], material.transmittance[1], material.transmittance[2]);
		}
		{
			instance_data.mFlags.mTwoSided = false;
			instance_data.mFlags.mNormal = has_normal;
			instance_data.mFlags.mUV = has_uv;
		}

		glm::vec3 translation;
		glm::vec3 skew;
		glm::vec4 perspective;
		glm::quat rotation;
		glm::vec3 scale;
		glm::decompose(inTransform, scale, rotation, translation, skew, perspective);
		instance_info.mDecomposedScale = scale;

		ioSceneContent.mInstanceInfos.push_back(instance_info);

		instance_data.mTransform = inTransform;
		instance_data.mInverseTranspose = glm::transpose(glm::inverse(inTransform)); // [TODO] use adjugate transpose
		instance_data.mVertexOffset = vertex_offset;
		instance_data.mVertexCount = vertex_count;
		instance_data.mIndexOffset = index_offset;
		instance_data.mIndexCount = index_count;
		ioSceneContent.mInstanceDatas.push_back(instance_data);
		ioSceneContent.mBSDFs.insert(instance_data.mBSDF);
	}

	return true;
}

bool Scene::LoadMitsuba(const std::string& inFilename, SceneContent& ioSceneContent)
{
	static auto get_first_child_element_by_lambda = [](tinyxml2::XMLElement* inElement, const char* inName, const auto&& inLambda)
		{
			tinyxml2::XMLElement* child = inElement->FirstChildElement(inName);
			while (child != nullptr)
			{
				if (inLambda(child))
					return child;
				child = child->NextSiblingElement(inName);
			}
			return (tinyxml2::XMLElement*)nullptr;
		};

	static auto get_first_child_element_by_name_attribute = [](tinyxml2::XMLElement* inElement, const char* inNameAttribute)
		{
			tinyxml2::XMLElement* child = inElement->FirstChildElement();
			while (child != nullptr)
			{
				std::string_view name = child->Attribute("name");
				if (name == inNameAttribute)
					return child;

				child = child->NextSiblingElement();
			}

			return (tinyxml2::XMLElement*)nullptr;
		};

	static auto get_child_type = [](tinyxml2::XMLElement* inElement, const char* inName)
		{
			tinyxml2::XMLElement* child = get_first_child_element_by_name_attribute(inElement, inName);
			if (child == nullptr)
				return std::string_view(); // Treat no found the same as attribute with empty string to simplify parsing

			return std::string_view(child->Name());
		};

	static auto get_child_value = [](tinyxml2::XMLElement* inElement, const char* inName)
		{
			tinyxml2::XMLElement* child = get_first_child_element_by_name_attribute(inElement, inName);
			if (child == nullptr)
				return std::string_view(); // Treat no found the same as attribute with empty string to simplify parsing

			return std::string_view(child->Attribute("value"));
		};

	static auto get_child_texture = [](tinyxml2::XMLElement* inElement, const char* inName)
		{
			tinyxml2::XMLElement* child = get_first_child_element_by_name_attribute(inElement, inName);
			if (child == nullptr)
				return std::string_view();

			return get_child_value(child, "filename");
		};

	static auto get_child_sampler = [](tinyxml2::XMLElement* inElement, const char* inName)
		{
			tinyxml2::XMLElement* child = get_first_child_element_by_name_attribute(inElement, inName);
			if (child == nullptr)
				return std::string_view();

			return get_child_value(child, "filter_type");
		};

	static auto null_to_empty = [](const char* str)
		{
			if (str == nullptr)
				return "";

			return str;
		};

	static auto load_transform = []<typename Scalar = float>(tinyxml2::XMLElement* inTransform, glm::mat3* outNativeNormal = nullptr)
		{
			using Vector = glm::vec<3, Scalar, glm::defaultp>;
			using Matrix = glm::mat<4, 4, Scalar, glm::defaultp>;
			using LegacyPrecision = std::is_same<Scalar, float>;

			auto read_number = [](const char* inValue, Scalar& out)
				{
					if constexpr (LegacyPrecision::value)
						gFromString(inValue, out);
					else if (inValue)
						std::sscanf(inValue, "%lf", &out);
				};

			auto parse_vector = [](const char* inValue, Scalar inDefault, bool inAllowScalar)
				{
					Vector value(inDefault);
					if (inValue == nullptr)
						return value;

					Vector parsed(inDefault);
					constexpr const char* comma = LegacyPrecision::value ? "%f,%f,%f" : "%lf,%lf,%lf";
					constexpr const char* space = LegacyPrecision::value ? "%f %f %f" : "%lf %lf %lf";
					int received = std::sscanf(inValue, comma, &parsed.x, &parsed.y, &parsed.z);
					if (received != 3)
					{
						Vector whitespace_parsed(inDefault);
						int whitespace_received = std::sscanf(inValue, space, &whitespace_parsed.x, &whitespace_parsed.y, &whitespace_parsed.z);
						if (whitespace_received > received)
						{
							received = whitespace_received;
							parsed = whitespace_parsed;
						}
					}

					if (received == 1 && inAllowScalar)
						return Vector(parsed.x);

					if constexpr (LegacyPrecision::value)
						gAssert(received == 3);
					return received == 3 ? parsed : value;
				};

			auto load_vector = [&parse_vector, &read_number](tinyxml2::XMLElement* inElement, Scalar inDefault)
				{
					Vector value(inDefault);
					if (const char* value_attribute = inElement->Attribute("value"))
					{
						if constexpr (LegacyPrecision::value)
							gAssert(inElement->Attribute("x") == nullptr);
						if constexpr (LegacyPrecision::value)
							gAssert(inElement->Attribute("y") == nullptr);
						if constexpr (LegacyPrecision::value)
							gAssert(inElement->Attribute("z") == nullptr);
						return parse_vector(value_attribute, inDefault, true);
					}

					read_number(inElement->Attribute("x"), value.x);
					read_number(inElement->Attribute("y"), value.y);
					read_number(inElement->Attribute("z"), value.z);
					return value;
				};

			Matrix matrix(1);
			glm::dmat3 normal_transform(1);
			for (tinyxml2::XMLElement* operation = inTransform->FirstChildElement(); operation != nullptr; operation = operation->NextSiblingElement())
			{
				std::string_view operation_name = operation->Name();
				Matrix operation_matrix(1);
				if (operation_name == "matrix")
				{
					if constexpr (LegacyPrecision::value)
						gFromString(operation->Attribute("value"), operation_matrix);
					else
					{
						std::istringstream values(operation->Attribute("value") ? operation->Attribute("value") : "");
						for (int row = 0; row < 4; ++row)
							for (int column = 0; column < 4; ++column)
								values >> operation_matrix[column][row];
						if (!values)
							continue;
					}
				}
				else if (operation_name == "scale")
					operation_matrix = glm::scale(Matrix(1), load_vector(operation, Scalar(1)));
				else if (operation_name == "translate")
					operation_matrix = glm::translate(Matrix(1), load_vector(operation, Scalar(0)));
				else if (operation_name == "rotate")
				{
					const Vector axis = load_vector(operation, Scalar(0));
					const char* angle_attribute = operation->Attribute("angle");
					if constexpr (LegacyPrecision::value)
						gAssert(angle_attribute != nullptr);
					Scalar angle = 0;
					read_number(angle_attribute, angle);

					if constexpr (LegacyPrecision::value)
						gAssert(glm::dot(axis, axis) > 0);
					if (!(glm::dot(axis, axis) > 0))
						continue;
					operation_matrix = glm::rotate(Matrix(1), glm::radians(angle), axis);
				}
				else if (operation_name == "lookat")
				{
					const char* origin_attribute = operation->Attribute("origin");
					const char* target_attribute = operation->Attribute("target");
					if constexpr (LegacyPrecision::value)
						gAssert(origin_attribute != nullptr);
					if constexpr (LegacyPrecision::value)
						gAssert(target_attribute != nullptr);
					if (origin_attribute == nullptr || target_attribute == nullptr)
						continue;

					const Vector origin = parse_vector(origin_attribute, Scalar(0), false);
					const Vector target = parse_vector(target_attribute, Scalar(0), false);
					Vector direction = target - origin;
					if constexpr (LegacyPrecision::value)
						gAssert(glm::dot(direction, direction) > 0);
					if (glm::dot(direction, direction) == 0)
						continue;
					direction = glm::normalize(direction);

					Vector up = parse_vector(operation->Attribute("up"), Scalar(0), false);
					if (glm::dot(up, up) == 0)
					{
						const Scalar sign = direction.z >= 0 ? Scalar(1) : Scalar(-1);
						const Scalar a = -Scalar(1) / (sign + direction.z);
						const Scalar b = direction.x * direction.y * a;
						up = Vector(Scalar(1) + sign * direction.x * direction.x * a, sign * b, -sign * direction.x);
					}

					Vector left = glm::cross(up, direction);
					if constexpr (LegacyPrecision::value)
						gAssert(glm::dot(left, left) > 0);
					if (glm::dot(left, left) == 0)
						continue;
					left = glm::normalize(left);
					const Vector corrected_up = glm::cross(direction, left);
					using Column = typename Matrix::col_type;
					operation_matrix = Matrix(Column(left, 0), Column(corrected_up, 0), Column(direction, 0), Column(origin, 1));
				}
				else
				{
					if constexpr (LegacyPrecision::value)
						gAssert(false);
					continue;
				}
				matrix = operation_matrix * matrix;

				if constexpr (!LegacyPrecision::value)
				{
					if (outNativeNormal)
					{
						glm::dmat3 operation_normal(operation_matrix);
						if (operation_name == "matrix")
						{
							const auto cross = [](const glm::dvec3& a, const glm::dvec3& b)
							{
								return glm::dvec3(std::fma(a.y, b.z, -a.z * b.y),
									std::fma(a.z, b.x, -a.x * b.z), std::fma(a.x, b.y, -a.y * b.x));
							};
							const glm::dvec3 x(operation_matrix[0]), y(operation_matrix[1]), z(operation_matrix[2]);
							const glm::dvec3 cx = cross(y, z);
							const double determinant = std::fma(x.z, cx.z, std::fma(x.y, cx.y, x.x * cx.x));
							if (determinant == 0.0 || !std::isfinite(determinant))
								continue;
							const double inverse_determinant = 1.0 / determinant;
							operation_normal = glm::dmat3(cx * inverse_determinant,
								cross(z, x) * inverse_determinant, cross(x, y) * inverse_determinant);
						}
						else if (operation_name == "scale")
						{
							const glm::dvec3 scale(operation_matrix[0][0], operation_matrix[1][1], operation_matrix[2][2]);
							if (scale.x == 0.0 || scale.y == 0.0 || scale.z == 0.0)
								continue;
							operation_normal[0][0] = 1.0 / scale.x;
							operation_normal[1][1] = 1.0 / scale.y;
							operation_normal[2][2] = 1.0 / scale.z;
						}

						// The XML parser composes double transforms, including their
						// inverse transpose, from a positive-zero identity.
						glm::dmat3 composed(0);
						for (int column = 0; column < 3; ++column)
							for (int row = 0; row < 3; ++row)
								for (int k = 0; k < 3; ++k)
									composed[column][row] = std::fma(operation_normal[k][row], normal_transform[column][k], composed[column][row]);
						normal_transform = composed;
					}
				}
			}

			if constexpr (!LegacyPrecision::value)
				if (outNativeNormal)
					*outNativeNormal = glm::mat3(normal_transform);
			return matrix;
		};

	tinyxml2::XMLDocument doc;
	doc.LoadFile(inFilename.c_str());

	tinyxml2::XMLElement* scene = doc.FirstChildElement("scene");

	struct BSDFInstance
	{
		InstanceInfo::Material mMaterial;
		InstanceData mInstanceData;
	};

	struct ShapegroupInstance
	{
		int mLSSVertexCount = 0;
		int mLSSVertexOffset = 0;

		int mLSSIndexCount = 0;
		int mLSSIndexOffset = 0;

		int mLSSRadiusCount = 0;
		int mLSSRadiusOffset = 0;

		std::string_view mBSDFID;
		GeometryType mGeometryType = GeometryType::LSS;
	};

	std::unordered_map<std::string_view, BSDFInstance> bsdf_id_to_instance;
	std::unordered_map<std::string_view, ShapegroupInstance> shapegroup_id_to_instance;
	tinyxml2::XMLElement* bsdf = scene->FirstChildElement("bsdf");
	while (bsdf != nullptr) // loop to handle nested bsdf
	{
		BSDFInstance bsdf_instance;

		const char* id = bsdf->Attribute("id");

		tinyxml2::XMLElement* local_bsdf = bsdf;
		std::string_view local_type = bsdf->Attribute("type");

		auto process_twosided = [&]()
		{
			if (local_type == "twosided")
			{
				bsdf_instance.mInstanceData.mFlags.mTwoSided = true;

				local_bsdf = local_bsdf->FirstChildElement("bsdf");
				local_type = local_bsdf->Attribute("type");

				return true;
			}

			return false;
		};

		auto process_mask = [&]()
		{
			if (local_type == "mask")
			{
				std::string_view opacity = get_child_value(local_bsdf, "opacity");
				gFromString(opacity.data(), bsdf_instance.mInstanceData.mOpacity);

				// Could be texture

				local_bsdf = local_bsdf->FirstChildElement("bsdf");
				local_type = local_bsdf->Attribute("type");

				return true;
			}

			return false;
		};

		auto process_bumpmap = [&]()
		{
			if (local_type == "bumpmap")
			{
				std::filesystem::path path = inFilename;
				path.replace_filename(std::filesystem::path(get_child_texture(local_bsdf, "map")));
				bsdf_instance.mMaterial.mNormalTexture = { .mPath = path };

				local_bsdf = local_bsdf->FirstChildElement("bsdf");
				local_type = local_bsdf->Attribute("type");

				gAssert(id == nullptr);
				id = local_bsdf->Attribute("id");

				return true;
			}

			return false;
		};

		while (true)
		{
			// Process adapters
			bool changed = false;
			changed |= process_twosided();
			changed |= process_mask();
			changed |= process_bumpmap();
			if (!changed)
				break;
		}

		auto load_diffuse_reflectance = [&]() { gFromString(get_child_value(local_bsdf, "reflectance").data(), bsdf_instance.mInstanceData.mAlbedo); };
		auto load_specular_reflectance = [&]() { gFromString(get_child_value(local_bsdf, "specular_reflectance").data(), bsdf_instance.mInstanceData.mReflectance); };
		auto load_specular_transmittance = [&]() { gFromString(get_child_value(local_bsdf, "specular_transmittance").data(), bsdf_instance.mInstanceData.mSpecularTransmittance); };
		auto load_eta = [&]() { gFromString(get_child_value(local_bsdf, "eta").data(), bsdf_instance.mInstanceData.mEta); };
		auto load_k = [&]() { gFromString(get_child_value(local_bsdf, "k").data(), bsdf_instance.mInstanceData.mK); };
		// [TODO] Support anisotropy
		auto load_alpha = [&]() { gFromString(get_child_value(local_bsdf, "alpha").data(), bsdf_instance.mInstanceData.mRoughnessAlpha); };

		if (local_type == "diffuse")
		{
			bsdf_instance.mInstanceData.mBSDF = BSDF::Diffuse;

			std::string_view reflectance = get_child_texture(local_bsdf, "reflectance");
			std::string_view sampler = get_child_sampler(local_bsdf, "reflectance");

			std::filesystem::path path = inFilename;
			path.replace_filename(std::filesystem::path(reflectance));

			if (reflectance.empty())
				load_diffuse_reflectance();
			else
			{
				bsdf_instance.mMaterial.mAlbedoTexture = { .mPath = path, .mPointSampler = sampler == "nearest" };
				bsdf_instance.mInstanceData.mAlbedo = glm::vec3(1.0f);
			}
		}
		else if (local_type == "roughconductor")
		{
			bsdf_instance.mInstanceData.mBSDF = BSDF::RoughConductor;

			// [TODO] Support beckmann
			// [TODO] Support sample_visible
			// Treat as ggx for now
			// gAssert(std::string_view(get_child_value(local_bsdf, "distribution")) == "ggx");
			
			load_alpha();

			load_eta();
			load_k();
			
			std::string_view specular_reflectance = get_child_texture(local_bsdf, "specular_reflectance");
			std::string_view sampler = get_child_sampler(local_bsdf, "specular_reflectance");

			std::filesystem::path path = inFilename;
			path.replace_filename(std::filesystem::path(specular_reflectance));

			if (specular_reflectance.empty())
				load_specular_reflectance();
			else
			{
				bsdf_instance.mMaterial.mReflectanceTexture = { .mPath = path, .mPointSampler = sampler == "nearest" };
				bsdf_instance.mInstanceData.mReflectance = glm::vec3(1.0f);
			}
		}
		else if (local_type == "dielectric")
		{
			bsdf_instance.mInstanceData.mBSDF = BSDF::Dielectric;

			float int_ior = 1.0f;
			gFromString(get_child_value(local_bsdf, "int_ior").data(), int_ior);
			float ext_ior = 1.0f;
			gFromString(get_child_value(local_bsdf, "ext_ior").data(), ext_ior);
			bsdf_instance.mInstanceData.mEta = float3(int_ior / ext_ior);

			load_specular_transmittance();
			load_specular_reflectance();
		}
		else if (local_type == "thindielectric")
		{
			bsdf_instance.mInstanceData.mBSDF = BSDF::ThinDielectric;

			float int_ior = 1.0f;
			gFromString(get_child_value(local_bsdf, "int_ior").data(), int_ior);
			float ext_ior = 1.0f;
			gFromString(get_child_value(local_bsdf, "ext_ior").data(), ext_ior);
			bsdf_instance.mInstanceData.mEta = float3(int_ior / ext_ior);

			load_specular_transmittance();
			load_specular_reflectance();
		}
		else if (local_type == "roughdielectric")
		{
			bsdf_instance.mInstanceData.mBSDF = BSDF::RoughDielectric;

			float int_ior = 1.0f;
			gFromString(get_child_value(local_bsdf, "int_ior").data(), int_ior);
			float ext_ior = 1.0f;
			gFromString(get_child_value(local_bsdf, "ext_ior").data(), ext_ior);
			bsdf_instance.mInstanceData.mEta = float3(int_ior / ext_ior);

			load_specular_transmittance();
			load_specular_reflectance();

			// [TODO] Support beckmann
			// [TODO] Support sample_visible
			gAssert(std::string_view(get_child_value(local_bsdf, "distribution")) == "ggx"); // [TODO] Support beckmann?
			load_alpha();
		}
		else
		{
			bsdf_instance.mInstanceData.mBSDF = BSDF::Unsupported;
			bsdf_instance.mInstanceData.mAlbedo = glm::vec3(0.5f);
		}

		gAssert(id != nullptr);
		bsdf_instance.mMaterial.mMaterialName = id;
		bsdf_id_to_instance[id] = bsdf_instance;

		bsdf = bsdf->NextSiblingElement("bsdf");
	}

	for (tinyxml2::XMLElement* shape = scene->FirstChildElement("shape"); shape != nullptr; shape = shape->NextSiblingElement("shape"))
	{
		std::string_view type = null_to_empty(shape->Attribute("type"));
		std::string_view id = null_to_empty(shape->Attribute("id"));

		SceneContent* primitive = nullptr;
		SceneContent loaded_primitive;
		bool is_instance_lss = false;
		if (type == "cube")
		{
			primitive = &mPrimitives.mCube;
			id = id.empty() ? "cube" : id;
		}
		else if (type == "rectangle")
		{
			primitive = &mPrimitives.mRectangle;
			id = id.empty() ? "rectangle" : id;
		}
		else if (type == "sphere")
		{
			primitive = &mPrimitives.mSphere;
			id = id.empty() ? "sphere" : id;
		}
		else if (type == "cylinder")
		{
			primitive = &mPrimitives.mCylinder;
			id = id.empty() ? "cylinder" : id;
		}
		else if (type == "obj")
		{
			std::filesystem::path path = inFilename;
			path.replace_filename(std::filesystem::path(get_child_value(shape, "filename")));
			// Note that mitsuba apply flip_tex_coords on .obj by default
			// See flip_tex_coords https://mitsuba.readthedocs.io/en/stable/src/generated/plugins_shapes.html#wavefront-obj-mesh-loader-obj
			LoadObj(path.string(), glm::mat4x4(1.0f), true, loaded_primitive);
			primitive = &loaded_primitive;
			id = id.empty() ? "obj" : id;
		}
		else if (type == "shapegroup")
		{
			// Only support shapegroup for LSS
			if (!gNVAPI.mLinearSweptSpheresSupported)
				continue;

			bool is_shapegroup_lss = id.starts_with("[LSS]");
			bool is_shapegroup_sphere = id.starts_with("[Sphere]");
			bool is_shapegroup_sphere_surface = id.starts_with("[SphereSurface]");

			if (!is_shapegroup_lss && !is_shapegroup_sphere && !is_shapegroup_sphere_surface)
				continue;

			int lss_vertex_offset = (int)ioSceneContent.mLSSVertices.size();
			int lss_index_offset = (int)ioSceneContent.mLSSIndices.size();
			int lss_radius_offset = (int)ioSceneContent.mLSSRadii.size();

			ShapegroupInstance shapegroup_instance =
			{
				.mLSSVertexOffset = lss_vertex_offset,
				.mLSSIndexOffset = lss_index_offset,
				.mLSSRadiusOffset = lss_radius_offset,
				.mGeometryType = is_shapegroup_lss ? GeometryType::LSS : GeometryType::Sphere
			};

			int lss_vertex_index = 0;
			if (is_shapegroup_sphere_surface)
			{
				tinyxml2::XMLElement* sphere_surface = shape->FirstChildElement("shape");
				gAssert(std::string_view(sphere_surface->Attribute("type")) == "rectangle");

				// For first vertex (shape), get material
				tinyxml2::XMLElement* ref = sphere_surface->FirstChildElement("ref");
				std::string_view bsdf_id = ref->Attribute("id");
				shapegroup_instance.mBSDFID = bsdf_id;

				int fill_count_x = std::max(2, gNVAPI.mSphereSurfaceFillCountX);
				int fill_count = fill_count_x * fill_count_x;

				float radius = gNVAPI.mSphereSurfaceFillRadius;
				if (radius < 0.0f)
					radius = 1.0f / (fill_count_x - 1);

				ioSceneContent.mLSSVertices.resize(lss_vertex_offset + fill_count);
				ioSceneContent.mLSSIndices.resize(lss_index_offset + fill_count);
				ioSceneContent.mLSSRadii.resize(lss_radius_offset + fill_count, radius);

				bool random = gNVAPI.mSphereSurfaceRandom;
				std::random_device device;
				std::mt19937 engine(device());
				std::uniform_real_distribution<float> distribution(-1.0f, 1.0f);

				for (int i = 0; i < fill_count; i++)
				{
					int row = i % fill_count_x;
					int col = i / fill_count_x;

					float u = 0; 
					float v = 0; 

					if (random)
					{
						u = distribution(engine);
						v = distribution(engine);
					}
					else
					{
						// Grid
						u = (row * 2.0f) / (fill_count_x - 1) - 1.0f;
						v = (col * 2.0f) / (fill_count_x - 1) - 1.0f;
					}

					ioSceneContent.mLSSVertices[lss_vertex_offset + i] = glm::vec3(u, v, 0.0f);
					ioSceneContent.mLSSIndices[lss_index_offset + i] = i;
				}

				lss_vertex_index = fill_count;
			}
			else
			{
				for (tinyxml2::XMLElement* lss_vertex = shape->FirstChildElement("shape"); lss_vertex != nullptr; lss_vertex = lss_vertex->NextSiblingElement("shape"))
				{
					tinyxml2::XMLElement* center_element = lss_vertex->FirstChildElement("point");
					gAssert(center_element != nullptr);
					gAssert(std::string_view(center_element->Attribute("name")) == "center");
					glm::vec3 center = glm::vec3(0.0f);
					gFromString(center_element->Attribute("x"), center[0]);
					gFromString(center_element->Attribute("y"), center[1]);
					gFromString(center_element->Attribute("z"), center[2]);

					tinyxml2::XMLElement* radius_element = lss_vertex->FirstChildElement("float");
					gAssert(radius_element != nullptr);
					gAssert(std::string_view(radius_element->Attribute("name")) == "radius");
					float radius = 0.0f;
					gFromString(radius_element->Attribute("value"), radius);

					ioSceneContent.mLSSVertices.push_back(center);
					ioSceneContent.mLSSRadii.push_back(radius);
					if (lss_vertex_index == 0)
					{
						// For first vertex (shape), get material
						tinyxml2::XMLElement* ref = lss_vertex->FirstChildElement("ref");
						std::string_view bsdf_id = ref->Attribute("id");
						shapegroup_instance.mBSDFID = bsdf_id;
					}
					else if (is_shapegroup_lss)
					{
						// For following vertex, add indices (segments)
						ioSceneContent.mLSSIndices.push_back(static_cast<IndexType>(lss_vertex_index - 1));
						ioSceneContent.mLSSIndices.push_back(static_cast<IndexType>(lss_vertex_index));
					}
					if (is_shapegroup_sphere)
					{
						ioSceneContent.mLSSIndices.push_back(static_cast<IndexType>(lss_vertex_index));
					}

					lss_vertex_index++;
				}
			}

			gAssert(!is_shapegroup_lss || lss_vertex_index >= 2); // At least 2 vertices to form a lss segment

			shapegroup_instance.mLSSVertexCount = lss_vertex_index;
			shapegroup_instance.mLSSIndexCount = is_shapegroup_lss ? (lss_vertex_index - 1) * 2 : lss_vertex_index;
			shapegroup_instance.mLSSRadiusCount = lss_vertex_index;

			shapegroup_id_to_instance[id] = shapegroup_instance;
			continue; // shapegroup does not add instance
		}
		else if (type == "instance")
		{
			// Only support instance for LSS
			if (!gNVAPI.mLinearSweptSpheresSupported)
				continue;

			is_instance_lss = true;
		}
		else
		{
			// other types of shape are not supported
			gAssert(false);
			continue;
		}

		uint32_t vertex_offset = 0;
		uint32_t vertex_count = 0;
		uint32_t index_count = 0;
		uint32_t index_offset = 0;
		const ShapegroupInstance* shapegroup_instance = nullptr;
		bool has_uv = false;
		bool has_normal = false;
		if (primitive != nullptr)
		{
			vertex_offset = static_cast<uint32_t>(ioSceneContent.mVertices.size());
			vertex_count = static_cast<uint32_t>(primitive->mVertices.size());

			index_offset = static_cast<uint32_t>(ioSceneContent.mIndices.size());
			index_count = static_cast<uint32_t>(primitive->mIndices.size());

			for (uint32_t i = 0; i < index_count; i++)
				ioSceneContent.mIndices.push_back(primitive->mIndices[i]);

			gAssert(primitive->mVertices.size() == primitive->mNormals.size());
			gAssert(primitive->mVertices.size() == primitive->mUVs.size());
			std::copy(primitive->mVertices.begin(), primitive->mVertices.end(), std::back_inserter(ioSceneContent.mVertices));
			std::copy(primitive->mNormals.begin(), primitive->mNormals.end(), std::back_inserter(ioSceneContent.mNormals));
			std::copy(primitive->mUVs.begin(), primitive->mUVs.end(), std::back_inserter(ioSceneContent.mUVs));

			gAssert(!primitive->mInstanceDatas.empty());
			has_normal = primitive->mInstanceDatas.front().mFlags.mNormal;
			has_uv = primitive->mInstanceDatas.front().mFlags.mUV;
		}
		else if (is_instance_lss)
		{
			auto ref = shape->FirstChildElement("ref");
			auto shapegroup_id = ref->Attribute("id");
			shapegroup_instance = &shapegroup_id_to_instance[shapegroup_id];
			gAssert(shapegroup_instance != nullptr);
		}
		else
		{
			gAssert(false);
			continue;
		}

		// Transform
		glm::mat4x4 matrix(1.0f);
		glm::mat3 mitsuba_normal_transform(1.0f);
		{
			if (tinyxml2::XMLElement* transform = shape->FirstChildElement("transform"))
			{
				std::string_view transform_name = transform->Attribute("name");
				gAssert(transform_name == "to_world");
				matrix = load_transform(transform);
				if (type == "rectangle" || type == "cube")
					load_transform.operator()<double>(transform, &mitsuba_normal_transform);
			}
			else if (tinyxml2::XMLElement* center_element = shape->FirstChildElement("point"))
			{
				tinyxml2::XMLElement* radius_element = shape->FirstChildElement("float");
				gAssert(std::string_view(radius_element->Attribute("name")) == "radius");
				float radius = 0.0f;
				gFromString(radius_element->Attribute("value"), radius);

				gAssert(std::string_view(center_element->Attribute("name")) == "center");
				glm::vec3 center = glm::vec3(0.0f);
				gFromString(center_element->Attribute("x"), center[0]);
				gFromString(center_element->Attribute("y"), center[1]);
				gFromString(center_element->Attribute("z"), center[2]);

				matrix = glm::translate(matrix, center);
				matrix = glm::scale(matrix, glm::vec3(radius));
			}
		}

		InstanceInfo instance_info = {};
		instance_info.mName = id;

		glm::vec3 translation;
		glm::vec3 skew;
		glm::vec4 perspective;
		glm::quat rotation;
		glm::vec3 scale;
		glm::decompose(matrix, scale, rotation, translation, skew, perspective);
		instance_info.mDecomposedScale = scale;

		// Material
		InstanceData instance_data = {};
		{
			std::string_view bsdf_id;
			if (shapegroup_instance != nullptr)
				bsdf_id = shapegroup_instance->mBSDFID;

			if (bsdf_id.empty())
			{
				tinyxml2::XMLElement* ref = shape->FirstChildElement("ref");
				if (ref != nullptr)
					bsdf_id = ref->Attribute("id");
			}

			auto iter = bsdf_id_to_instance.find(bsdf_id);
			if (iter != bsdf_id_to_instance.end())
			{
				instance_info.mMaterial = iter->second.mMaterial;
				instance_data = iter->second.mInstanceData;
			}
			else
				FillDummyMaterial(instance_info, instance_data);
		}

		// Medium
		if (tinyxml2::XMLElement* medium = shape->FirstChildElement("medium"))
		{
			std::string_view medium_type = medium->Attribute("type");
			gAssert(medium_type == "homogeneous"); // heterogeneous not supported

			instance_data.mMedium = 1;

			if (get_child_type(medium, "albedo") == "float")
			{
				float value = 0;
				gFromString(get_child_value(medium, "albedo").data(), value);
				instance_data.mMediumAlbedo = float3(value);
			}
			else
				gFromString(get_child_value(medium, "albedo").data(), instance_data.mMediumAlbedo);
			if (get_child_type(medium, "sigma_t") == "float")
			{
				float value = 0;
				gFromString(get_child_value(medium, "sigma_t").data(), value);
				instance_data.mMediumSigmaT = float3(value);
			}
			else
				gFromString(get_child_value(medium, "sigma_t").data(), instance_data.mMediumSigmaT);

			instance_data.mMediumPhase = 0.0f; // Mitsuba defaults to isotropic when no phase is specified
			tinyxml2::XMLElement* phase = medium->FirstChildElement("phase");
			if (phase != nullptr)
			{
				std::string_view phase_type = null_to_empty(phase->Attribute("type"));
				if (phase_type == "hg")
				{
					instance_data.mMediumPhase = 0.8f;
					if (tinyxml2::XMLElement* g = get_first_child_element_by_name_attribute(phase, "g"))
					{
						gAssert(std::string_view(g->Name()) == "float");
						gFromString(g->Attribute("value"), instance_data.mMediumPhase);
					}

					gAssert(instance_data.mMediumPhase > -1.0f && instance_data.mMediumPhase < 1.0f);
				}
				else
					gAssert(phase_type == "isotropic");
			}

			if (const char* medium_id_raw = medium->Attribute("id"))
			{
				std::string_view medium_id = medium_id_raw;
				if (medium_id.ends_with(".nvdb"))
				{
					std::filesystem::path path = inFilename;
					path.replace_filename(std::filesystem::path(medium_id));
					instance_info.mMaterial.mNanoVDB = { .mPath = path };
				}
			}
		}

		// Light
		{
			tinyxml2::XMLElement* emitter = shape->FirstChildElement("emitter");
			if (emitter != nullptr)
			{
				std::string_view emitter_type = emitter->Attribute("type");
				gAssert(emitter_type == "area");

				gFromString(get_child_value(emitter, "radiance").data(), instance_data.mEmission);

				instance_data.mBSDF = BSDF::Light;
				instance_data.mLightIndex = static_cast<uint>(ioSceneContent.mLights.size());

				Light light;
				light.mType = LightType::Count;
				if (primitive == &mPrimitives.mSphere)
					light.mType = LightType::Sphere;
				if (primitive == &mPrimitives.mRectangle)
					light.mType = LightType::Rectangle;

				light.mHalfExtends = glm::vec2(scale.x, scale.y);
				light.mInstanceID = static_cast<uint>(ioSceneContent.mInstanceDatas.size());
				light.mPosition = matrix[3];
				light.mTangent = normalize(matrix[0]);
				light.mBitangent = normalize(matrix[1]);
				light.mNormal = normalize(matrix[2]);
				light.mEmission = instance_data.mEmission;
				ioSceneContent.mLights.push_back(light);
			}
		}

		// LSS
		if (shapegroup_instance != nullptr)
		{
			instance_info.mGeometryType = shapegroup_instance->mGeometryType;

			instance_data.mLSSVertexOffset = shapegroup_instance->mLSSVertexOffset;
			instance_data.mLSSVertexCount = shapegroup_instance->mLSSVertexCount;
			instance_data.mLSSIndexOffset = shapegroup_instance->mLSSIndexOffset;
			instance_data.mLSSIndexCount = shapegroup_instance->mLSSIndexCount;
			instance_data.mLSSRadiusOffset = shapegroup_instance->mLSSRadiusOffset;
			instance_data.mLSSRadiusCount = shapegroup_instance->mLSSRadiusCount;
		}

		ioSceneContent.mInstanceInfos.push_back(instance_info);

		instance_data.mFlags.mMitsubaShape = type == "rectangle" ? 1u : type == "cube" ? 2u : type == "sphere" ? 3u : 0u;
		instance_data.mFlags.mMitsubaTwoSided = instance_data.mFlags.mTwoSided;
		if (type == "rectangle" || type == "cube")
		{
			ioSceneContent.mMitsubaNormalTransforms.resize(ioSceneContent.mInstanceDatas.size() + 1, glm::mat3(1));
			ioSceneContent.mMitsubaNormalTransforms.back() = mitsuba_normal_transform;
		}
		instance_data.mFlags.mNormal = has_normal;
		instance_data.mFlags.mUV = has_uv;
		instance_data.mTransform = matrix;
		instance_data.mInverseTranspose = glm::transpose(glm::inverse(matrix));
		instance_data.mVertexOffset = vertex_offset;
		instance_data.mVertexCount = vertex_count;
		instance_data.mIndexOffset = index_offset;
		instance_data.mIndexCount = index_count;
		ioSceneContent.mInstanceDatas.push_back(instance_data);
		ioSceneContent.mBSDFs.insert(instance_data.mBSDF);
	}

	tinyxml2::XMLElement* sensor = scene->FirstChildElement("sensor");
	if (sensor != nullptr)
	{
		tinyxml2::XMLElement* transform = get_first_child_element_by_name_attribute(sensor, "to_world");
		gAssert(transform != nullptr);
		ioSceneContent.mCameraTransform = load_transform(transform);

		float fov = 90.0f;
		gFromString(get_child_value(sensor, "fov").data(), fov);
		ioSceneContent.mFov = fov;
	}

	ioSceneContent.mAtmosphereMode = AtmosphereMode::ConstantColor;

	return true;
}

bool Scene::LoadGLTF(const std::string& inFilename, SceneContent& ioSceneContent)
{
	using namespace tinygltf;
	using namespace glm;

	Model model;
	TinyGLTF loader;
	std::string err;
	std::string warn;
	bool ret = loader.LoadASCIIFromFile(&model, &err, &warn, inFilename);

	if (!warn.empty())
		gTrace(warn.c_str());

	if (!err.empty())
		gTrace(err.c_str());

	if (!ret)
	{
		gTrace("Failed to parse glTF\n");
		return ret;
	}

	std::map<int, SceneContent::InstanceAnimation> animation_by_node;
	for (auto&& animation : model.animations)
	{
		for (auto&& channel : animation.channels)
		{
			SceneContent::InstanceAnimation& instance_animation = animation_by_node[channel.target_node];

			int output							= animation.samplers[channel.sampler].output;
			Accessor& accessor					= model.accessors[output];
			BufferView& buffer_view				= model.bufferViews[accessor.bufferView];

			gAssert(accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT);

			uint8* data							= model.buffers[buffer_view.buffer].data.data() + buffer_view.byteOffset;
			size_t size							= buffer_view.byteLength;
			
			if (channel.target_path == "translation")
			{
				// times accessor, assume animation is baked to each frame, for now
				// int input = animation.samplers[channel.sampler].input;

				gAssert(size == sizeof(glm::vec3) * accessor.count);
				instance_animation.mTranslation.resize(accessor.count);
				memcpy(instance_animation.mTranslation.data(), data, size);
			}
			else if (channel.target_path == "rotation")
			{
				gAssert(size == sizeof(glm::vec4) * accessor.count);
				instance_animation.mRotation.resize(accessor.count);
				memcpy(instance_animation.mRotation.data(), data, size);
			}
			else if (channel.target_path == "scale")
			{
				gAssert(size == sizeof(glm::vec3) * accessor.count);
				instance_animation.mScale.resize(accessor.count);
				memcpy(instance_animation.mScale.data(), data, size);
			}
		}
	}

	auto visit_node = [&](int inNodeIndex, const Node& inNode, std::string& ioName, mat4x4& ioMatrix)
	{
		if (inNode.translation.size() == 3)
			ioMatrix = ioMatrix * translate(vec3((float)inNode.translation[0], (float)inNode.translation[1], (float)inNode.translation[2]));
		if (inNode.rotation.size() == 4)
			ioMatrix = ioMatrix * toMat4(quat((float)inNode.rotation[3], (float)inNode.rotation[0], (float)inNode.rotation[1], (float)inNode.rotation[2]));
		if (inNode.scale.size() == 3)
			ioMatrix = ioMatrix * scale(vec3((float)inNode.scale[0], (float)inNode.scale[1], (float)inNode.scale[2]));

		ioName = std::format("{}.{}", ioName, inNode.name);

		if (inNode.camera != -1)
		{
			auto animation_iter = animation_by_node.find(inNodeIndex);
			if (animation_iter != animation_by_node.end())
			{
				gAssert(!ioSceneContent.mCamera.mHasAnimation); // assume at most 1 camera animation
				ioSceneContent.mCamera.mAnimation = std::move((*animation_iter).second);
				ioSceneContent.mCamera.mHasAnimation = true;
			}
		}

		if (inNode.mesh == -1)
			return;

		Mesh mesh = model.meshes[inNode.mesh];

		for (auto&& primitive : mesh.primitives)
		{
			gAssert(primitive.mode == TINYGLTF_MODE_TRIANGLES);

			auto position_attribute = primitive.attributes.find("POSITION");
			gAssert(position_attribute != primitive.attributes.end());
			auto normal_attribute = primitive.attributes.find("NORMAL");
			gAssert(normal_attribute != primitive.attributes.end());
			auto uv_attribute = primitive.attributes.find("TEXCOORD_0");
			gAssert(uv_attribute != primitive.attributes.end());

			Accessor position_accessor = model.accessors[position_attribute->second];
			uint8* position_data = model.buffers[model.bufferViews[position_accessor.bufferView].buffer].data.data()
				+ model.bufferViews[position_accessor.bufferView].byteOffset
				+ position_accessor.byteOffset;
			size_t position_stride = model.bufferViews[position_accessor.bufferView].byteStride;
			position_stride = position_stride == 0 ? sizeof(vec3) : position_stride;
			gAssert(position_accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT && position_accessor.type == TINYGLTF_TYPE_VEC3);

			Accessor normal_accessor = model.accessors[normal_attribute->second];
			uint8* normal_data = model.buffers[model.bufferViews[normal_accessor.bufferView].buffer].data.data()
				+ model.bufferViews[normal_accessor.bufferView].byteOffset
				+ normal_accessor.byteOffset;
			size_t normal_stride = model.bufferViews[normal_accessor.bufferView].byteStride;
			normal_stride = normal_stride == 0 ? sizeof(vec3) : normal_stride;
			gAssert(normal_accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT && normal_accessor.type == TINYGLTF_TYPE_VEC3);

			Accessor uv_accessor = model.accessors[uv_attribute->second];
			uint8* uv_data = model.buffers[model.bufferViews[uv_accessor.bufferView].buffer].data.data()
				+ model.bufferViews[uv_accessor.bufferView].byteOffset
				+ uv_accessor.byteOffset;
			size_t uv_stride = model.bufferViews[uv_accessor.bufferView].byteStride;
			uv_stride = uv_stride == 0 ? sizeof(vec2) : uv_stride;
			gAssert(uv_accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT && uv_accessor.type == TINYGLTF_TYPE_VEC2);

			gAssert(position_accessor.count == normal_accessor.count);
			gAssert(position_accessor.count == uv_accessor.count);

			uint vertex_offset = (uint)ioSceneContent.mVertices.size();
			uint vertex_count = (uint)position_accessor.count;
			for (uint i = 0; i < vertex_count; i++)
			{
				VertexType vertex;
				memcpy(&vertex, position_data + i * position_stride, sizeof(VertexType));
				ioSceneContent.mVertices.push_back(vertex);

				NormalType normal;
				memcpy(&normal, normal_data + i * normal_stride, sizeof(NormalType));
				ioSceneContent.mNormals.push_back(normal);

				UVType uv;
				memcpy(&uv, uv_data + i * uv_stride, sizeof(UVType));
				ioSceneContent.mUVs.push_back(uv);
			}

			gAssert(primitive.indices != -1);
			Accessor index_accessor = model.accessors[primitive.indices];
			uint8* index_data = model.buffers[model.bufferViews[index_accessor.bufferView].buffer].data.data()
				+ model.bufferViews[index_accessor.bufferView].byteOffset
				+ index_accessor.byteOffset; 
			size_t index_stride = model.bufferViews[index_accessor.bufferView].byteStride;
			gAssert(index_accessor.type == TINYGLTF_TYPE_SCALAR && index_stride == 0); UNUSED(index_stride);

			uint index_offset = (uint)ioSceneContent.mIndices.size();
			uint index_count = (uint)index_accessor.count;
			for (uint i = 0; i < index_count; i++)
			{
				IndexType index;
				if (index_accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
					index = *reinterpret_cast<uint16*>(index_data + i * sizeof(uint16));
				else if (index_accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT)
					index = *reinterpret_cast<uint32*>(index_data + i * sizeof(uint32));
				else
					gAssert(false);
				ioSceneContent.mIndices.push_back(index);
			}

			Material material = model.materials[primitive.material];

			auto get_texture_path = [&](int inIndex)
			{
				if (inIndex == -1)
					return std::filesystem::path();

				std::filesystem::path path = inFilename;
				auto dds = model.textures[inIndex].extensions.find("MSFT_texture_dds");
				if (dds != model.textures[inIndex].extensions.end())
					path.replace_filename(std::filesystem::path(model.images[dds->second.Get("source").GetNumberAsInt()].uri));
				else
					path.replace_filename(std::filesystem::path(model.images[model.textures[inIndex].source].uri));
				return path;
			};

			InstanceInfo instance_info =
			{
				.mName = std::format("{} - {}", ioName, mesh.name),
				.mMaterial = 
				{
					.mMaterialName = material.name,
					.mAlbedoTexture = get_texture_path(material.pbrMetallicRoughness.baseColorTexture.index),
					.mNormalTexture = get_texture_path(material.normalTexture.index),
					.mReflectanceTexture = get_texture_path(material.pbrMetallicRoughness.metallicRoughnessTexture.index),
					.mRoughnessTexture = get_texture_path(material.pbrMetallicRoughness.metallicRoughnessTexture.index),
					.mEmissionTexture = get_texture_path(material.emissiveTexture.index),
				}
			};

			auto pbr_specular_glossiness = material.extensions.find("KHR_materials_pbrSpecularGlossiness");
			if (pbr_specular_glossiness != material.extensions.end())
			{
				auto diffuseTexture = pbr_specular_glossiness->second.Get("diffuseTexture");
				if (diffuseTexture.IsObject())
					instance_info.mMaterial.mAlbedoTexture = { .mPath = get_texture_path(diffuseTexture.Get("index").GetNumberAsInt()) };
				
				auto specularGlossinessTexture = pbr_specular_glossiness->second.Get("specularGlossinessTexture");
				if (specularGlossinessTexture.IsObject())
				{
					instance_info.mMaterial.mReflectanceTexture = { .mPath = get_texture_path(specularGlossinessTexture.Get("index").GetNumberAsInt()) };
					instance_info.mMaterial.mRoughnessTexture = { .mPath = get_texture_path(specularGlossinessTexture.Get("index").GetNumberAsInt()) };
				}
			}

			glm::vec3 translation;
			glm::vec3 skew;
			glm::vec4 perspective;
			glm::quat rotation;
			glm::vec3 scale;
			glm::decompose(ioMatrix, scale, rotation, translation, skew, perspective);
			instance_info.mDecomposedScale = scale;
			
			ioSceneContent.mInstanceInfos.push_back(instance_info);

			InstanceData instance_data =
			{
				.mBSDF = BSDF::pbrMetallicRoughness,
				.mFlags = { .mTwoSided = material.doubleSided, .mNormal = true, .mUV = true },
				.mRoughnessAlpha = static_cast<float>(material.pbrMetallicRoughness.roughnessFactor * material.pbrMetallicRoughness.roughnessFactor),
				.mAlbedo = vec3(material.pbrMetallicRoughness.baseColorFactor[0], material.pbrMetallicRoughness.baseColorFactor[1], material.pbrMetallicRoughness.baseColorFactor[2]),
				.mReflectance = vec3(static_cast<float>(material.pbrMetallicRoughness.metallicFactor)),
				.mEmission = vec3(material.emissiveFactor[0], material.emissiveFactor[1], material.emissiveFactor[2]),
				.mTransform = ioMatrix,
				.mInverseTranspose = transpose(inverse(ioMatrix)),
				.mVertexOffset = vertex_offset,
				.mVertexCount = vertex_count,
				.mIndexOffset = index_offset,
				.mIndexCount = index_count
			};

			if (pbr_specular_glossiness != material.extensions.end())
			{
				instance_data.mBSDF = BSDF::pbrSpecularGlossiness;

				auto diffuseFactor = pbr_specular_glossiness->second.Get("diffuseFactor");
				if (diffuseFactor.IsArray())
					instance_data.mAlbedo = vec3(diffuseFactor.Get(0).GetNumberAsDouble(), diffuseFactor.Get(1).GetNumberAsDouble(), diffuseFactor.Get(2).GetNumberAsDouble());

				// [TODO] Need proper conversion
			}
			
			ioSceneContent.mInstanceDatas.push_back(instance_data);
			ioSceneContent.mBSDFs.insert(instance_data.mBSDF);

			if (glm::compMax(instance_data.mEmission) > 0.0f)
			{
				ioSceneContent.mEmissiveInstances.push_back({ static_cast<uint>(ioSceneContent.mInstanceDatas.size()) - 1, ioSceneContent.mEmissiveTriangleCount, });
				ioSceneContent.mEmissiveTriangleCount += index_count / kIndexCountPerTriangle;
			}
		}
	};

	auto visit_node_and_children = [&](const auto &self, int inNodeIndex, const Node& inNode, const std::string& inParentName, const mat4x4& inParentMatrix) -> void
	{
		std::string name = inParentName;
		mat4x4 matrix = inParentMatrix;
		visit_node(inNodeIndex, inNode, name, matrix);
		for (int child_node_index : inNode.children)
			self(self, inNodeIndex, model.nodes[child_node_index], name, matrix);
	};

	for (int node_index : model.scenes[model.defaultScene].nodes)
		visit_node_and_children(visit_node_and_children, node_index, model.nodes[node_index], std::string(), mat4x4(1.0f));

	return ret;
}

void Scene::FillDummyMaterial(InstanceInfo& ioInstanceInfo, InstanceData& ioInstanceData)
{
	ioInstanceInfo.mMaterial.mMaterialName = "DummyMaterial";
	ioInstanceData.mBSDF = BSDF::Diffuse;
}

void Scene::Load(const ScenePreset& inPreset)
{
	LoadObj("Asset/primitives/cube.obj", glm::mat4x4(1.0f), false, mPrimitives.mCube);
	LoadObj("Asset/primitives/rectangle.obj", glm::mat4x4(1.0f), false, mPrimitives.mRectangle);
	LoadObj("Asset/primitives/sphere.obj", glm::mat4x4(1.0f), false, mPrimitives.mSphere);
	LoadObj("Asset/primitives/cylinder.obj", glm::mat4x4(1.0f), false, mPrimitives.mCylinder);

	mSceneContent = {}; // Reset

	std::string path_lower = gToLower(inPreset.mPath);
	if (std::filesystem::exists(path_lower))
	{
		bool loaded = false;

		if (!loaded && path_lower.ends_with(".obj"))
			loaded |= LoadObj(path_lower, inPreset.mTransform, false, mSceneContent);

		if (!loaded && path_lower.ends_with(".xml"))
			loaded |= LoadMitsuba(path_lower, mSceneContent);

		if (!loaded && path_lower.ends_with(".gltf"))
			loaded |= LoadGLTF(path_lower, mSceneContent);
	}

	std::string camera_animation_path_lower = gToLower(inPreset.mCameraAnimationPath);
	if (std::filesystem::exists(camera_animation_path_lower))
	{
		bool loaded = false;

		SceneContent scene_context;
		if (!loaded && camera_animation_path_lower.ends_with(".gltf"))
			loaded |= LoadGLTF(camera_animation_path_lower, scene_context);

		mSceneContent.mCamera = std::move(scene_context.mCamera);
	}

	if (mSceneContent.mInstanceDatas.empty())
		LoadDummy(mSceneContent);

	if (gNVAPI.mLinearSweptSpheresSupported && gNVAPI.mLSSWireframeEnabled)
		GenerateLSSFromTriangle();

	if (gNVAPI.mClusterSupported && gNVAPI.mClusterEnabled)
		GenerateMeshlets();

	InitializeTextures();
	InitializeBuffers();
	InitializeRuntime();
	InitializeAccelerationStructures();
	InitializeViews();

	gConfigs.mSceneBSDFs = mSceneContent.mBSDFs;
}

void Scene::Unload()
{
	mPrimitives = {};
	mSceneContent = {};
	mBlases = {};
	mTLAS = {};
	mRuntime = {};
	mTextures = {};
	mBuffers = {};
	mNextViewDescriptorIndex = 0;
}

void Scene::PrepareMitsubaVertexNormals(ID3D12GraphicsCommandList4* inCommandList)
{
	auto& buffer = mRuntime.mMitsubaVertexNormals;
	if (gConstants.mMitsubaSampling == 0 || buffer.mResource || mSceneContent.mInstanceDatas.empty())
		return;

	const uint instance_count = static_cast<uint>(mSceneContent.mInstanceDatas.size());
	buffer.Stride(sizeof(float3)).ElementCount(instance_count * 6).SRVIndex(ViewDescriptorIndex::MitsubaVertexNormalsSRV)
		.Name("Scene.MitsubaVertexNormals").UploadOnce(true).Initialize();
	auto* normals = static_cast<float3*>(buffer.mUploadPointer[0]);
	std::fill_n(normals, buffer.mElementCount, float3(0));

	for (uint i = 0; i < instance_count; ++i)
	{
		const uint shape = mSceneContent.mInstanceDatas[i].mFlags.mMitsubaShape;
		if (shape != 1 && shape != 2)
			continue;

		const auto& inverse_transpose = mSceneContent.mMitsubaNormalTransforms[i];
		for (uint face = shape == 1 ? 5 : 0; face < 6; ++face)
		{
			float3 axis(0);
			axis[face >> 1] = face & 1 ? 1.0f : -1.0f;
			float3 world;
			for (uint component = 0; component < 3; ++component)
				world[component] = std::fma(inverse_transpose[2][component], axis.z,
					std::fma(inverse_transpose[1][component], axis.y, inverse_transpose[0][component] * axis.x));

			// Mitsuba constructs these vertex normals with scalar normalization.
			const float squared = (world.z * world.z + world.y * world.y) + world.x * world.x;
			const float inverse_length = 1.0f / std::sqrt(squared);
			normals[i * 6 + face] = world * inverse_length;
		}
	}
	buffer.UpdateGPU(inCommandList);
}

void Scene::UpdateGPU(ID3D12GraphicsCommandList4* inCommandList)
{
	mRuntime.mMitsubaVertexNormals = {};
	for (auto&& instance_info : mSceneContent.mInstanceInfos)
	{
		instance_info.mCluster.mMeshletBuffer.UpdateGPU(inCommandList);
		instance_info.mCluster.mIndexBuffer.UpdateGPU(inCommandList);
	}

	gBarrierUAV(inCommandList, nullptr);

	for (auto&& blas : mBlases)
		blas->Build(inCommandList);

	gBarrierUAV(inCommandList, nullptr);

	mTLAS->Build(inCommandList);

	gBarrierUAV(inCommandList, nullptr);
}

void Scene::Render(ID3D12GraphicsCommandList4* inCommandList)
{
	for (auto&& texture : mTextures)
		texture.UpdateGPU(inCommandList);

	for (auto&& buffer : mBuffers)
		buffer.UpdateGPU(inCommandList);

	for (auto&& visualizer : mNanoVDBVisualizers)
		gRenderer.mRuntime.mVolume.GenerateTexture(inCommandList, mTextures[visualizer.mTexutureIndex], visualizer.mInstanceIndex);
	mNanoVDBVisualizers.clear();
}

void Scene::ImGuiShowTextures()
{
	ImGui::Textures(mTextures, "Scene", ImGuiTreeNodeFlags_None);
}

void Scene::InitializeTextures()
{
	std::map<std::string, int> texture_map;
	for (int i = 0; i < mSceneContent.mInstanceDatas.size(); i++)
	{
		InstanceInfo& instance_info = mSceneContent.mInstanceInfos[i];
		InstanceData& instance_data = mSceneContent.mInstanceDatas[i];

		auto get_texture_index = [&](InstanceInfo::Material::Texture& inTexture, bool inSRGB) -> TextureInfo
		{
			if (inTexture.empty())
				return {};

			uint sampler_index = inTexture.mPointSampler ? (uint)SamplerDescriptorIndex::PointWrap : (uint)SamplerDescriptorIndex::BilinearWrap;

			auto iter = texture_map.find(inTexture.string());
			if (iter != texture_map.end())
				return { .mTextureIndex = (uint)mTextures[iter->second].mSRVIndex, .mSamplerIndex = sampler_index };

			DXGI_FORMAT format = inSRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
			int x = 0, y = 0, n = 0;
			float* exr_data = nullptr;
			if (inTexture.string().ends_with(".exr"))
			{
				const char* err = nullptr;
				if (LoadEXR(&exr_data, &x, &y, inTexture.string().c_str(), &err) != TINYEXR_SUCCESS)
					return {};
				format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			}
			else if (inTexture.string().ends_with(".dds"))
			{
				DirectX::TexMetadata metadata;
				if (FAILED(DirectX::GetMetadataFromDDSFile(inTexture.wstring().c_str(), DirectX::DDS_FLAGS_NONE, metadata)))
					return {};
				x = static_cast<int>(metadata.width);
				y = static_cast<int>(metadata.height);
				format = metadata.format;
			}
			else
			{
				if (stbi_info(inTexture.string().c_str(), &x, &y, &n) == 0)
					return {};
			}

			mTextures.push_back({});
			Texture& texture = mTextures.back();
			texture.Width(x).Height(y).
				Format(format).
				SRVIndex(ViewDescriptorIndex((uint)ViewDescriptorIndex::SceneAutoIndex + mNextViewDescriptorIndex++)).
				Name(inTexture.filename().string().c_str()).
				Path(inTexture.wstring());
			texture.mEXRData = exr_data;
			texture_map[inTexture.string()] = static_cast<int>(mTextures.size() - 1);

			return { .mTextureIndex = (uint)texture.mSRVIndex, .mSamplerIndex = sampler_index };
		};

		instance_data.mAlbedoTexture = get_texture_index(instance_info.mMaterial.mAlbedoTexture, true);
		instance_data.mReflectanceTexture = get_texture_index(instance_info.mMaterial.mReflectanceTexture, false);
		instance_data.mNormalTexture = get_texture_index(instance_info.mMaterial.mNormalTexture, false);
		instance_data.mEmissionTexture = get_texture_index(instance_info.mMaterial.mEmissionTexture, true);
	}

	for (auto&& texture : mTextures)
		texture.Initialize();
}

void Scene::InitializeBuffers()
{
	for (int i = 0; i < mSceneContent.mInstanceDatas.size(); i++)
	{
		InstanceInfo& instance_info = mSceneContent.mInstanceInfos[i];
		InstanceData& instance_data = mSceneContent.mInstanceDatas[i];

		if (!instance_info.mMaterial.mNanoVDB.mPath.empty())
		{
			Buffer& buffer = mBuffers.emplace_back();
			ViewDescriptorIndex buffer_srv = ViewDescriptorIndex((uint)ViewDescriptorIndex::SceneAutoIndex + mNextViewDescriptorIndex++);
			instance_data.mMediumNanoVBD = Volume::LoadNanoVDB(instance_info.mMaterial.mNanoVDB.mPath, buffer_srv, buffer);

			if (gConfigs.mNanoVDBGenerateTexture)
			{
				mTextures.push_back({});
				Texture& texture = mTextures.back();
				texture.Dimension(instance_data.mMediumNanoVBD.mSize).
					Format(DXGI_FORMAT_R32_FLOAT).
					UAVIndex(ViewDescriptorIndex((uint)ViewDescriptorIndex::SceneAutoIndex + mNextViewDescriptorIndex++)).
					SRVIndex(ViewDescriptorIndex((uint)ViewDescriptorIndex::SceneAutoIndex + mNextViewDescriptorIndex++)).
					Name(buffer.mName);
				texture.Initialize();

				mNanoVDBVisualizers.push_back({});
				NanoVDBVisualizer& visualizer = mNanoVDBVisualizers.back();
				visualizer =
				{
					.mInstanceIndex = uint(i),
					.mBufferIndex = uint(&buffer - mBuffers.data()),
					.mTexutureIndex = uint(&texture - mTextures.data()),
				};

				instance_data.mMediumNanoVBD.mTextureIndex = (uint)texture.mSRVIndex;
			}
		}
	}
}

void Scene::InitializeRuntime()
{
	D3D12_RESOURCE_DESC desc_upload = gGetBufferResourceDesc(0);
	D3D12_RESOURCE_DESC desc_uav = gGetUAVResourceDesc(0);
	D3D12_HEAP_PROPERTIES props_upload = gGetUploadHeapProperties();
	D3D12_HEAP_PROPERTIES props_default = gGetDefaultHeapProperties();

	gAssert(mSceneContent.mIndices.size() <= size_t(1) + std::numeric_limits<IndexType>::max());

	{
		desc_upload.Width = sizeof(IndexType) * mSceneContent.mIndices.size();
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mIndices)));
		gSetName(mRuntime.mIndices, "Scene.", "mBuffers.mIndices", "");

		uint8_t* pData = nullptr;
		mRuntime.mIndices->Map(0, nullptr, reinterpret_cast<void**>(&pData));
		memcpy(pData, mSceneContent.mIndices.data(), desc_upload.Width);
		mRuntime.mIndices->Unmap(0, nullptr);
	}

	{
		desc_upload.Width = sizeof(VertexType) * mSceneContent.mVertices.size();
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mVertices)));
		gSetName(mRuntime.mVertices, "Scene.", "mBuffers.mVertices", "");

		uint8_t* pData = nullptr;
		mRuntime.mVertices->Map(0, nullptr, reinterpret_cast<void**>(&pData));
		memcpy(pData, mSceneContent.mVertices.data(), desc_upload.Width);
		mRuntime.mVertices->Unmap(0, nullptr);
	}

	gAssert(mSceneContent.mNormals.size() == mSceneContent.mVertices.size());
	{
		desc_upload.Width = sizeof(NormalType) * mSceneContent.mNormals.size();
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mNormals)));
		gSetName(mRuntime.mNormals, "Scene.", "mBuffers.mNormals", "");

		uint8_t* pData = nullptr;
		mRuntime.mNormals->Map(0, nullptr, reinterpret_cast<void**>(&pData));
		memcpy(pData, mSceneContent.mNormals.data(), desc_upload.Width);
		mRuntime.mNormals->Unmap(0, nullptr);
	}

	gAssert(mSceneContent.mUVs.size() == mSceneContent.mVertices.size());
	{
		desc_upload.Width = sizeof(UVType) * mSceneContent.mUVs.size();
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mUVs)));
		gSetName(mRuntime.mUVs, "Scene.", "mBuffers.mUVs", "");

		uint8_t* pData = nullptr;
		mRuntime.mUVs->Map(0, nullptr, reinterpret_cast<void**>(&pData));
		memcpy(pData, mSceneContent.mUVs.data(), desc_upload.Width);
		mRuntime.mUVs->Unmap(0, nullptr);
	}

	// LSS
	{
		if (!mSceneContent.mLSSVertices.empty())
		{
			desc_upload.Width = sizeof(VertexType) * mSceneContent.mLSSVertices.size();
			gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mLSSVertices)));
			gSetName(mRuntime.mLSSVertices, "Scene.", "mBuffers.mLSSVertices", "");

			uint8_t* pData = nullptr;
			mRuntime.mLSSVertices->Map(0, nullptr, reinterpret_cast<void**>(&pData));
			memcpy(pData, mSceneContent.mLSSVertices.data(), desc_upload.Width);
			mRuntime.mLSSVertices->Unmap(0, nullptr);
		}

		if (!mSceneContent.mLSSIndices.empty())
		{
			desc_upload.Width = sizeof(IndexType) * mSceneContent.mLSSIndices.size();
			gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mLSSIndices)));
			gSetName(mRuntime.mLSSIndices, "Scene.", "mBuffers.mLSSIndices", "");

			uint8_t* pData = nullptr;
			mRuntime.mLSSIndices->Map(0, nullptr, reinterpret_cast<void**>(&pData));
			memcpy(pData, mSceneContent.mLSSIndices.data(), desc_upload.Width);
			mRuntime.mLSSIndices->Unmap(0, nullptr);
		}

		if (!mSceneContent.mLSSRadii.empty())
		{
			desc_upload.Width = sizeof(RadiusType) * mSceneContent.mLSSRadii.size();
			gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mLSSRadii)));
			gSetName(mRuntime.mLSSRadii, "Scene.", "mBuffers.mLSSRadii", "");

			uint8_t* pData = nullptr;
			mRuntime.mLSSRadii->Map(0, nullptr, reinterpret_cast<void**>(&pData));
			memcpy(pData, mSceneContent.mLSSRadii.data(), desc_upload.Width);
			mRuntime.mLSSRadii->Unmap(0, nullptr);
		}
	}

	{
		desc_upload.Width = sizeof(InstanceData)  * gMax(1ull, mSceneContent.mInstanceDatas.size());
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mInstanceDatas)));
		gSetName(mRuntime.mInstanceDatas, "Scene.", "mBuffers.mInstanceDatas", "");

		if (!mSceneContent.mInstanceDatas.empty())
		{
			uint8_t* pData = nullptr;
			mRuntime.mInstanceDatas->Map(0, nullptr, reinterpret_cast<void**>(&pData));
			memcpy(pData, mSceneContent.mInstanceDatas.data(), desc_upload.Width);
			mRuntime.mInstanceDatas->Unmap(0, nullptr);
		}
	}

	{
		desc_upload.Width = sizeof(Light) * gMax(1ull, mSceneContent.mLights.size());
		gValidate(gDevice->CreateCommittedResource(&props_upload, D3D12_HEAP_FLAG_NONE, &desc_upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mRuntime.mLights)));
		gSetName(mRuntime.mLights, "Scene.", "mBuffers.mLights", "");

		if (!mSceneContent.mLights.empty())
		{
			uint8_t* pData = nullptr;
			mRuntime.mLights->Map(0, nullptr, reinterpret_cast<void**>(&pData));
			memcpy(pData, mSceneContent.mLights.data(), desc_upload.Width);
			mRuntime.mLights->Unmap(0, nullptr);
		}
	}
}

void Scene::GenerateLSSFromTriangle()
{
	gAssert(mSceneContent.mLSSVertices.empty()); // Mixing LSS and TriangleAsLSS is not supported

	D3D12_RESOURCE_DESC desc_upload = gGetBufferResourceDesc(0);
	D3D12_HEAP_PROPERTIES props_upload = gGetUploadHeapProperties();

	constexpr uint indices_per_triangle = 3;									// 1 triangles = 3 indices
	constexpr uint lss_indices_per_edge = 2;									// List
	constexpr uint lss_indices_per_lss_triangle = 3 * lss_indices_per_edge;		// 1 triangles -> 3 LSS = 6 indices
	gAssert(mSceneContent.mIndices.size() % indices_per_triangle == 0);

	size_t instance_count = mSceneContent.mInstanceDatas.size();
	gAssert(instance_count == mSceneContent.mInstanceInfos.size());
	for (uint instance_index = 0; instance_index < instance_count; instance_index++)
	{
		InstanceData& instance_data = mSceneContent.mInstanceDatas[instance_index];
		if (gMaxComponent(instance_data.mEmission) > 0.0f)
			continue; // Leave light source as triangles

		// Vertex count is same as triangle list, use existing buffer
		// Index count doubles, create new buffer
		// Radius count is same as vertex count, create new buffer

		instance_data.mLSSVertexOffset = instance_data.mVertexOffset;
		instance_data.mLSSVertexCount = instance_data.mVertexCount;

		instance_data.mLSSIndexOffset = instance_data.mIndexOffset * 2;
		instance_data.mLSSIndexCount = instance_data.mIndexCount * 2;

		instance_data.mLSSRadiusOffset = instance_data.mLSSVertexOffset;
		instance_data.mLSSRadiusCount = instance_data.mLSSVertexCount;

		InstanceInfo& instance_info = mSceneContent.mInstanceInfos[instance_index];

		instance_info.mGeometryType = GeometryType::TriangleAsLSS;
	}

	{
		{
			size_t triangle_count = mSceneContent.mIndices.size() / indices_per_triangle;

			gAssert(mSceneContent.mLSSIndices.empty());
			mSceneContent.mLSSIndices.resize(triangle_count * lss_indices_per_lss_triangle);
			for (uint triangle_index = 0; triangle_index < triangle_count; triangle_index++)
			{
				uint triangle_index_offset = triangle_index * indices_per_triangle;
				IndexType v0 = mSceneContent.mIndices[triangle_index_offset + 0];
				IndexType v1 = mSceneContent.mIndices[triangle_index_offset + 1];
				IndexType v2 = mSceneContent.mIndices[triangle_index_offset + 2];

				uint lss_triangle_index_offset = triangle_index * lss_indices_per_lss_triangle;
				mSceneContent.mLSSIndices[lss_triangle_index_offset + 0] = v0;
				mSceneContent.mLSSIndices[lss_triangle_index_offset + 1] = v1;
				mSceneContent.mLSSIndices[lss_triangle_index_offset + 2] = v1;
				mSceneContent.mLSSIndices[lss_triangle_index_offset + 3] = v2;
				mSceneContent.mLSSIndices[lss_triangle_index_offset + 4] = v2;
				mSceneContent.mLSSIndices[lss_triangle_index_offset + 5] = v0;
			}
		}

		{
			// [NOTE] Radius can also be uniform by use stride = 0, see NVAPI_D3D12_RAYTRACING_GEOMETRY_LSS_DESC
			gAssert(mSceneContent.mLSSRadii.empty());
			mSceneContent.mLSSRadii.resize(mSceneContent.mVertices.size());
			// std::fill(mSceneContent.mLSSRadii.begin(), mSceneContent.mLSSRadii.end(), gNVAPI.mWireframeRadius);
			for (uint instance_index = 0; instance_index < instance_count; instance_index++)
			{
				// Assume vertex is not shared between instances
				float wireframe_radius = gNVAPI.mLSSWireframeRadius * 1.0f / gMinComponent(mSceneContent.mInstanceInfos[instance_index].mDecomposedScale);
				for (uint vertex_index = 0; vertex_index < mSceneContent.mInstanceDatas[instance_index].mVertexCount; vertex_index++)
					mSceneContent.mLSSRadii[mSceneContent.mInstanceDatas[instance_index].mVertexOffset + vertex_index] = wireframe_radius;
			}
		}
	}
}

void Scene::GenerateMeshlets()
{
	D3D12_RESOURCE_DESC desc_upload = gGetBufferResourceDesc(0);
	D3D12_HEAP_PROPERTIES props_upload = gGetUploadHeapProperties();

	for (int instance_index = 0; instance_index < GetInstanceCount(); instance_index++)
	{
		const InstanceInfo& instance_info = GetInstanceInfo(instance_index);
		InstanceData& instance_data = GetInstanceData(instance_index);

		// https://github.com/zeux/meshoptimizer?tab=readme-ov-file#clustered-raytracing
		std::span<const VertexType> vertices(&mSceneContent.mVertices[instance_data.mVertexOffset], instance_data.mVertexCount);
		std::span<const IndexType> indices(&mSceneContent.mIndices[instance_data.mIndexOffset], instance_data.mIndexCount);

		constexpr size_t kMeshletTriangleCountMin = kClusterTriangleCountMin;
		constexpr size_t kMeshletTriangleCountMax = kClusterTriangleCountMax;
		STATITC_ASSERT(kMeshletTriangleCountMin <= kClusterTriangleCountMin);
		STATITC_ASSERT(kMeshletTriangleCountMax <= kClusterTriangleCountMax);

		size_t max_meshlets = meshopt_buildMeshletsBound(indices.size(), kClusterVertexCountMax, kMeshletTriangleCountMin); // note: use min_triangles to compute worst case bound
		instance_info.mCluster.mMeshlets.resize(max_meshlets);
		instance_info.mCluster.mVertices.resize(indices.size());
		instance_info.mCluster.mTriangles.resize(indices.size());

		// meshopt_buildMeshletsSpatial -> ray tracing
		// meshopt_buildMeshlets -> mesh shading
		size_t meshlet_count = meshopt_buildMeshletsSpatial(
			instance_info.mCluster.mMeshlets.data(), instance_info.mCluster.mVertices.data(), instance_info.mCluster.mTriangles.data(),
			indices.data(), indices.size(),
			&vertices[0].x, vertices.size(), sizeof(VertexType),
			kClusterVertexCountMax, kMeshletTriangleCountMin, kMeshletTriangleCountMax, kClusterFillWeight);
		instance_info.mCluster.mMeshlets.resize(meshlet_count);

		instance_info.mCluster.mIndices.resize(indices.size());
		auto clas_index_range = std::views::iota(0u, static_cast<uint32_t>(meshlet_count));
		std::for_each(std::execution::par, clas_index_range.begin(), clas_index_range.end(), [&](uint32_t clas_index)
		// std::for_each(std::execution::seq, clas_index_range.begin(), clas_index_range.end(), [&](uint32_t clas_index)
		{
			const meshopt_Meshlet& meshlet = instance_info.mCluster.mMeshlets[clas_index];
			for (uint32_t i = 0; i < meshlet.triangle_count * 3; i++)
			{
				uint32_t local_index = instance_info.mCluster.mTriangles[meshlet.triangle_offset + i];
				uint32_t index = instance_info.mCluster.mVertices[meshlet.vertex_offset + local_index];

				instance_info.mCluster.mIndices[meshlet.triangle_offset + i] = index;
			}
		});

		// Meshlet
		{
			Buffer& buffer = instance_info.mCluster.mMeshletBuffer;
			buffer = buffer.
				Stride(sizeof(meshopt_Meshlet)).
				ElementCount((uint)(instance_info.mCluster.mMeshlets.size())).
				SRVIndex(ViewDescriptorIndex((uint)ViewDescriptorIndex::SceneAutoIndex + mNextViewDescriptorIndex++)).
				GPU(true).
				UploadOnce(true).
				Name("Scene." + instance_info.mName + ".[ClusterCLAS].Meshlet");
			buffer.Initialize();
			gAssert(buffer.mUploadPointer[0] != nullptr);
			memcpy(buffer.mUploadPointer[0], instance_info.mCluster.mMeshlets.data(), buffer.GetSizeInBytes());
			buffer.mUploadResource[0]->Unmap(0, nullptr);
			buffer.mUploadPointer[0] = nullptr;

			instance_data.mClusterMeshletBufferIndex = (uint)buffer.mSRVIndex;
		}

		// Index
		{
			Buffer& buffer = instance_info.mCluster.mIndexBuffer;
			buffer = buffer.
				Stride(sizeof(uint)).
				ElementCount((uint)(instance_info.mCluster.mIndices.size())).
				SRVIndex(ViewDescriptorIndex((uint)ViewDescriptorIndex::SceneAutoIndex + mNextViewDescriptorIndex++)).
				GPU(true).
				UploadOnce(true).
				Name("Scene." + instance_info.mName + ".[ClusterCLAS].Index");
			buffer.Initialize();
			gAssert(buffer.mUploadPointer[0] != nullptr);
			memcpy(buffer.mUploadPointer[0], instance_info.mCluster.mIndices.data(), buffer.GetSizeInBytes());
			buffer.mUploadResource[0]->Unmap(0, nullptr);
			buffer.mUploadPointer[0] = nullptr;

			instance_data.mClusterIndexBufferIndex = (uint)buffer.mSRVIndex;
		}
	}
}

void Scene::InitializeAccelerationStructures()
{
	std::vector<D3D12_RAYTRACING_INSTANCE_DESC> instance_descs;
	instance_descs.resize(GetInstanceCount());
	for (int instance_index = 0; instance_index < GetInstanceCount(); instance_index++)
	{
		const InstanceInfo& instance_info = GetInstanceInfo(instance_index);
		const InstanceData& instance_data = GetInstanceData(instance_index);

		BLASRef blas = std::make_shared<BLAS>();
		blas->Initialize(
		{
			.mInstanceInfo = instance_info,
			.mInstanceData = instance_data,
			.mVerticesBaseAddress = mRuntime.mVertices->GetGPUVirtualAddress(),
			.mIndicesBaseAddress = mRuntime.mIndices->GetGPUVirtualAddress(),
			.mLSSVerticesBaseAddress = mRuntime.mLSSVertices != nullptr ? mRuntime.mLSSVertices->GetGPUVirtualAddress() : mRuntime.mVertices->GetGPUVirtualAddress(),
			.mLSSIndicesBaseAddress = mRuntime.mLSSIndices != nullptr ? mRuntime.mLSSIndices->GetGPUVirtualAddress() : 0,
			.mLSSRadiiBaseAddress = mRuntime.mLSSRadii != nullptr ? mRuntime.mLSSRadii->GetGPUVirtualAddress() : 0,
		});
		mBlases.push_back(blas);

		glm::mat4x4 transform = glm::transpose(instance_data.mTransform); // column-major -> row-major
		memcpy(instance_descs[instance_index].Transform, &transform, sizeof(instance_descs[instance_index].Transform));
		instance_descs[instance_index].InstanceID = instance_index; // This value will be exposed to the shader via InstanceID()
		instance_descs[instance_index].InstanceMask = instance_data.mFlags.mInstanceMask;
		instance_descs[instance_index].InstanceContributionToHitGroupIndex = instance_index % 3;
		instance_descs[instance_index].Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
		instance_descs[instance_index].AccelerationStructure = blas->GetGPUVirtualAddress();
	}

	mTLAS = std::make_shared<TLAS>();
	mTLAS->Initialize("Default", instance_descs);
}

void Scene::InitializeViews()
{
	auto create_acceleration_structure_SRV = [](ID3D12Resource* inResource, ViewDescriptorIndex inViewDescriptorIndex)
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
		desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		desc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
		desc.RaytracingAccelerationStructure.Location = inResource->GetGPUVirtualAddress();

		for (int i = 0; i < kFrameInFlightCount; i++)
			gDevice->CreateShaderResourceView(nullptr, &desc, gFrameContexts[i].mViewDescriptorHeap.GetCPUHandle(inViewDescriptorIndex));
	};
	create_acceleration_structure_SRV(mTLAS->GetResource(), ViewDescriptorIndex::RaytraceTLASSRV);

	auto create_buffer_SRV = [](ID3D12Resource* inResource, int inStride, ViewDescriptorIndex inViewDescriptorIndex)
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
		D3D12_RESOURCE_DESC resource_desc = inResource->GetDesc();
		desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		desc.Buffer.NumElements = static_cast<UINT>(resource_desc.Width / inStride);
		desc.Buffer.StructureByteStride = inStride;
		desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;

		for (int i = 0; i < kFrameInFlightCount; i++)
			gDevice->CreateShaderResourceView(inResource, &desc, gFrameContexts[i].mViewDescriptorHeap.GetCPUHandle(inViewDescriptorIndex));
	};

	auto create_buffer_UAV = [](ID3D12Resource* inResource, int inStride, ViewDescriptorIndex inViewDescriptorIndex)
	{
		D3D12_UNORDERED_ACCESS_VIEW_DESC desc = {};
		D3D12_RESOURCE_DESC resource_desc = inResource->GetDesc();
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		desc.Buffer.NumElements = static_cast<UINT>(resource_desc.Width / inStride);
		desc.Buffer.StructureByteStride = inStride;
		desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;

		for (int i = 0; i < kFrameInFlightCount; i++)
			gDevice->CreateUnorderedAccessView(inResource, nullptr, &desc, gFrameContexts[i].mViewDescriptorHeap.GetCPUHandle(inViewDescriptorIndex));
	};
	
	create_buffer_SRV(mRuntime.mInstanceDatas.Get(), sizeof(InstanceData), ViewDescriptorIndex::RaytraceInstanceDataSRV);
	create_buffer_SRV(mRuntime.mIndices.Get(), sizeof(IndexType), ViewDescriptorIndex::RaytraceIndicesSRV);
	create_buffer_SRV(mRuntime.mVertices.Get(), sizeof(VertexType), ViewDescriptorIndex::RaytraceVerticesSRV);
	create_buffer_SRV(mRuntime.mNormals.Get(), sizeof(NormalType), ViewDescriptorIndex::RaytraceNormalsSRV);
	create_buffer_SRV(mRuntime.mUVs.Get(), sizeof(UVType), ViewDescriptorIndex::RaytraceUVsSRV);
	create_buffer_SRV(mRuntime.mLights.Get(), sizeof(Light), ViewDescriptorIndex::RaytraceLightsSRV);
}