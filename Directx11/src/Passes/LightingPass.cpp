#include "pch.h"
#include "LightingPass.h"
#include "GBufferPass.h"
#include "InputElements.h"

namespace Engine
{

	bool LightingPass::Initialize(ID3D11Device* device)
	{
		D3D11_SAMPLER_DESC HDRIsampDesc = {};
		HDRIsampDesc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
		HDRIsampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		HDRIsampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		HDRIsampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		COM_ERROR_IF_FAILED(device->CreateSamplerState(&HDRIsampDesc, &HDRIsamplerState), "Failed to make hdri sampler");
	
		D3D11_SAMPLER_DESC sampDesc = {};
		sampDesc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
		sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
		sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
		sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;

		// Reversed depth:
		sampDesc.ComparisonFunc = D3D11_COMPARISON_GREATER_EQUAL;
		D3D11_SAMPLER_DESC desc{};
		desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
		desc.MinLOD = 0.0f;
		desc.MaxLOD = D3D11_FLOAT32_MAX;

		device->CreateSamplerState(&desc, LightmapSampler.GetAddressOf());
		// Outside the shadow map should be treated as lit.
		// For reversed depth, far/clear depth is 0, but for comparison sampling
		// a border of 0 can fail GREATER_EQUAL checks.
		// Use 0 if you want outside to be shadowed, 1 if you want outside lit.
		// Usually for shadow maps, outside should be lit:
		sampDesc.BorderColor[0] = 0.0f;
		sampDesc.BorderColor[1] = 0.0f;
		sampDesc.BorderColor[2] = 0.0f;
		sampDesc.BorderColor[3] = 0.0f;

		COM_ERROR_IF_FAILED(
			device->CreateSamplerState(&sampDesc, &shadowSampler),
			"Failed to create sampler"
		);
	
		if (!m_DeferredvertexShader.Initialize(device, Project::GetEditorShaderPath("DefferedVert_v.cso").wstring().c_str(), InputElements::FullScreenRectlayout, ARRAYSIZE(InputElements::FullScreenRectlayout)))
		{

			return false;
		}

		if (!m_DeferredpixelShader.Initialize(device, Project::GetEditorShaderPath("DefferedPixel_p.cso").wstring().c_str()))
		{
			return false;
		}
		std::vector<FullScreenQuad> vertices = {
			// Positions (x, y, z) and Texture coordinates (u, v)
			{XMFLOAT2(-1.0f,  1.0f), XMFLOAT2(0.0f, 0.0f)}, // Top-left
			{XMFLOAT2(1.0f,  1.0f),  XMFLOAT2(1.0f, 0.0f) }, // Top-right
			{XMFLOAT2(-1.0f, -1.0f), XMFLOAT2(0.0f, 1.0f) }, // Bottom-left
			{XMFLOAT2(1.0f, -1.0f),  XMFLOAT2(1.0f, 1.0f) }, // Bottom-right
		};

		COM_ERROR_IF_FAILED(m_FullScreenVertex.Initialize(device, vertices.data(), vertices.size()), "Failed to create vertex buffer");

		DWORD indices[] = {
			0, 1, 2, // First triangle
			2, 1, 3  // Second triangle
		};
		COM_ERROR_IF_FAILED(m_FullScreenIndex.Initialize(device, indices, 6), "Failed to initialize index buffer.");



		D3D11_TEXTURE2D_DESC textureDesc = {};
		textureDesc.Width = Graphics::windowWidth;
		textureDesc.Height = Graphics::windowHeight;
		textureDesc.MipLevels = 1;
		textureDesc.ArraySize = 1;
		textureDesc.SampleDesc.Count = 1;
		textureDesc.Usage = D3D11_USAGE_DEFAULT;
		textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

		// Texture for Position (32-bit floating point RGBA format to store position accurately)
		textureDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		device->CreateTexture2D(&textureDesc, nullptr, &FinalTexture);
		D3D11_RENDER_TARGET_VIEW_DESC renderTargetViewDesc = {};
		renderTargetViewDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		renderTargetViewDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		renderTargetViewDesc.Texture2D.MipSlice = 0;

		if (FAILED(device->CreateRenderTargetView(FinalTexture.Get(), &renderTargetViewDesc, &FinalRTV)))
		{
			std::cout << "Failed to create render target view" << std::endl;
		}
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		srvDesc.Texture2D.MostDetailedMip = 0;

		device->CreateShaderResourceView(FinalTexture.Get(), &srvDesc, &FinalSRV);


		Utils::CreateStructuredBuffer<GPUPointLight>(
			device,
			MAX_POINT_LIGHTS,
			PointLightBuffer,
			PointLightSRV
		);

		Utils::CreateStructuredBuffer<GPUSpotLight>(
			device,
			MAX_SPOT_LIGHTS,
			SpotLightBuffer,
			SpotLightSRV
		);


	}

	bool LightingPass::Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext)
	{
		Initialize(device);
		COM_ERROR_IF_FAILED(m_lightparams.Initialize(device, deviceContext), "Failed to initialize constant buffer.");

		COM_ERROR_IF_FAILED(CameraInfoConstantBuffer.Initialize(device, deviceContext) , "Failed to initialize constant buffer.");
		COM_ERROR_IF_FAILED(ProbeVolumeConstantBuffer.Initialize(device, deviceContext), "Failed to initialize constant buffer.");
		COM_ERROR_IF_FAILED(DirectionalLightCB.Initialize(device, deviceContext), "Failed to initialize constant buffer.");
		COM_ERROR_IF_FAILED(m_LightCountCB.Initialize(device, deviceContext), "Failed to initialize constant buffer.");
	
	}

	void LightingPass::Draw(Scene& scene, Graphics* gfx, GBufferSRV bufSRV, LightingSRVData SRVData, uint32_t probeCount)
	{
		D3D11_VIEWPORT viewport;
		viewport = {};
		viewport.TopLeftX = 0;
		viewport.TopLeftY = 0;
		viewport.Width = static_cast<float>(Graphics::windowWidth);
		viewport.Height = static_cast<float>(Graphics::windowHeight);
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;
		float bgcolor[] = { 0.0f, 0.0f, 0.0f, 1.0f };

		gfx->GetDeviceContext()->OMSetRenderTargets(1, FinalRTV.GetAddressOf(), nullptr);

		gfx->GetDeviceContext()->RSSetViewports(1, &viewport);
		gfx->SetRasterizerState();
		gfx->SetBlendState();
		gfx->GetDeviceContext()->OMSetDepthStencilState(gfx->depthStencilStateDisabled.Get(), 0);
		gfx->SetSamplers();
		gfx->GetDeviceContext()->PSSetSamplers(1, 1, HDRIsamplerState.GetAddressOf());
		gfx->GetDeviceContext()->PSSetSamplers(2, 1, shadowSampler.GetAddressOf());
		gfx->GetDeviceContext()->PSSetSamplers(3, 1, LightmapSampler.GetAddressOf());
		gfx->SetInputLayout(this->m_DeferredvertexShader.GetInputLayout());

		gfx->GetDeviceContext()->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		gfx->GetDeviceContext()->VSSetShader(m_DeferredvertexShader.GetShader(), NULL, 0);
		gfx->GetDeviceContext()->PSSetShader(m_DeferredpixelShader.GetShader(), NULL, 0);

		std::vector< ID3D11ShaderResourceView*> shaderresources = {
			bufSRV.m_normal,
			bufSRV.m_diffuse,
			bufSRV.m_Specular,
			bufSRV.m_position,
			SRVData.IrradianceSRV,
			SRVData.HDRIFrameBufferSRV,
			SRVData.PrefilteringSRV,
			SRVData.BRDFSRV,
			SRVData.CascadeShadowMapSRV[0],
			SRVData.CascadeShadowMapSRV[1],
			SRVData.CascadeShadowMapSRV[2],
			SRVData.CascadeShadowMapSRV[3],
			bufSRV.m_Depth,
			SRVData.DirShadowMapSRV,
			SRVData.ProbesSRV,
		};

		gfx->GetDeviceContext()->PSSetShaderResources(0, shaderresources.size(), shaderresources.data());



		gfx->SetPSConstantBuffers(0, 1, m_lightparams.GetAddressOf());
		CameraInfoConstantBuffer.data.CameraPosition = gfx->camera.GetPositionFloat3();
		CameraInfoConstantBuffer.data.InvProj = XMMatrixTranspose(XMMatrixInverse(nullptr, gfx->camera.GetProjectionMatrix()));
		CameraInfoConstantBuffer.data.InvView = XMMatrixTranspose(XMMatrixInverse(nullptr, gfx->camera.GetViewMatrix()));
		CameraInfoConstantBuffer.data.View = XMMatrixTranspose(gfx->camera.GetViewMatrix());

		CameraInfoConstantBuffer.ApplyChanges();
		gfx->SetPSConstantBuffers(1, 1, CameraInfoConstantBuffer.GetAddressOf());
		
		ProbeVolumeConstantBuffer.data.ProbeCount = probeCount;
		ProbeVolumeConstantBuffer.data.UseGI = useGI;
		ProbeVolumeConstantBuffer.data.ShowGIOnly = ShowGIOnly;
		ProbeVolumeConstantBuffer.data.GridMin = m_GridMin;
		ProbeVolumeConstantBuffer.data.GridSpacing = m_GridSpacing;
		ProbeVolumeConstantBuffer.data.GridCountX = m_GridCount[0];
		ProbeVolumeConstantBuffer.data.GridCountY = m_GridCount[1];
		ProbeVolumeConstantBuffer.data.GridCountZ = m_GridCount[2];
		ProbeVolumeConstantBuffer.data.NormalBias = m_GINormalBias;
		ProbeVolumeConstantBuffer.data.GIIntensity = m_GIIntensity;
		ProbeVolumeConstantBuffer.ApplyChanges();
		gfx->SetPSConstantBuffers(2, 1, ProbeVolumeConstantBuffer.GetAddressOf());
		

		// Point/spot lights are uploaded by UploadPunctualLights (Application calls it
		// earlier in the frame so the surfel GI pass can use them too).
		if (!m_LightsUploadedThisFrame)
			UploadPunctualLights(scene, gfx->GetDeviceContext());
		m_LightsUploadedThisFrame = false;
		bool FoundDirLight = false;
		bool FoundLightMap = false;
		m_LightCountCB.data.HasLightMap = false; // reset every frame, it was never cleared
		for (auto ent : scene.GetEntities())
		{

			if (ent->HasComponent<StaticMeshComponent>())
			{
				if (FoundLightMap)
					continue;
				auto mesh = ent->GetComponent<StaticMeshComponent>();
				if (!mesh)
					continue;
				if(!mesh->HasLightmap)
					continue;
				gfx->GetDeviceContext()->PSSetShaderResources(15, 1, mesh->m_Lightmap->GetTextureResourceViewAddress());
				m_LightCountCB.data.HasLightMap = true;
				FoundLightMap = true;
			}

			if (ent->HasComponent<DirectionalLightComponent>())
			{
				if (FoundDirLight)
					continue;
				
				auto dl = ent->GetComponent<DirectionalLightComponent>();

				DirectionalLightCB.data.Direction = dl->Direction;
				DirectionalLightCB.data.CastShadows = dl->CastShadows;
				DirectionalLightCB.data.Radiance = dl->Radiance;
				DirectionalLightCB.data.SoftShadows = dl->SoftShadows;

				DirectionalLightCB.ApplyChanges();
				gfx->SetPSConstantBuffers(3, 1, DirectionalLightCB.GetAddressOf());
				FoundDirLight = true;
			}
		}

		m_LightCountCB.data.PointLightCount = m_PointLightCount;
		m_LightCountCB.data.SpotLightCount = m_SpotLightCount;
		// Padding slot doubles as "RT shadows on": the mask downscale, or 0 for off.
		m_LightCountCB.data.LightCountPadding = m_RTShadowMask ? static_cast<float>(std::max(1u, m_RTShadowDownscale)) : 0.0f;

		m_LightCountCB.ApplyChanges();

		gfx->GetDeviceContext()->PSSetConstantBuffers(4,1, m_LightCountCB.GetAddressOf());

		gfx->GetDeviceContext()->PSSetShaderResources(16, 1, PointLightSRV.GetAddressOf());
		gfx->GetDeviceContext()->PSSetShaderResources(17, 1, SpotLightSRV.GetAddressOf());
		gfx->GetDeviceContext()->PSSetShaderResources(18, 1, &m_RTShadowMask);

		// DDGI (an unbound constant buffer reads as zeros, i.e. DDGIEnabled = 0)
		{
			ID3D11ShaderResourceView* ddgi[2] = { m_DDGIIrradiance, m_DDGIDistance };
			gfx->GetDeviceContext()->PSSetShaderResources(19, 2, ddgi);
			gfx->GetDeviceContext()->PSSetConstantBuffers(5, 1, &m_DDGIVolumeCB);
		}



		gfx->SetInputLayout(this->m_DeferredvertexShader.GetInputLayout());
		gfx->SetTopology(D3D11_PRIMITIVE_TOPOLOGY::D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		gfx->GetDeviceContext()->IASetVertexBuffers(0, 1, this->m_FullScreenVertex.GetAddressOf(), this->m_FullScreenVertex.StridePtr(), &offset);
		gfx->GetDeviceContext()->IASetIndexBuffer(m_FullScreenIndex.Get(), DXGI_FORMAT_R32_UINT, 0);

		gfx->GetDeviceContext()->DrawIndexed(6, 0, 0);

		ID3D11ShaderResourceView* nullSRVs[16] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,nullptr, nullptr, nullptr, nullptr };
		gfx->GetDeviceContext()->PSSetShaderResources(0, 16, nullSRVs);
		// Also unbind the RT shadow mask so the compute pass can write it next frame.
		gfx->GetDeviceContext()->PSSetShaderResources(18, 1, nullSRVs);
		gfx->GetDeviceContext()->PSSetShaderResources(19, 2, nullSRVs); // DDGI atlases (written next frame)
		ID3D11SamplerState* nullSampler[1] = { nullptr };
		gfx->GetDeviceContext()->PSSetSamplers(0, 1, nullSampler);
	}

	void LightingPass::UploadPunctualLights(Scene& scene, ID3D11DeviceContext* context)
	{
		std::vector<GPUPointLight> pointLights;
		std::vector<GPUSpotLight> spotLights;

		pointLights.reserve(MAX_POINT_LIGHTS);
		spotLights.reserve(MAX_SPOT_LIGHTS);

		for (auto ent : scene.GetEntities())
		{
			if (ent->HasComponent<PointLightComponent>())
			{
				if (pointLights.size() >= MAX_POINT_LIGHTS)
					continue;

				auto pl = ent->GetComponent<PointLightComponent>();
				auto transform = ent->GetComponent<TransformComponent>();

				if (!pl || !transform)
					continue;

				GPUPointLight gpuLight{};

				gpuLight.Radiance = pl->Radiance;
				gpuLight.Radius = pl->Radius;
				gpuLight.Position = transform->Position;
			
				// Or fallback:
				// gpuLight.Intensity = 1.0f;

				pointLights.push_back(gpuLight);
			}

			if (ent->HasComponent<SpotLightComponent>())
			{
				if (spotLights.size() >= MAX_SPOT_LIGHTS)
					continue;

				auto sl = ent->GetComponent<SpotLightComponent>();
				auto transform = ent->GetComponent<TransformComponent>();

				if (!sl || !transform)
					continue;

				GPUSpotLight gpuLight{};

				gpuLight.Radiance = sl->Radiance;
				gpuLight.Radius = sl->Radius;
				gpuLight.Position = transform->Position;

				// Direction should be normalized.
				gpuLight.Direction = sl->Direction;

				// If your component stores radians, convert to cosine for the shader.
				gpuLight.InnerCutoff = std::cos(sl->InnerCutoff);
				gpuLight.OuterCutoff = std::cos(sl->OuterCutoff);

				// If your component already stores cosines, use this instead:
				// gpuLight.InnerCutoff = sl->InnerCutoff;
				// gpuLight.OuterCutoff = sl->OuterCutoff;

				spotLights.push_back(gpuLight);
			}
		}

		m_PointLightCount = static_cast<uint32_t>(pointLights.size());
		m_SpotLightCount = static_cast<uint32_t>(spotLights.size());

		Utils::UpdateStructuredBuffer<GPUPointLight>(
			context,
			PointLightBuffer.Get(),
			pointLights.data(),
			static_cast<UINT>(pointLights.size()),
			MAX_POINT_LIGHTS
		);

		Utils::UpdateStructuredBuffer<GPUSpotLight>(
			context,
			SpotLightBuffer.Get(),
			spotLights.data(),
			static_cast<UINT>(spotLights.size()),
			MAX_SPOT_LIGHTS
		);

		m_LightsUploadedThisFrame = true;
	}

	void LightingPass::Draw(Graphics* gfx)
	{

	}

	void LightingPass::SetLightMatrixBuffers(ShadowPass& shadow)
	{
		std::vector<XMMATRIX> LightMatrcies = shadow.GetCascadeMatrix();

		m_lightparams.data.LightSpaceMatrices0 = LightMatrcies[0];
		m_lightparams.data.LightSpaceMatrices1 = LightMatrcies[1];
		m_lightparams.data.LightSpaceMatrices2 = LightMatrcies[2];
		m_lightparams.data.LightSpaceMatrices3 = LightMatrcies[3];
		m_lightparams.data.cascadePlaneDistances.x = shadow.GetCascadesLevels()[1];
		m_lightparams.data.cascadePlaneDistances.y = shadow.GetCascadesLevels()[2];
		m_lightparams.data.cascadePlaneDistances.z = shadow.GetCascadesLevels()[3];
		m_lightparams.data.cascadePlaneDistances.w = shadow.GetCascadesLevels()[4];
		m_lightparams.data.LSMDirectionalShadow = (shadow.GetDirShadowMatrix());
		m_lightparams.data.farplane = shadow.GetCascadesLevels()[5];
		m_lightparams.data.LightDirection = shadow.GetLightDir();
		m_lightparams.data.LightColor = LightColor;
		m_lightparams.ApplyChanges();
	}

	void LightingPass::ImGuiPass()
	{
		ImGui::Begin("Lighting");
		ImGui::DragFloat3("Light Color", &LightColor.x, 0.1f);
		ImGui::Checkbox("Use GI", &useGI);
		ImGui::Checkbox("Show GI Only", &ShowGIOnly);
		ImGui::SliderFloat("GI Normal Bias", &m_GINormalBias, 0.0f, 1.0f);
		ImGui::DragFloat("GI Intensity", &m_GIIntensity, 0.05f, 0.0f, 50.0f);
		ImGui::End();
	}

	std::vector<ID3D11ShaderResourceView*> LightingPass::GetSRVRenderTarget()
	{
		return {FinalSRV.Get()};
	}

}