#include "pch.h"
#include "DDGIPass.h"

namespace Engine
{
	namespace
	{
		void DDGILog(const std::string& msg)
		{
			OutputDebugStringA(("[DDGI] " + msg + "\n").c_str());
		}

		bool MakeAtlas(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT fmt,
			Microsoft::WRL::ComPtr<ID3D11Texture2D>& tex,
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,
			Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>& uav)
		{
			tex.Reset(); srv.Reset(); uav.Reset();
			D3D11_TEXTURE2D_DESC d = {};
			d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
			d.Format = fmt; d.SampleDesc.Count = 1;
			d.Usage = D3D11_USAGE_DEFAULT;
			d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			return SUCCEEDED(device->CreateTexture2D(&d, nullptr, tex.GetAddressOf())) &&
				   SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf())) &&
				   SUCCEEDED(device->CreateUnorderedAccessView(tex.Get(), nullptr, uav.GetAddressOf()));
		}
	}

	bool DDGIPass::Initialize(ID3D11Device* device)
	{
		return false;
	}

	bool DDGIPass::Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext)
	{
		m_Device = device;

		if (!m_TraceCS.Initialize(device, Project::GetEditorShaderPath("DDGITrace_c.cso").wstring().c_str()))
			return false;
		if (!m_BlendCS.Initialize(device, Project::GetEditorShaderPath("DDGIBlend_c.cso").wstring().c_str()))
			return false;

		COM_ERROR_IF_FAILED(m_CB.Initialize(device, deviceContext), "Failed to create DDGI constant buffer");

		D3D11_SAMPLER_DESC s = {};
		s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		s.ComparisonFunc = D3D11_COMPARISON_NEVER;
		s.MaxLOD = D3D11_FLOAT32_MAX;
		if (FAILED(device->CreateSamplerState(&s, m_Sampler.GetAddressOf())))
			return false;

		D3D11_QUERY_DESC disjoint = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
		D3D11_QUERY_DESC stamp = { D3D11_QUERY_TIMESTAMP, 0 };
		for (int i = 0; i < TIMER_FRAMES; ++i)
		{
			device->CreateQuery(&disjoint, m_TimerDisjoint[i].ReleaseAndGetAddressOf());
			device->CreateQuery(&stamp, m_TimerStart[i].ReleaseAndGetAddressOf());
			device->CreateQuery(&stamp, m_TimerEnd[i].ReleaseAndGetAddressOf());
		}
		return true;
	}

	bool DDGIPass::SetupGrid(XMFLOAT3 bmin, XMFLOAT3 bmax)
	{
		m_GridReady = false;
		m_HistoryValid = false;

		float spacing = std::max(m_Spacing, 0.01f);
		const float ext[3] = { bmax.x - bmin.x, bmax.y - bmin.y, bmax.z - bmin.z };

		// Grow the spacing until the probe count fits.
		for (;;)
		{
			uint64_t total = 1;
			for (int a = 0; a < 3; ++a)
			{
				m_Counts[a] = std::max(2u, static_cast<uint32_t>(std::floor(ext[a] / spacing)));
				total *= m_Counts[a];
			}
			if (total <= MAX_PROBES)
				break;
			spacing *= 1.1f;
		}
		m_Spacing = spacing;
		m_ProbeCount = m_Counts[0] * m_Counts[1] * m_Counts[2];

		// Centre the grid in the bounds (first probe half a cell in from the edge,
		// so the bottom layer floats above the floor instead of lying in it).
		const float span[3] = { (m_Counts[0] - 1) * spacing, (m_Counts[1] - 1) * spacing, (m_Counts[2] - 1) * spacing };
		m_GridMin = { bmin.x + (ext[0] - span[0]) * 0.5f,
					  bmin.y + (ext[1] - span[1]) * 0.5f,
					  bmin.z + (ext[2] - span[2]) * 0.5f };

		m_TilesPerRow = static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(m_ProbeCount))));
		const uint32_t rows = (m_ProbeCount + m_TilesPerRow - 1) / m_TilesPerRow;
		const UINT irrW = m_TilesPerRow * 10, irrH = rows * 10;
		const UINT distW = m_TilesPerRow * 18, distH = rows * 18;
		m_IrrAtlasSize = { static_cast<float>(irrW), static_cast<float>(irrH) };
		m_DistAtlasSize = { static_cast<float>(distW), static_cast<float>(distH) };

		for (int i = 0; i < 2; ++i)
		{
			if (!MakeAtlas(m_Device, irrW, irrH, DXGI_FORMAT_R16G16B16A16_FLOAT, m_IrrTex[i], m_IrrSRV[i], m_IrrUAV[i]) ||
				!MakeAtlas(m_Device, distW, distH, DXGI_FORMAT_R16G16_FLOAT, m_DistTex[i], m_DistSRV[i], m_DistUAV[i]))
			{
				DDGILog("failed to create probe atlases");
				return false;
			}
		}

		// Ray results: probes * MAX_RAYS float4
		m_RayBuffer.Reset(); m_RaySRV.Reset(); m_RayUAV.Reset();
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = static_cast<UINT>(sizeof(XMFLOAT4) * m_ProbeCount * MAX_RAYS);
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(XMFLOAT4);
		if (FAILED(m_Device->CreateBuffer(&bd, nullptr, m_RayBuffer.GetAddressOf())))
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
		sd.Format = DXGI_FORMAT_UNKNOWN;
		sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		sd.Buffer.NumElements = m_ProbeCount * MAX_RAYS;
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
		ud.Format = DXGI_FORMAT_UNKNOWN;
		ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		ud.Buffer.NumElements = m_ProbeCount * MAX_RAYS;
		if (FAILED(m_Device->CreateShaderResourceView(m_RayBuffer.Get(), &sd, m_RaySRV.GetAddressOf())) ||
			FAILED(m_Device->CreateUnorderedAccessView(m_RayBuffer.Get(), &ud, m_RayUAV.GetAddressOf())))
			return false;

		m_Current = 0;
		m_GridReady = true;
		m_GridDirty = false;
		DDGILog("grid " + std::to_string(m_Counts[0]) + " x " + std::to_string(m_Counts[1]) + " x " + std::to_string(m_Counts[2]) +
			" = " + std::to_string(m_ProbeCount) + " probes, spacing " + std::to_string(m_Spacing));
		return true;
	}

	void DDGIPass::ReadTimer(ID3D11DeviceContext* context)
	{
		const int i = (m_TimerIndex + 1) % TIMER_FRAMES;
		if (!m_TimerIssued[i] || !m_TimerDisjoint[i])
			return;
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
		UINT64 t0 = 0, t1 = 0;
		if (context->GetData(m_TimerDisjoint[i].Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
		if (context->GetData(m_TimerStart[i].Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
		if (context->GetData(m_TimerEnd[i].Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
		m_TimerIssued[i] = false;
		if (!dj.Disjoint && dj.Frequency && t1 >= t0)
			m_GpuMs = static_cast<float>(double(t1 - t0) / double(dj.Frequency) * 1000.0);
	}

	void DDGIPass::Update(Graphics* gfx, Scene& scene, RayTracedShadowPass& bvh, XMFLOAT3 sunDir, XMFLOAT3 sunRadiance)
	{
		m_Active = false;
		if (!m_Enabled)
		{
			m_HistoryValid = false;
			return;
		}

		ID3D11DeviceContext* context = gfx->GetDeviceContext();

		bvh.EnsureAccel(scene, gfx->GetDevice());
		if (bvh.GetNodeCount() == 0 || !bvh.GetTriAlbedoSRV())
			return;

		if (!m_GridReady || m_GridDirty)
		{
			if (!SetupGrid(bvh.GetBoundsMin(), bvh.GetBoundsMax()))
				return;
		}
		if (bvh.GetBVHVersion() != m_LastBVHVersion)
		{
			m_LastBVHVersion = bvh.GetBVHVersion();
			m_HistoryValid = false;
		}

		const uint32_t rays = static_cast<uint32_t>(std::clamp(m_RaysPerProbe, 16, static_cast<int>(MAX_RAYS)));

		// Random rotation of the ray pattern each frame, so over time every direction is covered.
		std::uniform_real_distribution<float> U(0.0f, 1.0f);
		float u1 = U(m_Rng), u2 = U(m_Rng) * XM_2PI, u3 = U(m_Rng) * XM_2PI;
		XMVECTOR q = XMVectorSet(std::sqrt(1 - u1) * std::sin(u2), std::sqrt(1 - u1) * std::cos(u2),
								 std::sqrt(u1) * std::sin(u3), std::sqrt(u1) * std::cos(u3));

		const int prev = m_Current;
		const int cur = 1 - m_Current;

		DDGIVolumeCB& cb = m_CB.data;
		cb.GridMin = m_GridMin;
		cb.Spacing = m_Spacing;
		cb.CountX = m_Counts[0]; cb.CountY = m_Counts[1]; cb.CountZ = m_Counts[2];
		cb.TilesPerRow = m_TilesPerRow;
		cb.IrrAtlasSize = m_IrrAtlasSize;
		cb.DistAtlasSize = m_DistAtlasSize;
		cb.NormalBias = m_NormalBias;
		cb.ViewBias = m_ViewBias;
		cb.Enabled = 1;
		cb.RaysPerProbe = rays;
		cb.MaxRayDistance = 10000.0f;
		cb.MaxDistStored = m_Spacing * 1.5f * 1.7320508f; // a bit past the cell diagonal
		cb.Hysteresis = std::clamp(m_Hysteresis, 0.0f, 0.999f);
		cb.DistHysteresis = std::clamp(m_DistHysteresis, 0.0f, 0.999f);
		cb.SkyColor = { m_SkyColor.x * m_SkyIntensity, m_SkyColor.y * m_SkyIntensity, m_SkyColor.z * m_SkyIntensity };
		cb.HistoryValid = m_HistoryValid ? 1u : 0u;
		cb.SunDir = sunDir;
		cb.MaxSteps = static_cast<uint32_t>(std::max(64, m_MaxSteps));
		cb.SunRadiance = sunRadiance;
		cb.BounceScale = std::max(0.0f, m_BounceScale);
		cb.RayRotation = XMMatrixTranspose(XMMatrixRotationQuaternion(XMQuaternionNormalize(q)));
		m_CB.ApplyChanges();

		ReadTimer(context);
		const bool timing = m_TimerDisjoint[m_TimerIndex] != nullptr;
		if (timing)
		{
			context->Begin(m_TimerDisjoint[m_TimerIndex].Get());
			context->End(m_TimerStart[m_TimerIndex].Get());
		}

		ID3D11ShaderResourceView* nullSRV[5] = {};
		ID3D11UnorderedAccessView* nullUAV[2] = {};
		UINT counts[2] = { UINT(-1), UINT(-1) };

		// The lighting pass reads the atlases at t19/t20: make sure they're not still bound.
		context->PSSetShaderResources(19, 2, nullSRV);

		ID3D11Buffer* cbs[] = { nullptr, m_CB.Get() }; // b1
		context->CSSetConstantBuffers(0, 2, cbs);
		context->CSSetSamplers(0, 1, m_Sampler.GetAddressOf());

		// ---- 1. Trace ----
		{
			ID3D11ShaderResourceView* srvs[] =
			{
				bvh.GetNodeSRV(),        // t0
				bvh.GetTriSRV(),         // t1
				bvh.GetTriAlbedoSRV(),   // t2
				m_IrrSRV[prev].Get(),    // t3 (last frame, for multi-bounce)
				m_DistSRV[prev].Get()    // t4
			};
			context->CSSetShaderResources(0, 5, srvs);
			context->CSSetUnorderedAccessViews(0, 1, m_RayUAV.GetAddressOf(), counts);
			context->CSSetShader(m_TraceCS.GetShader(), nullptr, 0);
			context->Dispatch((rays + 63) / 64, m_ProbeCount, 1);
			context->CSSetUnorderedAccessViews(0, 1, nullUAV, counts);
			context->CSSetShaderResources(0, 5, nullSRV);
		}

		// ---- 2. Blend into the probe atlases ----
		{
			ID3D11ShaderResourceView* srvs[] =
			{
				m_RaySRV.Get(),          // t0
				nullptr, nullptr,
				m_IrrSRV[prev].Get(),    // t3 history
				m_DistSRV[prev].Get()    // t4 history
			};
			context->CSSetShaderResources(0, 5, srvs);
			ID3D11UnorderedAccessView* uavs[2] = { m_IrrUAV[cur].Get(), m_DistUAV[cur].Get() };
			context->CSSetUnorderedAccessViews(0, 2, uavs, counts);
			context->CSSetShader(m_BlendCS.GetShader(), nullptr, 0);
			context->Dispatch(m_ProbeCount, 1, 1);
			context->CSSetUnorderedAccessViews(0, 2, nullUAV, counts);
			context->CSSetShaderResources(0, 5, nullSRV);
		}

		context->CSSetShader(nullptr, nullptr, 0);

		if (timing)
		{
			context->End(m_TimerEnd[m_TimerIndex].Get());
			context->End(m_TimerDisjoint[m_TimerIndex].Get());
			m_TimerIssued[m_TimerIndex] = true;
			m_TimerIndex = (m_TimerIndex + 1) % TIMER_FRAMES;
		}

		m_Current = cur;
		m_HistoryValid = true;
		m_Active = true;
	}

	void DDGIPass::Draw(Graphics* gfx)
	{
	}

	void DDGIPass::ImGuiPass()
	{
		ImGui::Begin("DDGI");
		if (ImGui::Checkbox("Enabled", &m_Enabled))
			m_HistoryValid = false;
		ImGui::Text("GPU: %.2f ms   probes %u (%u x %u x %u)   rays/frame %u",
			m_GpuMs, m_ProbeCount, m_Counts[0], m_Counts[1], m_Counts[2],
			m_ProbeCount * static_cast<uint32_t>(std::clamp(m_RaysPerProbe, 16, static_cast<int>(MAX_RAYS))));

		if (ImGui::DragFloat("Probe spacing", &m_Spacing, 0.25f, 1.0f, 100.0f))
			m_GridDirty = true;
		ImGui::SliderInt("Rays per probe", &m_RaysPerProbe, 16, static_cast<int>(MAX_RAYS));
		ImGui::SliderFloat("Hysteresis (smoothing)", &m_Hysteresis, 0.0f, 0.995f);
		ImGui::SliderFloat("Distance hysteresis", &m_DistHysteresis, 0.0f, 0.995f);
		ImGui::DragFloat("Normal bias", &m_NormalBias, 0.05f, 0.0f, 20.0f);
		ImGui::DragFloat("View bias", &m_ViewBias, 0.05f, 0.0f, 20.0f);
		ImGui::ColorEdit3("Sky colour", &m_SkyColor.x);
		ImGui::DragFloat("Sky intensity", &m_SkyIntensity, 0.05f, 0.0f, 100.0f);
		ImGui::SliderFloat("Bounce strength", &m_BounceScale, 0.0f, 1.0f);
		ImGui::SliderInt("Max steps per ray", &m_MaxSteps, 64, 4096);
		if (ImGui::Button("Reset probes"))
			m_HistoryValid = false;

		if (m_IrrSRV[m_Current])
		{
			ImGui::Text("Irradiance atlas (%.0f x %.0f)", m_IrrAtlasSize.x, m_IrrAtlasSize.y);
			float w = 300.0f;
			float h = w * (m_IrrAtlasSize.y / std::max(1.0f, m_IrrAtlasSize.x));
			ImGui::Image((ImTextureID)m_IrrSRV[m_Current].Get(), ImVec2(w, h));
		}
		ImGui::End();
	}

	std::vector<ID3D11ShaderResourceView*> DDGIPass::GetSRVRenderTarget()
	{
		return { m_IrrSRV[m_Current].Get() };
	}
}
