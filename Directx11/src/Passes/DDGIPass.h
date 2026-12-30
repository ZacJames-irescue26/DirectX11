#pragma once
#include "BasePass.h"
#include "RayTracedShadowPass.h"
#include <random>

namespace Engine
{
	// Must match cbuffer DDGIVolumeCB in Shader/include/DDGICommon.hlsli.
	struct alignas(16) DDGIVolumeCB
	{
		XMFLOAT3 GridMin;
		float Spacing;

		uint32_t CountX, CountY, CountZ;
		uint32_t TilesPerRow;

		XMFLOAT2 IrrAtlasSize;
		XMFLOAT2 DistAtlasSize;

		float NormalBias;
		float ViewBias;
		uint32_t Enabled;
		uint32_t RaysPerProbe;

		float MaxRayDistance;
		float MaxDistStored;
		float Hysteresis;
		float DistHysteresis;

		XMFLOAT3 SkyColor;
		uint32_t HistoryValid;

		XMFLOAT3 SunDir;
		uint32_t MaxSteps;

		XMFLOAT3 SunRadiance;
		float BounceScale;

		XMMATRIX RayRotation;
	};

	// Ray-traced probe GI (DDGI-style): a grid of probes, each tracing rays through the
	// shared BVH every frame. Each probe keeps an octahedral irradiance map (what light
	// arrives from each direction) and a distance map (how far the nearest surface is in
	// each direction, used to stop light leaking through walls).
	class DDGIPass : public BasePass
	{
	public:
		bool Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext);

		// sunDir = direction the light travels, sunRadiance = DirectionalLightComponent::Radiance.
		void Update(Graphics* gfx, Scene& scene, RayTracedShadowPass& bvh, XMFLOAT3 sunDir, XMFLOAT3 sunRadiance);

		bool IsActive() const { return m_Enabled && m_Active; }
		ID3D11ShaderResourceView* GetIrradianceSRV() const { return m_IrrSRV[m_Current].Get(); }
		ID3D11ShaderResourceView* GetDistanceSRV() const { return m_DistSRV[m_Current].Get(); }
		ID3D11Buffer* GetVolumeCB() const { return m_CB.Get(); }

		void ImGuiPass() override;
		std::vector<ID3D11ShaderResourceView*> GetSRVRenderTarget() override;

	private:
		bool Initialize(ID3D11Device* device) override;
		void Draw(Graphics* gfx) override;
		bool SetupGrid(XMFLOAT3 boundsMin, XMFLOAT3 boundsMax);
		void ReadTimer(ID3D11DeviceContext* context);

		ID3D11Device* m_Device = nullptr;
		ComputeShader m_TraceCS;
		ComputeShader m_BlendCS;
		ConstantBuffer<DDGIVolumeCB> m_CB;
		Microsoft::WRL::ComPtr<ID3D11SamplerState> m_Sampler;

		// Probe atlases, ping-pong ([m_Current] = latest)
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_IrrTex[2];
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_IrrSRV[2];
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_IrrUAV[2];
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_DistTex[2];
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_DistSRV[2];
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_DistUAV[2];
		int m_Current = 0;

		// Per-ray results (radiance + distance), probes * MAX_RAYS
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_RayBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_RaySRV;
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_RayUAV;

		// Grid
		XMFLOAT3 m_GridMin = { 0, 0, 0 };
		uint32_t m_Counts[3] = { 0, 0, 0 };
		uint32_t m_ProbeCount = 0;
		uint32_t m_TilesPerRow = 0;
		XMFLOAT2 m_IrrAtlasSize = { 0, 0 };
		XMFLOAT2 m_DistAtlasSize = { 0, 0 };
		bool m_GridReady = false;
		bool m_GridDirty = true;
		bool m_Active = false;
		bool m_HistoryValid = false;
		uint32_t m_LastBVHVersion = 0;
		std::mt19937 m_Rng{ 1234u };

		// GPU timing
		static constexpr int TIMER_FRAMES = 3;
		Microsoft::WRL::ComPtr<ID3D11Query> m_TimerDisjoint[TIMER_FRAMES];
		Microsoft::WRL::ComPtr<ID3D11Query> m_TimerStart[TIMER_FRAMES];
		Microsoft::WRL::ComPtr<ID3D11Query> m_TimerEnd[TIMER_FRAMES];
		bool m_TimerIssued[TIMER_FRAMES] = {};
		int m_TimerIndex = 0;
		float m_GpuMs = 0.0f;

		// Settings (DDGI window)
		static constexpr uint32_t MAX_RAYS = 256;
		static constexpr uint32_t MAX_PROBES = 16384;
		bool m_Enabled = true;
		float m_Spacing = 16.0f;
		int m_RaysPerProbe = 64;
		float m_Hysteresis = 0.97f;
		float m_DistHysteresis = 0.95f;
		float m_NormalBias = 0.5f;
		float m_ViewBias = 1.0f;
		XMFLOAT3 m_SkyColor = { 0.35f, 0.45f, 0.6f };
		float m_SkyIntensity = 1.0f;
		float m_BounceScale = 1.0f;
		int m_MaxSteps = 1024;
	};
}
