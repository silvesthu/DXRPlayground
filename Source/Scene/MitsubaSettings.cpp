#include "MitsubaSettings.h"
#include "Renderer/Renderer.h"

#include <charconv>
#include "Thirdparty/tinyxml2/tinyxml2.h"

namespace
{
	using Element = tinyxml2::XMLElement;
	std::string_view sAttribute(const Element& inElement, const char* inName)
	{
		const char* value = inElement.Attribute(inName);
		return value ? std::string_view(value) : std::string_view();
	}

	struct Properties
	{
		const Element& mScene;
		std::string_view Resolve(std::string_view inValue) const
		{
			if (!inValue.starts_with('$'))
				return inValue;
			for (const Element* item = mScene.FirstChildElement("default"); item; item = item->NextSiblingElement("default"))
				if (sAttribute(*item, "name") == inValue.substr(1))
					return sAttribute(*item, "value");
			return {};
		}
		static const Element* Find(const Element& inParent, std::string_view inName)
		{
			for (const Element* item = inParent.FirstChildElement(); item; item = item->NextSiblingElement())
				if (sAttribute(*item, "name") == inName)
					return item;
			return nullptr;
		}
		std::string_view Get(const Element& inParent, std::string_view inName, std::string_view inDefault = {}) const
		{
			const Element* item = Find(inParent, inName);
			return item ? Resolve(sAttribute(*item, "value")) : inDefault;
		}
		template <typename T>
		bool Number(const Element& inParent, std::string_view inName, T inDefault, T inMin, T inMax, T& out) const
		{
			const Element* item = Find(inParent, inName);
			if (!item) { out = inDefault; return true; }
			const std::string_view value = Resolve(sAttribute(*item, "value"));
			if (value.empty()) return false;
			T parsed{};
			const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
			if (result.ec != std::errc() || result.ptr != value.data() + value.size() || !(parsed >= inMin && parsed <= inMax))
				return false;
			out = parsed;
			return true;
		}
	};

	bool sReadRgb(const Element* inElement, float3& outValue)
	{
		if (!inElement || std::string_view(inElement->Name()) != "rgb")
			return false;
		const auto value = sAttribute(*inElement, "value");
		if (value.empty())
			return false;

		char trailing;
		if (std::sscanf(value.data(), "%f,%f,%f %c", &outValue.x, &outValue.y, &outValue.z, &trailing) != 3 &&
			std::sscanf(value.data(), "%f %f %f %c", &outValue.x, &outValue.y, &outValue.z, &trailing) != 3)
			return false;
		return std::isfinite(outValue.x) && std::isfinite(outValue.y) && std::isfinite(outValue.z) &&
			outValue.x >= 0 && outValue.y >= 0 && outValue.z >= 0;
	}

	bool sCheckShape(const Element& inShape, const Properties& inProperties, std::string& outError)
	{
		const auto fail = [&](std::string_view inError) { outError = inError; return false; };
		const auto type = sAttribute(inShape, "type");
		if (inProperties.Find(inShape, "flip_normals") || inProperties.Find(inShape, "face_normals"))
			return fail("Mitsuba 1 spp requires the primitive's default normals");
		const Element* emitter = inShape.FirstChildElement("emitter");
		const Element* ref = inShape.FirstChildElement("ref");
		const Element* bsdf = nullptr;
		if (ref)
		{
			const auto id = sAttribute(*ref, "id");
			for (const Element* material = inProperties.mScene.FirstChildElement("bsdf"); material; material = material->NextSiblingElement("bsdf"))
				if (!id.empty() && id == sAttribute(*material, "id"))
					bsdf = material;
		}
		if (inShape.FirstChildElement("bsdf") || (ref && (!bsdf || ref->NextSiblingElement("ref"))) || (!emitter && !bsdf))
			return fail("Mitsuba 1 spp requires a single valid top-level BSDF reference for non-emitting shapes");
		if (type == "sphere")
		{
			const Element* center = inShape.FirstChildElement("point");
			const Element* radius = Properties::Find(inShape, "radius");
			float value;
			if (!emitter || inShape.FirstChildElement("transform") || !center || sAttribute(*center, "name") != "center" ||
				!radius || std::string_view(radius->Name()) != "float" ||
				!inProperties.Number(inShape, "radius", 0.0f, 1e-6f, 1e6f, value))
				return fail("Mitsuba 1 spp supports sphere emitters with an explicit center and positive radius");
		}
		if (emitter)
		{
			if ((type != "rectangle" && type != "sphere") || emitter->NextSiblingElement("emitter") ||
				inProperties.Get(*emitter, "sampling_weight", "1") != "1")
				return fail("Mitsuba 1 spp supports rectangle and sphere area emitters with unit selection weights");
			float3 radiance;
			if (!sReadRgb(Properties::Find(*emitter, "radiance"), radiance))
				return fail("Mitsuba 1 spp requires explicit area emitter radiance as three finite nonnegative RGB components");
			if (bsdf && sAttribute(*bsdf, "type") == "twosided")
				bsdf = bsdf->FirstChildElement("bsdf");
			if (bsdf)
			{
				float3 reflectance;
				if (sAttribute(*bsdf, "type") != "diffuse" ||
					!sReadRgb(Properties::Find(*bsdf, "reflectance"), reflectance) || reflectance != float3(0))
					return fail("Mitsuba 1 spp requires a black diffuse surface on explicitly shaded emitters");
			}
		}
		return true;
	}

	bool sCheckElements(const Element& inElement, const Properties& inProperties, std::string& outError)
	{
		const std::string_view tag = inElement.Name();
		const auto type = inProperties.Resolve(sAttribute(inElement, "type"));
		const bool unsupported_shape = tag == "shape" && type != "rectangle" && type != "cube" && type != "sphere";
		const bool unsupported_emitter = tag == "emitter" && (type != "area" || std::string_view(inElement.Parent()->ToElement()->Name()) != "shape");
		const bool unsupported_bsdf = tag == "bsdf" && type != "diffuse" && type != "twosided" && type != "roughconductor";
		if (unsupported_shape || unsupported_emitter || unsupported_bsdf || tag == "medium" || tag == "include" || tag == "texture" || tag == "spectrum")
		{
			outError = std::format("Mitsuba 1 spp does not support XML {} type '{}'", tag, type);
			return false;
		}
		const bool imported_scope = tag == "shape" || tag == "bsdf" || tag == "emitter" || tag == "transform";
		if (imported_scope)
		{
			for (const auto* attr = inElement.FirstAttribute(); attr; attr = attr->Next())
				if (std::string_view(attr->Value()).starts_with('$'))
				{
					outError = "Mitsuba 1 spp requires literal geometry, transform, emitter, and material properties";
					return false;
				}
			for (const Element* item = inElement.FirstChildElement(); item; item = item->NextSiblingElement())
				for (const auto* attr = item->FirstAttribute(); attr; attr = attr->Next())
					if (std::string_view(attr->Value()).starts_with('$'))
					{
						outError = "Mitsuba 1 spp requires literal geometry, transform, emitter, and material properties";
						return false;
					}
		}
		if (tag == "shape" && !sCheckShape(inElement, inProperties, outError))
			return false;
		if (tag == "bsdf" && type == "twosided")
		{
			const Element* child = inElement.FirstChildElement("bsdf");
			if (!child || child->NextSiblingElement("bsdf") || sAttribute(*child, "type") == "twosided")
			{
				outError = "Mitsuba 1 spp supports a twosided wrapper with exactly one diffuse or roughconductor child";
				return false;
			}
		}
		if (tag == "bsdf" && type == "diffuse")
		{
			float3 reflectance;
			if (!sReadRgb(Properties::Find(inElement, "reflectance"), reflectance))
			{
				outError = "Mitsuba 1 spp requires explicit diffuse reflectance as three finite nonnegative RGB components";
				return false;
			}
		}
		if (tag == "bsdf" && type == "roughconductor")
		{
			float3 eta, k, reflectance;
			const Element* alpha_item = inProperties.Find(inElement, "alpha");
			float alpha;
			if (inProperties.Get(inElement, "distribution", "beckmann") != "ggx" ||
				inProperties.Get(inElement, "sample_visible", "true") != "false" ||
				inProperties.Find(inElement, "alpha_u") || inProperties.Find(inElement, "alpha_v") || inProperties.Find(inElement, "material") ||
				!sReadRgb(Properties::Find(inElement, "eta"), eta) || !sReadRgb(Properties::Find(inElement, "k"), k) ||
				!sReadRgb(Properties::Find(inElement, "specular_reflectance"), reflectance) ||
				!alpha_item || sAttribute(*alpha_item, "value").starts_with('$') ||
				!inProperties.Number(inElement, "alpha", 0.0f, 1e-6f, 1.0f, alpha))
			{
				outError = "Mitsuba 1 spp supports isotropic roughconductor GGX with literal alpha, sample_visible=false and explicit RGB eta, k, and specular reflectance";
				return false;
			}
		}
		for (const Element* child = inElement.FirstChildElement(); child; child = child->NextSiblingElement())
			if (!sCheckElements(*child, inProperties, outError))
				return false;
		return true;
	}
}

float MitsubaSettings::HorizontalFov(uint2 inSize) const
{
	const float aspect = static_cast<float>(inSize.x) / static_cast<float>(inSize.y);
	const float half_tan = std::tan(glm::radians(mFov * 0.5f));
	if (mFovAxis == "diagonal")
		return glm::degrees(2.0f * std::atan(half_tan * aspect / std::sqrt(1.0f + aspect * aspect)));
	if (mFovAxis == "y" || (mFovAxis == "smaller" && aspect > 1) || (mFovAxis == "larger" && aspect < 1))
		return glm::degrees(2.0f * std::atan(half_tan * aspect));
	return mFov;
}

bool gReadMitsubaSettings(const std::string& inFilename, MitsubaSettings& outSettings, std::string& outError)
{
	const auto fail = [&](std::string_view inError) { outError = inError; return false; };
	tinyxml2::XMLDocument doc;
	if (doc.LoadFile(inFilename.c_str()) != tinyxml2::XML_SUCCESS)
		return fail("Mitsuba 1 spp could not read the scene XML");
	const Element* scene = doc.FirstChildElement("scene");
	if (!scene) return fail("Mitsuba 1 spp requires a scene XML root");
	const Properties props{*scene};
	const Element* sensor = scene->FirstChildElement("sensor");
	const Element* integrator = scene->FirstChildElement("integrator");
	if (!sensor || sensor->NextSiblingElement("sensor") || props.Resolve(sAttribute(*sensor, "type")) != "perspective" ||
		!props.Find(*sensor, "to_world") || props.Find(*sensor, "principal_point_offset_x") || props.Find(*sensor, "principal_point_offset_y") ||
		props.Find(*sensor, "shutter_open") || props.Find(*sensor, "shutter_close") || props.Find(*sensor, "focal_length"))
		return fail("Mitsuba 1 spp requires one explicit perspective pose and FOV, without a shifted center or shutter override");
	if (!integrator || integrator->NextSiblingElement("integrator"))
		return fail("Mitsuba 1 spp requires one path or direct integrator");

	const Element* sampler = sensor->FirstChildElement("sampler");
	const Element* film = sensor->FirstChildElement("film");
	const Element* filter = film ? film->FirstChildElement("rfilter") : nullptr;
	if (!sampler || sampler->NextSiblingElement("sampler") || props.Resolve(sAttribute(*sampler, "type")) != "independent")
		return fail("Mitsuba 1 spp requires the independent sampler");
	if (!film || film->NextSiblingElement("film") || props.Resolve(sAttribute(*film, "type")) != "hdrfilm" ||
		!filter || filter->NextSiblingElement("rfilter") || props.Resolve(sAttribute(*filter, "type")) != "box" ||
		props.Get(*film, "sample_border", "false") != "false")
		return fail("Mitsuba 1 spp requires HDR film, an explicit box filter, and no border sampling");

	MitsubaSettings settings;
	uint crop_width, crop_height, crop_x, crop_y;
	if (!props.Number(*film, "width", 768u, 1u, 4096u, settings.mFilmSize.x) ||
		!props.Number(*film, "height", 576u, 1u, 4096u, settings.mFilmSize.y) ||
		!props.Number(*film, "crop_width", settings.mFilmSize.x, 1u, 4096u, crop_width) ||
		!props.Number(*film, "crop_height", settings.mFilmSize.y, 1u, 4096u, crop_height) ||
		!props.Number(*film, "crop_offset_x", 0u, 0u, 4096u, crop_x) ||
		!props.Number(*film, "crop_offset_y", 0u, 0u, 4096u, crop_y) ||
		crop_x != 0 || crop_y != 0 || crop_width != settings.mFilmSize.x || crop_height != settings.mFilmSize.y)
		return fail("Mitsuba 1 spp supports only uncropped films with dimensions in [1, 4096]");
	const auto format = props.Get(*film, "pixel_format", "rgb");
	if (format != "rgb")
		return fail("Mitsuba 1 spp requires RGB film");
	if (!props.Find(*sensor, "fov") || !props.Number(*sensor, "fov", 0.0f, 0.01f, 179.99f, settings.mFov) ||
		!props.Number(*sensor, "near_clip", 0.01f, 1.0e-6f, 1.0e10f, settings.mNearClip) ||
		!props.Number(*sensor, "far_clip", 10000.0f, 1.0e-6f, 1.0e10f, settings.mFarClip) || settings.mNearClip >= settings.mFarClip)
		return fail("Mitsuba 1 spp requires a finite FOV and valid near/far clip planes");
	settings.mFovAxis = props.Get(*sensor, "fov_axis", "x");
	if (settings.mFovAxis != "x" && settings.mFovAxis != "y" && settings.mFovAxis != "diagonal" &&
		settings.mFovAxis != "smaller" && settings.mFovAxis != "larger")
		return fail("Mitsuba 1 spp has an unsupported fov_axis");
	if (!props.Number(*sampler, "seed", 0u, 0u, UINT32_MAX, settings.mBaseSeed) ||
		!props.Number(*sampler, "sample_count", 4u, 1u, UINT32_MAX, settings.mXmlSampleCount))
		return fail("Mitsuba 1 spp requires a valid independent sampler seed and sample_count");

	const auto type = props.Resolve(sAttribute(*integrator, "type"));
	if (type == "path")
	{
		settings.mIntegrator = 1;
		if (!props.Find(*integrator, "max_depth") ||
			!props.Number(*integrator, "max_depth", 0u, 1u, 65u, settings.mMaxDepth) ||
			!props.Number(*integrator, "rr_depth", 5u, 1u, UINT32_MAX, settings.mRouletteDepth))
			return fail("Mitsuba 1 spp path requires a finite XML max_depth in [1, 65] and a positive rr_depth");
	}
	else if (type == "direct")
	{
		uint emitter, bsdf, shading;
		if (!props.Number(*integrator, "emitter_samples", 1u, 0u, 65536u, emitter) ||
			!props.Number(*integrator, "bsdf_samples", 1u, 0u, 65536u, bsdf) ||
			!props.Number(*integrator, "shading_samples", 1u, 0u, 65536u, shading) ||
			emitter != 1 || bsdf != 1 || shading != 1 || props.Find(*integrator, "max_depth") || props.Find(*integrator, "rr_depth"))
			return fail("Mitsuba 1 spp direct requires one emitter and one BSDF sample");
		settings.mIntegrator = 2;
		settings.mMaxDepth = 2;
		settings.mRouletteDepth = 2;
	}
	else
		return fail("Mitsuba 1 spp supports path and direct integrators");
	if (props.Get(*integrator, "hide_emitters", "false") != "false")
		return fail("Mitsuba 1 spp does not support hide_emitters");
	if (!sCheckElements(*scene, props, outError))
		return false;
	outSettings = std::move(settings);
	return true;
}

bool gIsMitsubaCameraTransform(const glm::mat4& inCamera)
{
	const float3 x(inCamera[0]), y(inCamera[1]), z(inCamera[2]), origin(inCamera[3]);
	constexpr float tolerance = 0.001f;
	return std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z) &&
		std::abs(inCamera[0].w) < tolerance && std::abs(inCamera[1].w) < tolerance && std::abs(inCamera[2].w) < tolerance &&
		std::abs(inCamera[3].w - 1.0f) < tolerance && std::abs(glm::dot(x, x) - 1.0f) < tolerance &&
		std::abs(glm::dot(y, y) - 1.0f) < tolerance && std::abs(glm::dot(z, z) - 1.0f) < tolerance &&
		std::abs(glm::dot(x, y)) < tolerance && std::abs(glm::dot(x, z)) < tolerance && std::abs(glm::dot(y, z)) < tolerance &&
		glm::dot(glm::cross(x, y), z) > 0.0f;
}

void gApplyMitsubaSettings(const MitsubaSettings& inSettings, const glm::mat4& inCamera, uint2 inSize, uint inSeed)
{
	gConstants.mMitsubaSampling = inSettings.mIntegrator;
	gConstants.mMitsubaBaseSeed = inSettings.mBaseSeed;
	gConstants.mMitsubaNearClip = inSettings.mNearClip;
	gConstants.mMitsubaFarClip = inSettings.mFarClip;
	gConstants.mRecursionDepthCountMax = inSettings.mMaxDepth;
	gConstants.mRussianRouletteDepth = inSettings.mRouletteDepth;
	gConstants.mReSTIR.mValidationSeedIndex = inSeed;
	gConstants.mReSTIR.mEnabled = 0;
	gConstants.mSampleMode = SampleMode::MIS;
	gConstants.mOffsetMode = OffsetMode::Random;
	gConstants.mAccumulationMode = AccumulationMode::Average;
	gConstants.mVisualizeMode = VisualizeMode::None;
	gConstants.mDebugFlag = DebugFlag::None;
	gConstants.mSequenceEnabled = 0;
	gConstants.mCameraTransform = inCamera;
	gCameraSettings.mHorizontalFovDegree = inSettings.HorizontalFov(inSize);

	// Invert Mitsuba's full-frame perspective_projection scale and translation.
	const float aspect = static_cast<float>(inSize.x) / static_cast<float>(inSize.y);
	const float inverse_aspect = 1.0f / aspect;
	const float tangent = std::tan(glm::radians(gCameraSettings.mHorizontalFovDegree * 0.5f));
	gConstants.mMitsubaSampleToCamera = float4(-2.0f * tangent, tangent, (-2.0f * inverse_aspect) * tangent, inverse_aspect * tangent);
	const float homogeneous_w = 1.0f / inSettings.mNearClip;
	gConstants.mMitsubaSampleToCameraInvW = 1.0f / homogeneous_w;
	// ScreenColorTexture stores pre-exposed radiance.
	gConstants.mEmissionBoost = 10000.0f;
}
