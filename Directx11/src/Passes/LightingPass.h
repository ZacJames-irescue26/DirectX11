#pragma once
#include "BasePass.h"
#include "ShadowPass.h"
#include "GBufferPass.h"


namespace Engine
{
	constexpr UINT MAX_POINT_LIGHTS = 20;
	constexpr UINT MAX_SPOT_LIGHTS = 20;
	struct LightingSRVData
	{
		ID3D11ShaderResourceView* IrradianceSRV;
		ID3D11ShaderResourceView* HDRIFrameBufferSRV;
		ID3D11ShaderResourceView* PrefilteringSRV;
		ID3D11ShaderResourceView* BRDFSRV;
		ID3D11ShaderResourceView* DirShadowMapSRV;
		ID3D11ShaderResourceView* CascadeShadowMapSRV[4];
		ID3D11ShaderResourceView* ProbesSRV;

	};

	class LightingPass : public BasePass
	{

	public:
		bool Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext);

		void Draw(Scene& scene, Graphics* gfx, GBufferSRV bufSRV, LightingSRVData SRVData, uint32_t probeCount);
		void SetLightMatrixBuffers(ShadowPass& shadow);

		// Collects point/spot lights from the scene and uploads them. Call before
		// anything that reads them this frame (surfel GI); Draw calls it if you don't.
		void UploadPunctualLights(Scene& scene, ID3D11DeviceContext* context);

		// Ray-traced sun shadow mask (1 = lit). nullptr = use the shadow map instead.
		// DDGI probe GI. Pass nullptrs to turn it off (falls back to the old probe GI).
		void SetDDGI(ID3D11ShaderResourceView* irradiance, ID3D11ShaderResourceView* distance, ID3D11Buffer* volumeCB)
		{
			m_DDGIIrradiance = irradiance;
			m_DDGIDistance = distance;
			m_DDGIVolumeCB = volumeCB;
		}

		void SetRayTracedShadows(ID3D11ShaderResourceView* mask, uint32_t downscale)
		{
			m_RTShadowMask = mask;
			m_RTShadowDownscale = downscale;
		}
		ID3D11ShaderResourceView* GetPointLightSRV() const { return PointLightSRV.Get(); }
		ID3D11ShaderResourceView* GetSpotLightSRV() const { return SpotLightSRV.Get(); }
		uint32_t GetPointLightCount() const { return m_PointLightCount; }
		uint32_t GetSpotLightCount() const { return m_SpotLightCount; }

		void SetProbeGrid(XMFLOAT3 gridMin, float spacing, uint32_t cx, uint32_t cy, uint32_t cz)
		{
			m_GridMin = gridMin;
			m_GridSpacing = spacing;
			m_GridCount[0] = cx;
			m_GridCount[1] = cy;
			m_GridCount[2] = cz;
		}

		void ImGuiPass() override;

		inline XMFLOAT3 GetLightColor()
		{
			return LightColor;
		}
		std::vector<ID3D11ShaderResourceView*> GetSRVRenderTarget() override;

		private: 
		bool Initialize(ID3D11Device* device) override;
		void Draw(Graphics* gfx) override;
		Microsoft::WRL::ComPtr<ID3D11SamplerState> HDRIsamplerState;
		Microsoft::WRL::ComPtr < ID3D11SamplerState> shadowSampler = nullptr;
		Microsoft::WRL::ComPtr < ID3D11SamplerState> LightmapSampler;
		VertexBuffer<FullScreenQuad> m_FullScreenVertex;
		IndexBuffer m_FullScreenIndex;
		VertexShader m_DeferredvertexShader;
		PixelShader m_DeferredpixelShader;
		ConstantBuffer<DirectionalLightParams> m_lightparams;
		ConstantBuffer<CameraInfo> CameraInfoConstantBuffer;
		ConstantBuffer<ProbeVolumeCB> ProbeVolumeConstantBuffer;
		Microsoft::WRL::ComPtr < ID3D11Texture2D> FinalTexture;
		Microsoft::WRL::ComPtr < ID3D11RenderTargetView> FinalRTV;
		Microsoft::WRL::ComPtr < ID3D11ShaderResourceView> FinalSRV;
		Microsoft::WRL::ComPtr<ID3D11Buffer> PointLightBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> PointLightSRV;
		Microsoft::WRL::ComPtr<ID3D11Buffer> SpotLightBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  SpotLightSRV;
		ConstantBuffer<GPUDirectionalLight> DirectionalLightCB;
		ConstantBuffer<LightCountCB> m_LightCountCB;
		XMFLOAT3 LightColor = {10,10,10};
		bool useGI = true;
		bool ShowGIOnly =false;
		XMFLOAT3 m_GridMin = { 0,0,0 };
		float m_GridSpacing = 0.0f;
		uint32_t m_GridCount[3] = { 0,0,0 };
		float m_GINormalBias = 0.25f;
		float m_GIIntensity = 1.0f;
		uint32_t m_PointLightCount = 0;
		uint32_t m_SpotLightCount = 0;
		bool m_LightsUploadedThisFrame = false;
		ID3D11ShaderResourceView* m_RTShadowMask = nullptr;
		ID3D11ShaderResourceView* m_DDGIIrradiance = nullptr;
		ID3D11ShaderResourceView* m_DDGIDistance = nullptr;
		ID3D11Buffer* m_DDGIVolumeCB = nullptr;
		uint32_t m_RTShadowDownscale = 1;


	};
}