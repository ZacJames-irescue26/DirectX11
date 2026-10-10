#pragma once
#include "BasePass.h"
#include "illumination\Probe.h"
#include "src/Scene/Scene.h"
#include "Acceleration\Octree\Octree.h"
#include "illumination\SurfelGenerator.h"
namespace Engine
{
	
	class ProbeCubemapCreationPass : public BasePass
	{

	public:
		void ImGuiPass() override;


		std::vector<ID3D11ShaderResourceView*> GetSRVRenderTarget() override;
		
		bool Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext, uint32_t faceSize, const std::vector<Probe>& probes);
		Camera MakeCubemapFaceCamera(const XMFLOAT3& probePosition, int face, float nearPlane, float farPlane);
		bool CreateStagingTexture(ID3D11Device* device, ID3D11Texture2D* source, Microsoft::WRL::ComPtr<ID3D11Texture2D>& staging);
		void BeginFace(ID3D11DeviceContext* context, int face);
		void Draw(Graphics* gfx, const std::vector<Probe>& probes, Scene& scene);
	
		void GenerateAndMergeSurfelsFromCubemapCPU(ID3D11DeviceContext* context, const Probe& probe, uint32_t probeIndex, const XMMATRIX invViewProjCPU[6], Engine::SurfelBuilder& builder, int pixelStep, bool reversedZ, bool albedoIsSRGB);
		bool UploadMergedSurfelsToGPU(ID3D11Device* device, const std::vector<Surfel>& mergedSurfels);
		// Sorts surfels into bricks, builds each probe's brick list from what that probe saw, uploads everything.
		bool BuildBricksAndUpload(ID3D11Device* device, const std::vector<Surfel>& mergedSurfels, const std::vector<Probe>& probes);
		void LightSurfels(Graphics* gfx, ID3D11ShaderResourceView* ShadowSRV, XMMATRIX Lightspacematrix, XMFLOAT3 LightDir, XMFLOAT3 LightColor,
			ID3D11ShaderResourceView* PointLightsSRV = nullptr, uint32_t PointLightCount = 0,
			ID3D11ShaderResourceView* SpotLightsSRV = nullptr, uint32_t SpotLightCount = 0);
		void NormalizeAndAccumilate(Graphics* gfx);

		inline ID3D11ShaderResourceView* GetProbesSRV()
		{
			return ProbeSRV.Get();
		}
		

	private:
		bool Initialize(ID3D11Device* device) override;
		VertexShader m_ProbeGBuffer;
		PixelShader m_ProbeGBufferpixelShader;
		ComputeShader m_ProbeCS;
		ComputeShader m_SurfelLightingCS;
		ComputeShader m_AccumilateProbesCS;
		ComputeShader m_SurfelDirectCS;     // pass 1: light each surfel once
		ComputeShader m_GatherProbesCS;     // pass 2: each probe gathers from its bricks
		ConstantBuffer<Engine::ProbeGatherCB> m_ConstantBufferGather;
		ConstantBuffer<Engine::SurfelLocalLightsCB> m_ConstantBufferLocalLights;
		float LocalLightGIScale = 1.0f;

		// ---- Debug (Surfel GI window) ----
		void DebugReadback(ID3D11Device* device, ID3D11DeviceContext* context);
		ID3D11Device* m_Device = nullptr;
		ID3D11DeviceContext* m_Context = nullptr;
		uint32_t m_LastPointLightCount = 0;
		uint32_t m_LastSpotLightCount = 0;
		std::string m_DebugText;
		ConstantBuffer<Engine::SurfelCreation> m_ConstantBufferSurfelCreation;
		ConstantBuffer<Engine::ComputeLightCB> m_ConstantBufferSurfelLighting;
		ConstantBuffer<Engine::ComputeNormalizeCB> m_ConstantBufferProbeAccum;
		void Draw(Graphics* gfx) override;

		Microsoft::WRL::ComPtr < ID3D11Texture2D> NormalTexture;
		Microsoft::WRL::ComPtr < ID3D11RenderTargetView> NormalRTV[6];
		Microsoft::WRL::ComPtr < ID3D11ShaderResourceView> NormalSRV;
		Microsoft::WRL::ComPtr < ID3D11ShaderResourceView> ComputeNormalSRV;

		Microsoft::WRL::ComPtr < ID3D11Texture2D> AlbedoTexture;
		Microsoft::WRL::ComPtr < ID3D11RenderTargetView> AlbedoRTV[6];
		Microsoft::WRL::ComPtr < ID3D11ShaderResourceView> AlbedoSRV;
		Microsoft::WRL::ComPtr < ID3D11ShaderResourceView> ComputeAlbedoSRV;


		Microsoft::WRL::ComPtr<ID3D11DepthStencilView> DepthDSV[6];
		Microsoft::WRL::ComPtr<ID3D11Texture2D> DepthTexture;
		Microsoft::WRL::ComPtr < ID3D11ShaderResourceView> DepthSRV;
		Microsoft::WRL::ComPtr < ID3D11ShaderResourceView> ComputeDepthSRV;

		Microsoft::WRL::ComPtr < ID3D11DepthStencilState> DSS;

		Microsoft::WRL::ComPtr<ID3D11Buffer> GlobalSurfelBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GlobalSurfelSRV;

		uint32_t GlobalSurfelCount = 0;
		Microsoft::WRL::ComPtr<ID3D11Buffer> ProbePositionBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ProbePositionSRV;

		XMMATRIX InverseViewProjection[6];
		int FaceSize = 64;
		uint32_t probeCount = 0;
		float RadianceScale = 65536.0f;
		Microsoft::WRL::ComPtr<ID3D11Buffer> ProbeBuffer;
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> ProbeUAV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ProbeSRV;  


		Microsoft::WRL::ComPtr<ID3D11Buffer> ProbeAccumBuffer;
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> ProbeAccumUAV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ProbeAccumSRV;

		
		Microsoft::WRL::ComPtr<ID3D11Texture2D> AlbedoStaging;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> NormalStaging;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> DepthStaging;

		Microsoft::WRL::ComPtr<ID3D11SamplerState> shadowSampler;

		// ---- Surfel bricks ----
		// Per probe: indices (into the merged surfel list) of every surfel that probe captured.
		std::vector<std::vector<uint32_t>> m_ProbeVisibleSurfels;

		// Probes inside geometry see back faces; they're marked invalid (Probe.Pad0 = 0)
		// so the lighting shader ignores them.
		Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_NoCullRasterizer;
		std::vector<uint8_t> m_ProbeValid;
		float MaxBackfaceFraction = 0.1f;

		Microsoft::WRL::ComPtr<ID3D11Buffer> BrickBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> BrickSRV;
		Microsoft::WRL::ComPtr<ID3D11Buffer> ProbeBrickRangeBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ProbeBrickRangeSRV;
		Microsoft::WRL::ComPtr<ID3D11Buffer> ProbeBrickListBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ProbeBrickListSRV;

		Microsoft::WRL::ComPtr<ID3D11Buffer> SurfelRadianceBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> SurfelRadianceSRV;
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> SurfelRadianceUAV;

		uint32_t BrickCount = 0;
		uint32_t ProbeBrickListCount = 0;
		float BrickSize = 2.0f;              // world units per brick edge
		float ProbeInfluenceRadius = 40.0f;  // how far a surfel can light a probe
		float MaxSurfelArea = 0.125f;        // ~ pi * MergeDistance^2
	};




}