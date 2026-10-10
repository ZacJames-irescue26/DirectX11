#pragma once
#include "Scene\Scene.h"

namespace Engine
{

	class LoadLightsFromScene
	{
	public:
		static void LoadLights(Scene& scene, const std::string& filepath);

	private:
		static void LoadDirLight(aiLight* light, Entity* ent);
		static void LoadPointLight(aiLight* light, Entity* ent);
		static void LoadSpotLight(aiLight* light, Entity* ent);
		inline static std::string directory;
	};
}