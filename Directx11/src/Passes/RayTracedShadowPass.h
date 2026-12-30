#pragma once
#include "BasePass.h"
#include "GBufferPass.h"
#include "Scene\Scene.h"

namespace Engine
{
	// ---- GPU layouts (must match RayTracedShadows_c.hlsl) ----

	// Each node stores both children's boxes, so the shader tests two boxes per fetch.
	// Per child: Count > 0 -> leaf, Index = first triangle, Count triangles.
	//            Count == 0 -> inner node, Index = node index.  Index == -1 -> no child.
	struct alignas(16) RTBVHNode
	{
		XMFLOAT3 LMin;
		int32_t  LIndex;
		XMFLOAT3 LMax;
		uint32_t LCount;
		XMFLOAT3 RMin;
		int32_t  RIndex;
		XMFLOAT3 RMax;
		uint32_t RCount;
	};
	static_assert(sizeof(RTBVHNode) == 64, "RTBVHNode must be 64 bytes");

	// Compressed GPU node (48 bytes instead of 64). Child boxes are 8-bit offsets inside
	// this node's box (Origin + q * Scale), always rounded OUTWARDS so they can only grow:
	// hit/miss results are identical to the full-precision tree, only cost changes.
	// Child info: 0xFFFFFFFF = no child, else (count << 27) | index; count 0 = inner node.
	struct alignas(16) RTQNode
	{
		XMFLOAT3 Origin;
		uint32_t LInfo;
		XMFLOAT3 Scale;
		uint32_t RInfo;
		uint32_t Q[4]; // L min xyz, L max xyz, R min xyz, R max xyz (8 bits each), Q[3] unused
	};
	static_assert(sizeof(RTQNode) == 48, "RTQNode must be 48 bytes");

	// v0 and the two edges, precomputed for Moller-Trumbore.
	struct alignas(16) RTTriangle
	{
		XMFLOAT4 V0;
		XMFLOAT4 E1;
		XMFLOAT4 E2;
	};
	static_assert(sizeof(RTTriangle) == 48, "RTTriangle must be 48 bytes");

	struct alignas(16) RTShadowCB
	{
		uint32_t Width;          // shadow mask size
		uint32_t Height;
		float NormalBias;        // push ray origin off the surface
		float ConeAngle;         // radians, 0 = hard shadows

		XMFLOAT3 LightDir;       // direction the light travels
		uint32_t FrameIndex;

		uint32_t SamplesPerPixel;
		uint32_t NodeCount;
		float MaxDistance;
		uint32_t Downscale;      // 1 = full res, 2 = half res

		uint32_t DebugMode;      // 0 = shadows, 1 = traversal cost heatmap, 2 = raw ray hits
		uint32_t MaxSteps;       // cap on node visits per ray (stops pathological rays)
		float HeatScale;         // node visits that map to full red in debug mode 1
		uint32_t TemporalMode;   // 1 = trace 1/4 of pixels per frame, reproject the rest

		XMFLOAT3 PrevCamPos;
		uint32_t HistoryValid;   // 0 after a reset (camera cut, light change, rebuild...)

		XMFLOAT3 CamPos;
		uint32_t Phase;          // which pixel of each 2x2 block is traced this frame

		XMMATRIX PrevViewProj;   // transposed, like the other matrices in the engine

		float TemporalAlpha;     // blend for soft shadows (new sample weight)
		float DistTolerance;     // relative distance check for reprojection
		float Pad1;
		float Pad2;
	};

	// Software ray-traced sun shadows: a world-space BVH over every static mesh
	// in the scene, traced in a compute shader from the G-buffer positions.
	// Output: a visibility mask (1 = lit, 0 = shadowed) the lighting pass samples.
	class RayTracedShadowPass : public BasePass
	{
	public:
		bool Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext);

		// Builds (or rebuilds) the BVH from all static meshes. Called automatically
		// on first use and when the scene changes; call again if static objects move.
		void BuildAccel(Scene& scene, ID3D11Device* device);
		void RequestRebuild() { m_NeedsRebuild = true; }

		// lightDir = direction the light travels (DirectionalLightComponent::Direction).
		void Draw(Graphics* gfx, Scene& scene, const GBufferSRV& gbuffer, XMFLOAT3 lightDir);

		ID3D11ShaderResourceView* GetShadowMaskSRV() const { return m_MaskSRV.Get(); }

		// ---- Shared BVH (used by the DDGI pass too) ----
		// Builds the BVH if it hasn't been built for this scene yet (even if shadows are off).
		void EnsureAccel(Scene& scene, ID3D11Device* device)
		{
			if (m_NeedsRebuild || m_LastScene != &scene)
				BuildAccel(scene, device);
		}
		ID3D11ShaderResourceView* GetNodeSRV() const { return m_NodeSRV.Get(); }
		ID3D11ShaderResourceView* GetTriSRV() const { return m_TriSRV.Get(); }
		ID3D11ShaderResourceView* GetTriAlbedoSRV() const { return m_TriAlbedoSRV.Get(); }
		uint32_t GetNodeCount() const { return m_NodeCount; }
		uint32_t GetBVHVersion() const { return m_BVHVersion; } // changes on every rebuild
		XMFLOAT3 GetBoundsMin() const { return m_RootMin; }
		XMFLOAT3 GetBoundsMax() const { return m_RootMax; }
		bool IsEnabled() const { return m_Enabled && m_NodeCount > 0; }
		uint32_t GetDownscale() const { return m_Downscale; }

		void ImGuiPass() override;
		std::vector<ID3D11ShaderResourceView*> GetSRVRenderTarget() override;

	private:
		bool Initialize(ID3D11Device* device) override;
		void Draw(Graphics* gfx) override;
		bool CreateMask(ID3D11Device* device);
		void CreateTimers(ID3D11Device* device);
		void ReadTimers(ID3D11DeviceContext* context);
		void ProbeCentrePixel(ID3D11DeviceContext* context, const GBufferSRV& gbuffer, XMFLOAT3 lightDir);
		void WriteDebugDump(ID3D11DeviceContext* context, const GBufferSRV& gbuffer, XMFLOAT3 lightDir);
		bool m_AutoDump = false; // debug only: the readback stalls the GPU every 2 s
		uint32_t m_DumpCounter = 0;
		std::string m_DumpPath;

		// CPU copies of the BVH (for the centre-pixel probe)
		std::vector<RTBVHNode> m_CpuNodes;
		std::vector<RTTriangle> m_CpuTris;
		XMFLOAT3 m_RootMin = { 0, 0, 0 };
		XMFLOAT3 m_RootMax = { 0, 0, 0 };
		bool m_ProbeRequested = false;
		std::string m_ProbeText;
		std::string m_BuildLog;
		bool m_IncludeDynamic = false;
		int m_DebugMode = 0;
		int m_MaxSteps = 1024;
		float m_HeatScale = 256.0f;

		// GPU timing (ring of 3 so we never stall waiting for results)
		static constexpr int TIMER_FRAMES = 3;
		Microsoft::WRL::ComPtr<ID3D11Query> m_TimerDisjoint[TIMER_FRAMES];
		Microsoft::WRL::ComPtr<ID3D11Query> m_TimerStart[TIMER_FRAMES];
		Microsoft::WRL::ComPtr<ID3D11Query> m_TimerEnd[TIMER_FRAMES];
		bool m_TimerIssued[TIMER_FRAMES] = {};
		int m_TimerIndex = 0;
		float m_GpuMs = 0.0f;
		float m_GpuMsAvg = 0.0f;

		ID3D11Device* m_Device = nullptr;
		ComputeShader m_ShadowCS;
		ConstantBuffer<RTShadowCB> m_CB;

		Microsoft::WRL::ComPtr<ID3D11Buffer> m_NodeBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_NodeSRV;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_TriBuffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_TriSRV;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_TriAlbedoBuffer;            // float4 per triangle, same order as m_TriBuffer
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_TriAlbedoSRV;
		uint32_t m_BVHVersion = 0;

		// Ping-pong pairs for temporal reuse: [current] is written, [1 - current] is history.
		// Mask = visibility, Dist = distance to the camera (to reject disoccluded history).
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_MaskTex[2];
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_MaskSRVs[2];
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_MaskUAVs[2];
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_DistTex[2];
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_DistSRVs[2];
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_DistUAVs[2];
		int m_Current = 0;

		// Aliases of the mask written most recently (what the lighting pass reads).
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_MaskTexture;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_MaskSRV;
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_MaskUAV;

		// Temporal state
		bool m_Temporal = true;
		bool m_HistoryValid = false;
		XMMATRIX m_PrevViewProj = XMMatrixIdentity();
		XMFLOAT3 m_PrevCamPos = { 0, 0, 0 };
		XMFLOAT3 m_PrevLightDir = { 0, 0, 0 };
		float m_PrevBias = -1.0f;
		float m_TemporalAlpha = 0.25f;
		float m_DistTolerance = 0.02f;
		uint32_t m_TracedFraction = 100; // for the UI
		uint32_t m_MaskWidth = 0;
		uint32_t m_MaskHeight = 0;

		uint32_t m_NodeCount = 0;
		uint32_t m_TriCount = 0;
		uint32_t m_LeafCount = 0;
		uint32_t m_MaxDepth = 0;
		float m_BuildMs = 0.0f;
		bool m_NeedsRebuild = true;
		Scene* m_LastScene = nullptr;
		uint32_t m_FrameIndex = 0;

		// Settings (Ray Traced Shadows window)
		bool m_Enabled = true;
		uint32_t m_Downscale = 2;           // half res by default (bilateral upsample in the lighting pass)
		float m_NormalBias = 0.05f;
		float m_ConeAngleDegrees = 0.0f; // > 0 for soft shadows (needs more samples)
		int m_SamplesPerPixel = 1;
		float m_MaxDistance = 1000.0f;
		int m_MaxLeafTris = 4;
	};
}
