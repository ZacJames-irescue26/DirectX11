#include "pch.h"
#include "LoadLightsFromScene.h"

namespace Engine
{

	void LoadLightsFromScene::LoadLights(Scene& scene, const std::string& filepath)
	{
		directory = StringHelper::GetDirectoryFromPath(filepath);
		Assimp::Importer importer;

		const aiScene* pScene = importer.ReadFile(filepath,
			aiProcess_Triangulate |
			aiProcess_ConvertToLeftHanded);

		if (pScene == nullptr)
			return;

		uint32_t numLights = pScene->mNumLights;
		if (pScene->HasLights())
		{
			for (int i = 0; i < numLights; i++)
			{
				aiLight* light = pScene->mLights[i];
				auto ent = scene.AddEntity(light->mName.C_Str());
				switch (light->mType)
				{
					case aiLightSourceType::aiLightSource_DIRECTIONAL:
						ent->AddComponent(std::make_unique<DirectionalLightComponent>());
						LoadDirLight(light, ent.get());
						break;
					case aiLightSourceType::aiLightSource_POINT:
						ent->AddComponent(std::make_unique<PointLightComponent>());
						LoadPointLight(light, ent.get());
						break;
					case aiLightSourceType::aiLightSource_SPOT:
						LoadSpotLight(light, ent.get());
						ent->AddComponent(std::make_unique<SpotLightComponent>());
						break;


				}
			}





		}
	}


	static float CalculateRadiusFromAttenuation(
		float constant,
		float linear,
		float quadratic,
		float cutoff = 0.01f
	)
	{
		// attenuation = 1 / (constant + linear * d + quadratic * d * d)
		// Solve distance where attenuation reaches cutoff.

		const float target = 1.0f / cutoff;

		if (quadratic > 0.000001f)
		{
			float discriminant =
				linear * linear -
				4.0f * quadratic * (constant - target);

			if (discriminant < 0.0f)
				return 100.0f;

			return (-linear + std::sqrt(discriminant)) / (2.0f * quadratic);
		}

		if (linear > 0.000001f)
			return (target - constant) / linear;

		return 100.0f;
	}
	static XMFLOAT3 ToFloat3(const aiVector3D& v)
	{
		return XMFLOAT3(v.x, v.y, v.z);
	}

	static XMFLOAT3 ToFloat3(const aiColor3D& c)
	{
		return XMFLOAT3(c.r, c.g, c.b);
	}

	static XMFLOAT3 SafeNormalizeFloat3(const XMFLOAT3& value, const XMFLOAT3& fallback)
	{
		XMVECTOR v = XMLoadFloat3(&value);

		XMVECTOR lenSq = XMVector3LengthSq(v);
		float len = XMVectorGetX(lenSq);

		if (len <= 0.000001f)
			return fallback;

		v = XMVector3Normalize(v);

		XMFLOAT3 result;
		XMStoreFloat3(&result, v);
		return result;
	}
	void LoadLightsFromScene::LoadDirLight(aiLight* light, Entity* ent)
	{
		auto lightcomp = ent->GetComponent<DirectionalLightComponent>();

		if (!light || !lightcomp)
			return;

		lightcomp->Radiance = ToFloat3(light->mColorDiffuse);

		XMFLOAT3 direction = ToFloat3(light->mDirection);

		lightcomp->Direction = direction;
	}
	void LoadLightsFromScene::LoadPointLight(aiLight* light, Entity* ent)
	{
		auto lightcomp = ent->GetComponent<PointLightComponent>();
		auto transform = ent->GetComponent<TransformComponent>();

		if (!light || !lightcomp || !transform)
			return;

		lightcomp->Radiance = ToFloat3(light->mColorDiffuse);

		XMFLOAT3 position = ToFloat3(light->mPosition);
		transform->Position = position;

		lightcomp->Radius = CalculateRadiusFromAttenuation(
			light->mAttenuationConstant,
			light->mAttenuationLinear,
			light->mAttenuationQuadratic
		);
	}
	void LoadLightsFromScene::LoadSpotLight(aiLight* light, Entity* ent)
	{
		auto lightcomp = ent->GetComponent<SpotLightComponent>();
		auto transform = ent->GetComponent<TransformComponent>();

		if (!light || !lightcomp || !transform)
			return;

		lightcomp->Radiance = ToFloat3(light->mColorDiffuse);

		XMFLOAT3 position = ToFloat3(light->mPosition);
		XMFLOAT3 direction = ToFloat3(light->mDirection);

		transform->Position = (position);

		lightcomp->Direction = SafeNormalizeFloat3(
			direction,
			XMFLOAT3(0.0f, -1.0f, 0.0f)
		);

		// Store as radians if your shader expects radians.
		lightcomp->InnerCutoff = light->mAngleInnerCone;
		lightcomp->OuterCutoff = light->mAngleOuterCone;

		lightcomp->Radius = CalculateRadiusFromAttenuation(
			light->mAttenuationConstant,
			light->mAttenuationLinear,
			light->mAttenuationQuadratic
		);
	}
}