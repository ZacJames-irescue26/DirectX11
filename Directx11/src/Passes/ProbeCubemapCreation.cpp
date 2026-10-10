#include "pch.h"
#include "ProbeCubemapCreation.h"
#include "..\Camera.h"
#include "InputElements.h"
#include "illumination\Surfel.h"
#include "Acceleration\Octree\Octree.h"
#include "illumination\SurfelGenerator.h"
#include "src/Graphics/Color.h"
#include <algorithm>
namespace Engine
{
	namespace
	{
		// Immutable (DEFAULT usage) structured buffer + SRV, optionally with a UAV.
		template<typename T>
		bool CreateStructuredBufferWithData(
			ID3D11Device* device,
			const std::vector<T>& data,
			Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer,
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,
			Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>* uav = nullptr)
		{
			buffer.Reset();
			srv.Reset();
			if (uav) uav->Reset();
			if (!device || data.empty())
				return false;

			D3D11_BUFFER_DESC desc = {};
			desc.ByteWidth = static_cast<UINT>(sizeof(T) * data.size());
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			desc.StructureByteStride = sizeof(T);

			D3D11_SUBRESOURCE_DATA init = {};
			init.pSysMem = data.data();

			if (FAILED(device->CreateBuffer(&desc, &init, buffer.GetAddressOf())))
				return false;

			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
			srvDesc.Format = DXGI_FORMAT_UNKNOWN;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			srvDesc.Buffer.FirstElement = 0;
			srvDesc.Buffer.NumElements = static_cast<UINT>(data.size());
			if (FAILED(device->CreateShaderResourceView(buffer.Get(), &srvDesc, srv.GetAddressOf())))
				return false;

			if (uav)
			{
				D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
				uavDesc.Format = DXGI_FORMAT_UNKNOWN;
				uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
				uavDesc.Buffer.FirstElement = 0;
				uavDesc.Buffer.NumElements = static_cast<UINT>(data.size());
				if (FAILED(device->CreateUnorderedAccessView(buffer.Get(), &uavDesc, uav->GetAddressOf())))
					return false;
			}
			return true;
		}
	}

	bool ProbeCubemapCreationPass::Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext, uint32_t faceSize, const std::vector<Probe>& probes)
	{
		if (!device || faceSize <= 0)
			return false;

		FaceSize = faceSize;
		probeCount = probes.size();
		m_Device = device;
		m_Context = deviceContext;


		D3D11_SAMPLER_DESC sampDesc = {};
		sampDesc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
		sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
		sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
		sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;

		// Reversed depth:
		sampDesc.ComparisonFunc = D3D11_COMPARISON_GREATER_EQUAL;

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





		auto CreateCubeRT = [&](DXGI_FORMAT format,
			Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture,
			Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv[6],
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& Computesrv) -> bool
			{
				D3D11_TEXTURE2D_DESC texDesc = {};
				texDesc.Width = faceSize;
				texDesc.Height = faceSize;
				texDesc.MipLevels = 1;
				texDesc.ArraySize = 6;
				texDesc.Format = format;
				texDesc.SampleDesc.Count = 1;
				texDesc.SampleDesc.Quality = 0;
				texDesc.Usage = D3D11_USAGE_DEFAULT;
				texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
				texDesc.CPUAccessFlags = 0;
				texDesc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

				HRESULT hr = device->CreateTexture2D(&texDesc, nullptr, texture.GetAddressOf());
				if (FAILED(hr))
					return false;

				for (int face = 0; face < 6; ++face)
				{
					D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
					rtvDesc.Format = format;
					rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
					rtvDesc.Texture2DArray.MipSlice = 0;
					rtvDesc.Texture2DArray.FirstArraySlice = face;
					rtvDesc.Texture2DArray.ArraySize = 1;

					hr = device->CreateRenderTargetView(
						texture.Get(),
						&rtvDesc,
						rtv[face].GetAddressOf()
					);

					if (FAILED(hr))
						return false;
				}

				D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
				srvDesc.Format = format;
				srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
				srvDesc.TextureCube.MostDetailedMip = 0;
				srvDesc.TextureCube.MipLevels = 1;

				hr = device->CreateShaderResourceView(
					texture.Get(),
					&srvDesc,
					srv.GetAddressOf()
				);
				D3D11_SHADER_RESOURCE_VIEW_DESC arraySrvDesc = {};
				arraySrvDesc.Format = format;
				arraySrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
				arraySrvDesc.Texture2DArray.MostDetailedMip = 0;
				arraySrvDesc.Texture2DArray.MipLevels = 1;
				arraySrvDesc.Texture2DArray.FirstArraySlice = 0;
				arraySrvDesc.Texture2DArray.ArraySize = 6;

				hr = device->CreateShaderResourceView(
					texture.Get(),
					&arraySrvDesc,
					Computesrv.GetAddressOf()
				);
				if (FAILED(hr))
					return false;

				return true;
			};

		// Normal cubemap
		if (!CreateCubeRT(
			DXGI_FORMAT_R16G16B16A16_FLOAT,
			NormalTexture,
			NormalRTV,
			NormalSRV,
			ComputeNormalSRV))
		{
			return false;
		}

		// Albedo cubemap
		if (!CreateCubeRT(
			DXGI_FORMAT_R8G8B8A8_UNORM,
			AlbedoTexture,
			AlbedoRTV,
			AlbedoSRV,
			ComputeAlbedoSRV))
		{
			return false;
		}

		// Depth cubemap
		{
			D3D11_TEXTURE2D_DESC depthDesc = {};
			depthDesc.Width = faceSize;
			depthDesc.Height = faceSize;
			depthDesc.MipLevels = 1;
			depthDesc.ArraySize = 6;
			depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;
			depthDesc.SampleDesc.Count = 1;
			depthDesc.SampleDesc.Quality = 0;
			depthDesc.Usage = D3D11_USAGE_DEFAULT;
			depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
			depthDesc.CPUAccessFlags = 0;
			depthDesc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

			HRESULT hr = device->CreateTexture2D(
				&depthDesc,
				nullptr,
				DepthTexture.GetAddressOf()
			);

			if (FAILED(hr))
				return false;

			for (int face = 0; face < 6; ++face)
			{
				D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
				dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
				dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
				dsvDesc.Texture2DArray.MipSlice = 0;
				dsvDesc.Texture2DArray.FirstArraySlice = face;
				dsvDesc.Texture2DArray.ArraySize = 1;

				hr = device->CreateDepthStencilView(
					DepthTexture.Get(),
					&dsvDesc,
					DepthDSV[face].GetAddressOf()
				);

				if (FAILED(hr))
					return false;
			}

			D3D11_SHADER_RESOURCE_VIEW_DESC depthSrvDesc = {};
			depthSrvDesc.Format = DXGI_FORMAT_R32_FLOAT;
			depthSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
			depthSrvDesc.TextureCube.MostDetailedMip = 0;
			depthSrvDesc.TextureCube.MipLevels = 1;

			hr = device->CreateShaderResourceView(
				DepthTexture.Get(),
				&depthSrvDesc,
				DepthSRV.GetAddressOf()
			);
			
			D3D11_SHADER_RESOURCE_VIEW_DESC arraySrvDesc = {};
			arraySrvDesc.Format = DXGI_FORMAT_R32_FLOAT;
			arraySrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
			arraySrvDesc.Texture2DArray.MostDetailedMip = 0;
			arraySrvDesc.Texture2DArray.MipLevels = 1;
			arraySrvDesc.Texture2DArray.FirstArraySlice = 0;
			arraySrvDesc.Texture2DArray.ArraySize = 6;

			hr = device->CreateShaderResourceView(
				DepthTexture.Get(),
				&arraySrvDesc,
				ComputeDepthSRV.GetAddressOf()
			);

			COM_ERROR_IF_FAILED(hr, "Hr failed");
		}
		D3D11_DEPTH_STENCIL_DESC depthstencildesc = {};
		
		depthstencildesc.DepthEnable = true;
		depthstencildesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		depthstencildesc.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;

		auto hr = device->CreateDepthStencilState(&depthstencildesc, DSS.GetAddressOf());
		if (FAILED(hr))
		{
			ErrorLogger::Log(hr, "Failed to create depth stencil state.");
			return false;
		}

		if (!m_ProbeGBuffer.Initialize(device, Project::GetEditorShaderPath("ProbeGBuffer_v.cso").wstring().c_str(), InputElements::layout, ARRAYSIZE(InputElements::layout)))
		{

			return false;
		}
		if (!m_ProbeGBufferpixelShader.Initialize(device, Project::GetEditorShaderPath("ProbeGBuffer_p.cso").wstring().c_str()))
		{
			return false;
		}
		/*if (!m_ProbeCS.Initialize(device, Project::GetEditorShaderPath("CreateSurfelForProbe_c.cso").wstring().c_str()))
		{
			return false;
		}*/
		if (!m_SurfelLightingCS.Initialize(device, Project::GetEditorShaderPath("LightingSurfels_c.cso").wstring().c_str()))
		{
			return false;
		}
		if (!m_AccumilateProbesCS.Initialize(device, Project::GetEditorShaderPath("AccumilateProbe_c.cso").wstring().c_str()))
		{
			return false;
		}
		if (!m_SurfelDirectCS.Initialize(device, Project::GetEditorShaderPath("SurfelDirectLighting_c.cso").wstring().c_str()))
		{
			return false;
		}
		if (!m_GatherProbesCS.Initialize(device, Project::GetEditorShaderPath("GatherProbeBricks_c.cso").wstring().c_str()))
		{
			return false;
		}
		m_ConstantBufferSurfelCreation.Initialize(device, deviceContext);


		D3D11_BUFFER_DESC desc = {};
		desc.ByteWidth = sizeof(Probe) * probes.size();
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
		desc.CPUAccessFlags = 0;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(Probe);

		COM_ERROR_IF_FAILED(device->CreateBuffer(&desc, nullptr, ProbeBuffer.GetAddressOf()), "Failed to create buffer");

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
		uavDesc.Format = DXGI_FORMAT_UNKNOWN;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.FirstElement = 0;
		uavDesc.Buffer.NumElements = probes.size();

		COM_ERROR_IF_FAILED(device->CreateUnorderedAccessView(ProbeBuffer.Get(), &uavDesc, ProbeUAV.GetAddressOf()), "Failed to create UAV");

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = probes.size();

		COM_ERROR_IF_FAILED(device->CreateShaderResourceView(
			ProbeBuffer.Get(),
			&srvDesc,
			ProbeSRV.GetAddressOf()
		), "Failed to create SRV");

		std::vector<Probe> gpuProbes;
		gpuProbes.resize(probes.size());

		for (size_t i = 0; i < probes.size(); ++i)
		{
			gpuProbes[i] = {};
			gpuProbes[i].Position = probes[i].Position;
			gpuProbes[i].CaptureRadius = probes[i].CaptureRadius;
		}

		deviceContext->UpdateSubresource(
			ProbeBuffer.Get(),
			0,
			nullptr,
			gpuProbes.data(),
			0,
			0
		);

		uint32_t accumElementCount = static_cast<uint32_t>(probes.size()) * 6;

		desc = {};
		desc.ByteWidth = sizeof(uint32_t) * 4 * accumElementCount;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
		desc.CPUAccessFlags = 0;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(uint32_t) * 4;

		COM_ERROR_IF_FAILED(
			device->CreateBuffer(
				&desc,
				nullptr,
				ProbeAccumBuffer.GetAddressOf()
			),
			"Failed to create ProbeAccum buffer"
		);

		uavDesc = {};
		uavDesc.Format = DXGI_FORMAT_UNKNOWN;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.FirstElement = 0;
		uavDesc.Buffer.NumElements = accumElementCount;

		COM_ERROR_IF_FAILED(
			device->CreateUnorderedAccessView(
				ProbeAccumBuffer.Get(),
				&uavDesc,
				ProbeAccumUAV.GetAddressOf()
			),
			"Failed to create ProbeAccum UAV"
		);

		srvDesc = {};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = accumElementCount;

		COM_ERROR_IF_FAILED(
			device->CreateShaderResourceView(
				ProbeAccumBuffer.Get(),
				&srvDesc,
				ProbeAccumSRV.GetAddressOf()
			),
			"Failed to create ProbeAccum SRV"
		);

		std::vector<XMFLOAT4> probePositions;
		probePositions.reserve(probes.size());

		for (const Probe& p : probes)
		{
			probePositions.push_back({
				p.Position.x,
				p.Position.y,
				p.Position.z,
				p.CaptureRadius
				});
		}

		desc = {};
		desc.ByteWidth = sizeof(XMFLOAT4) * probePositions.size();
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.CPUAccessFlags = 0;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(XMFLOAT4);

		D3D11_SUBRESOURCE_DATA data = {};
		data.pSysMem = probePositions.data();

		device->CreateBuffer(&desc, &data, ProbePositionBuffer.GetAddressOf());

		srvDesc = {};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = static_cast<UINT>(probePositions.size());

		device->CreateShaderResourceView(
			ProbePositionBuffer.Get(),
			&srvDesc,
			ProbePositionSRV.GetAddressOf()
		);


		if (!CreateStagingTexture(device, AlbedoTexture.Get(), AlbedoStaging))
			return false;

		if (!CreateStagingTexture(device, NormalTexture.Get(), NormalStaging))
			return false;

		if (!CreateStagingTexture(device, DepthTexture.Get(), DepthStaging))
			return false;

		COM_ERROR_IF_FAILED(m_ConstantBufferSurfelLighting.Initialize(device, deviceContext), "Failed to make constant buffer");
		COM_ERROR_IF_FAILED(m_ConstantBufferProbeAccum.Initialize(device, deviceContext), "Failed to make constant buffer");
		COM_ERROR_IF_FAILED(m_ConstantBufferGather.Initialize(device, deviceContext), "Failed to make constant buffer");
		COM_ERROR_IF_FAILED(m_ConstantBufferLocalLights.Initialize(device, deviceContext), "Failed to make constant buffer");

		// Probe capture renders both faces so a probe inside a wall sees the wall's
		// back faces (and is detected) instead of seeing straight through it.
		{
			D3D11_RASTERIZER_DESC rd = {};
			rd.FillMode = D3D11_FILL_SOLID;
			rd.CullMode = D3D11_CULL_NONE;
			rd.DepthClipEnable = TRUE;
			COM_ERROR_IF_FAILED(device->CreateRasterizerState(&rd, m_NoCullRasterizer.GetAddressOf()), "Failed to create probe rasterizer");
		}



		return true;
	}

	void ProbeCubemapCreationPass::BeginFace(
		ID3D11DeviceContext* context,
		int face)
	{
		ID3D11RenderTargetView* rtvs[] =
		{
			AlbedoRTV[face].Get(),
			NormalRTV[face].Get(),
		};

		context->OMSetRenderTargets(
			2,
			rtvs,
			DepthDSV[face].Get()
		);

		D3D11_VIEWPORT viewport = {};
		viewport.TopLeftX = 0.0f;
		viewport.TopLeftY = 0.0f;
		viewport.Width = static_cast<float>(FaceSize);
		viewport.Height = static_cast<float>(FaceSize);
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;

		context->RSSetViewports(1, &viewport);

		const float clearAlbedo[4] = { 0, 0, 0, 0 };
		const float clearNormal[4] = { 0, 0, 0, 0 };
		context->OMSetDepthStencilState(DSS.Get(), 0);
		context->ClearRenderTargetView(AlbedoRTV[face].Get(), clearAlbedo);
		context->ClearRenderTargetView(NormalRTV[face].Get(), clearNormal);
		context->ClearDepthStencilView(
			DepthDSV[face].Get(),
			D3D11_CLEAR_DEPTH,
			0.0f,
			0
		);
	}
	bool ProbeCubemapCreationPass::Initialize(ID3D11Device* device)
	{
		return false;
	}

	Camera  ProbeCubemapCreationPass::MakeCubemapFaceCamera(
		const XMFLOAT3& probePosition,
		int face,
		float nearPlane,
		float farPlane)
	{
		

		static const XMFLOAT3 Forward[6] =
		{
			XMFLOAT3(1,  0,  0), // +X
			XMFLOAT3(-1,  0,  0), // -X
			XMFLOAT3(0,  1,  0), // +Y
			XMFLOAT3(0, -1,  0), // -Y
			XMFLOAT3(0,  0,  1), // +Z
			XMFLOAT3(0,  0, -1)  // -Z
		};

		static const XMFLOAT3 Up[6] =
		{
			XMFLOAT3(0, -1,  0), // +X
			XMFLOAT3(0, -1,  0), // -X
			XMFLOAT3(0,  0,  1), // +Y
			XMFLOAT3(0,  0, -1), // -Y
			XMFLOAT3(0, -1,  0), // +Z
			XMFLOAT3(0, -1,  0)  // -Z
		};

		XMVECTOR eye = XMLoadFloat3(&probePosition);

		XMVECTOR forward = XMLoadFloat3(&Forward[face]);
		XMVECTOR up = XMLoadFloat3(&Up[face]);

		XMVECTOR target = XMVectorAdd(eye, forward);

		XMMATRIX view = XMMatrixLookAtLH(
			eye,
			target,
			up
		);

		Camera cam;
		cam.SetPosition(probePosition.x,probePosition.y, probePosition.z);
		cam.SetViewMartix(view);
		// SetProjectionValues takes DEGREES and (near, far) - it swaps near/far itself
		// to build the reversed-Z projection. Was (XM_PIDIV2, 1, far, near): that is a
		// 1.57 degree FOV (each face only saw a pinhole) and, with near/far swapped twice,
		// normal Z - so the GREATER_EQUAL depth test kept the FARTHEST surface.
		cam.SetProjectionValues(90.0f, 1.0f, nearPlane, farPlane);
		return cam;
	}
	
	bool ProbeCubemapCreationPass::CreateStagingTexture(
		ID3D11Device* device,
		ID3D11Texture2D* source,
		Microsoft::WRL::ComPtr<ID3D11Texture2D>& staging)
	{
		if (!device || !source)
			return false;

		D3D11_TEXTURE2D_DESC desc = {};
		source->GetDesc(&desc);

		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.MiscFlags = 0;

		HRESULT hr = device->CreateTexture2D(
			&desc,
			nullptr,
			staging.GetAddressOf()
		);

		return SUCCEEDED(hr);
	}
	
	
	XMFLOAT3 ReconstructWorldPositionFromDepth(
		int x,
		int y,
		float depth,
		int faceSize,
		const XMMATRIX& invViewProj)
	{
		

		float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(faceSize);
		float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(faceSize);

		float ndcX = u * 2.0f - 1.0f;
		float ndcY = 1.0f - v * 2.0f;

		XMVECTOR clipPos = XMVectorSet(ndcX, ndcY, depth, 1.0f);

		XMVECTOR worldH = XMVector4Transform(clipPos, invViewProj);

		float w = XMVectorGetW(worldH);
		if (fabsf(w) < 1e-6f)
			return XMFLOAT3(0, 0, 0);

		worldH = XMVectorScale(worldH, 1.0f / w);

		XMFLOAT3 result;
		XMStoreFloat3(&result, worldH);
		return result;
	}

	XMFLOAT3 DecodeNormal(float r, float g, float b)
	{
		

		XMVECTOR n = XMVectorSet(
			r * 2.0f - 1.0f,
			g * 2.0f - 1.0f,
			b * 2.0f - 1.0f,
			0.0f);

		n = XMVector3Normalize(n);

		XMFLOAT3 result;
		XMStoreFloat3(&result, n);
		return result;
	}
	
	float SRGBToLinear(float c)
	{
		if (c <= 0.04045f)
			return c / 12.92f;

		return powf((c + 0.055f) / 1.055f, 2.4f);
	}
	
	XMFLOAT3 DecodeAlbedoRGBA8(
		uint8_t r,
		uint8_t g,
		uint8_t b,
		bool sourceIsSRGB)
	{
		float rf = r / 255.0f;
		float gf = g / 255.0f;
		float bf = b / 255.0f;

		if (sourceIsSRGB)
		{
			rf = SRGBToLinear(rf);
			gf = SRGBToLinear(gf);
			bf = SRGBToLinear(bf);
		}

		return XMFLOAT3(rf, gf, bf);
	}

	float EstimateSurfelArea(
		const XMFLOAT3& probePosition,
		const XMFLOAT3& worldPosition,
		const XMFLOAT3& normal,
		int faceSize,
		int pixelStep)
	{
		

		XMVECTOR probe = XMLoadFloat3(&probePosition);
		XMVECTOR pos = XMLoadFloat3(&worldPosition);
		XMVECTOR n = XMVector3Normalize(XMLoadFloat3(&normal));

		XMVECTOR toProbe = XMVectorSubtract(probe, pos);

		float dist = XMVectorGetX(XMVector3Length(toProbe));
		if (dist <= 1e-4f)
			return 0.0f;

		XMVECTOR dirToProbe = XMVectorScale(toProbe, 1.0f / dist);

		float cosTheta = fabsf(XMVectorGetX(XMVector3Dot(n, dirToProbe)));
		cosTheta = std::max(cosTheta, 0.2f);

		float pixelSolidAngle =
			4.0f * XM_PI *
			static_cast<float>(pixelStep * pixelStep) /
			static_cast<float>(6 * faceSize * faceSize);

		float area = dist * dist * pixelSolidAngle / cosTheta;

		return std::clamp(area, 0.0001f, 0.125f); // cap = merge disc area (was 0.05, which lost energy)
	}
	void ProbeCubemapCreationPass::Draw(Graphics* gfx)
	{
		
	}
	void ProbeCubemapCreationPass::GenerateAndMergeSurfelsFromCubemapCPU(
		ID3D11DeviceContext* context,
		const Probe& probe,
		uint32_t probeIndex,
		const XMMATRIX invViewProjCPU[6],
		Engine::SurfelBuilder& builder,
		int pixelStep,
		bool reversedZ,
		bool albedoIsSRGB)
	{


		if (!context || pixelStep <= 0)
			return;

		uint32_t frontHits = 0;
		uint32_t backHits = 0;

		// The render targets must already be unbound before this.
		context->CopyResource(AlbedoStaging.Get(), AlbedoTexture.Get());
		context->CopyResource(NormalStaging.Get(), NormalTexture.Get());
		context->CopyResource(DepthStaging.Get(), DepthTexture.Get());

		for (int face = 0; face < 6; ++face)
		{
			UINT subresource = D3D11CalcSubresource(
				0,      // mip
				face,   // array slice
				1       // mip levels
			);

			D3D11_MAPPED_SUBRESOURCE mappedAlbedo = {};
			D3D11_MAPPED_SUBRESOURCE mappedNormal = {};
			D3D11_MAPPED_SUBRESOURCE mappedDepth = {};

			HRESULT hrA = context->Map(
				AlbedoStaging.Get(),
				subresource,
				D3D11_MAP_READ,
				0,
				&mappedAlbedo
			);

			HRESULT hrN = context->Map(
				NormalStaging.Get(),
				subresource,
				D3D11_MAP_READ,
				0,
				&mappedNormal
			);

			HRESULT hrD = context->Map(
				DepthStaging.Get(),
				subresource,
				D3D11_MAP_READ,
				0,
				&mappedDepth
			);

			if (FAILED(hrA) || FAILED(hrN) || FAILED(hrD))
			{
				if (SUCCEEDED(hrA))
					context->Unmap(AlbedoStaging.Get(), subresource);

				if (SUCCEEDED(hrN))
					context->Unmap(NormalStaging.Get(), subresource);

				if (SUCCEEDED(hrD))
					context->Unmap(DepthStaging.Get(), subresource);

				continue;
			}

			for (int y = 0; y < static_cast<int>(FaceSize); y += pixelStep)
			{
				const uint8_t* albedoRow =
					reinterpret_cast<const uint8_t*>(mappedAlbedo.pData) +
					y * mappedAlbedo.RowPitch;

				const uint8_t* normalRow =
					reinterpret_cast<const uint8_t*>(mappedNormal.pData) +
					y * mappedNormal.RowPitch;

				const uint8_t* depthRow =
					reinterpret_cast<const uint8_t*>(mappedDepth.pData) +
					y * mappedDepth.RowPitch;

				for (int x = 0; x < static_cast<int>(FaceSize); x += pixelStep)
				{
					const RGBA8* albedoPixel =
						reinterpret_cast<const RGBA8*>(albedoRow) + x;

					const RGBA16F* normalPixel =
						reinterpret_cast<const RGBA16F*>(normalRow) + x;

					const float* depthPixel =
						reinterpret_cast<const float*>(depthRow) + x;

					float depth = *depthPixel;

					bool invalidDepth = reversedZ
						? depth <= 0.00001f
						: depth >= 0.99999f;

					if (invalidDepth)
						continue;

					float normalAlpha =
						DirectX::PackedVector::XMConvertHalfToFloat(normalPixel->a);

					// Your normal RT should clear alpha to 0 and write alpha = 1 for geometry.
					if (normalAlpha < 0.5f)
						continue;

					float nr = DirectX::PackedVector::XMConvertHalfToFloat(normalPixel->r);
					float ng = DirectX::PackedVector::XMConvertHalfToFloat(normalPixel->g);
					float nb = DirectX::PackedVector::XMConvertHalfToFloat(normalPixel->b);

					XMFLOAT3 normal = DecodeNormal(nr, ng, nb);

					XMFLOAT3 albedo = DecodeAlbedoRGBA8(
						albedoPixel->r,
						albedoPixel->g,
						albedoPixel->b,
						albedoIsSRGB
					);

					XMFLOAT3 position =
						ReconstructWorldPositionFromDepth(
							x,
							y,
							depth,
							static_cast<int>(FaceSize),
							invViewProjCPU[face]
						);

					float area =
						EstimateSurfelArea(
							probe.Position,
							position,
							normal,
							static_cast<int>(FaceSize),
							pixelStep
						);

					if (area <= 0.0f)
						continue;

					// Back face (surface faces away from the probe): the probe is behind
					// or inside this geometry. Don't make a surfel from it, just count it.
					{
						XMVECTOR toProbe = XMVectorSubtract(XMLoadFloat3(&probe.Position), XMLoadFloat3(&position));
						if (XMVectorGetX(XMVector3Dot(XMLoadFloat3(&normal), toProbe)) < 0.0f)
						{
							++backHits;
							continue;
						}
						++frontHits;
					}

					Surfel candidate = {};
					candidate.position = position;
					candidate.normal = normal;
					candidate.albedo = XMFLOAT4(albedo.x, albedo.y, albedo.z, 1.0f);
					candidate.radius = area;

					// This is where the octree/builder does the sharing/merging.
					uint32_t surfelIndex = builder.AddOrMerge(candidate);

					// Remember that this probe can see this surfel (used to build its brick list).
					if (probeIndex < m_ProbeVisibleSurfels.size())
						m_ProbeVisibleSurfels[probeIndex].push_back(surfelIndex);
				}
			}

			context->Unmap(AlbedoStaging.Get(), subresource);
			context->Unmap(NormalStaging.Get(), subresource);
			context->Unmap(DepthStaging.Get(), subresource);
		}

		// Valid = sees some geometry, and almost none of it from behind.
		const uint32_t total = frontHits + backHits;
		const bool valid = total > 0 &&
			static_cast<float>(backHits) / static_cast<float>(total) <= MaxBackfaceFraction;
		if (probeIndex < m_ProbeValid.size())
			m_ProbeValid[probeIndex] = valid ? 1 : 0;
	}


	bool ProbeCubemapCreationPass::UploadMergedSurfelsToGPU(
		ID3D11Device* device,
		const std::vector<Surfel>& mergedSurfels)
	{
		if (!device)
			return false;

		GlobalSurfelBuffer.Reset();
		GlobalSurfelSRV.Reset();
		GlobalSurfelCount = 0;

		if (mergedSurfels.empty())
			return false;

		std::vector<GPUSurfel> gpuSurfels;
		gpuSurfels.reserve(mergedSurfels.size());

		for (const Surfel& s : mergedSurfels)
		{
			GPUSurfel gpu = {};

			gpu.Position = s.position;
			gpu.Area = s.radius;

			gpu.Normal = s.normal;
			gpu.Padding0 = 0.0f;

			gpu.Albedo = XMFLOAT3(s.albedo.x, s.albedo.y, s.albedo.z);
			gpu.Padding1 = 0.0f;

			gpuSurfels.push_back(gpu);
		}

		GlobalSurfelCount =
			static_cast<uint32_t>(gpuSurfels.size());

		D3D11_BUFFER_DESC bufferDesc = {};
		bufferDesc.ByteWidth =
			static_cast<UINT>(sizeof(GPUSurfel) * gpuSurfels.size());

		bufferDesc.Usage = D3D11_USAGE_DEFAULT;
		bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bufferDesc.CPUAccessFlags = 0;
		bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bufferDesc.StructureByteStride = sizeof(GPUSurfel);

		D3D11_SUBRESOURCE_DATA initData = {};
		initData.pSysMem = gpuSurfels.data();

		HRESULT hr = device->CreateBuffer(
			&bufferDesc,
			&initData,
			GlobalSurfelBuffer.GetAddressOf()
		);

		if (FAILED(hr))
		{
			GlobalSurfelCount = 0;
			return false;
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = GlobalSurfelCount;

		hr = device->CreateShaderResourceView(
			GlobalSurfelBuffer.Get(),
			&srvDesc,
			GlobalSurfelSRV.GetAddressOf()
		);

		if (FAILED(hr))
		{
			GlobalSurfelBuffer.Reset();
			GlobalSurfelCount = 0;
			return false;
		}

		return true;
	}



	void ProbeCubemapCreationPass::Draw(Graphics* gfx, const std::vector<Probe>& probes, Scene& scene)
	{
		ID3D11DeviceContext* context = gfx->GetDeviceContext();

		
		// Spatial-hash builder: no fixed bounds (the old octree had hardcoded bounds
		// and silently dropped every surfel outside them, so they never merged).
		Engine::SurfelBuilder builder;

		if (!probes.empty())
		{
			XMFLOAT3 pmin = probes[0].Position, pmax = probes[0].Position;
			for (const Probe& p : probes)
			{
				pmin = { std::min(pmin.x, p.Position.x), std::min(pmin.y, p.Position.y), std::min(pmin.z, p.Position.z) };
				pmax = { std::max(pmax.x, p.Position.x), std::max(pmax.y, p.Position.y), std::max(pmax.z, p.Position.z) };
			}
			ErrorLogger::Log("Probe grid: " + std::to_string(probes.size()) + " probes, bounds (" +
				std::to_string(pmin.x) + ", " + std::to_string(pmin.y) + ", " + std::to_string(pmin.z) + ") -> (" +
				std::to_string(pmax.x) + ", " + std::to_string(pmax.y) + ", " + std::to_string(pmax.z) + ")");
		}

		const int pixelStep = 4;
		const bool reversedZ = true;
		const bool albedoIsSRGB = false;

		m_ProbeVisibleSurfels.assign(probes.size(), {});
		m_ProbeValid.assign(probes.size(), 0);

		for (uint32_t probeIndex = 0; probeIndex < probes.size(); ++probeIndex)
		{
			const Probe& probe = probes[probeIndex];

			XMMATRIX invViewProjCPU[6];

			gfx->SetInputLayout(m_ProbeGBuffer.GetInputLayout());
			gfx->SetTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->RSSetState(m_NoCullRasterizer.Get());
			gfx->SetBlendState();
			gfx->SetSamplers();

			context->VSSetShader(m_ProbeGBuffer.GetShader(), nullptr, 0);
			context->PSSetShader(m_ProbeGBufferpixelShader.GetShader(), nullptr, 0);

			for (int face = 0; face < 6; ++face)
			{
				BeginFace(context, face);

				Camera faceCamera = MakeCubemapFaceCamera(
					probe.Position,
					face,
					0.1f,
					probe.CaptureRadius
				);

				XMMATRIX viewProj =
					faceCamera.GetViewMatrix() *
					faceCamera.GetProjectionMatrix();

				invViewProjCPU[face] =
					XMMatrixInverse(nullptr, viewProj);

				scene.DrawStaticScene(viewProj);
			}

			context->OMSetRenderTargets(0, nullptr, nullptr);

			GenerateAndMergeSurfelsFromCubemapCPU(
				context,
				probe,
				probeIndex,
				invViewProjCPU,
				builder,
				pixelStep,
				reversedZ,
				albedoIsSRGB
			);
		}

		const std::vector<Surfel>& mergedSurfels = builder.GetSurfels();

		ErrorLogger::Log("Merged surfel count: " + std::to_string(mergedSurfels.size()));

		BuildBricksAndUpload(gfx->GetDevice(), mergedSurfels, probes);

		// Write probe validity into Probe.Pad0 (gather pass preserves it).
		{
			std::vector<Probe> gpuProbes(probes.size());
			uint32_t validCount = 0;
			for (size_t i = 0; i < probes.size(); ++i)
			{
				gpuProbes[i] = {};
				gpuProbes[i].Position = probes[i].Position;
				gpuProbes[i].CaptureRadius = probes[i].CaptureRadius;
				gpuProbes[i].Pad0 = m_ProbeValid[i] ? 1.0f : 0.0f;
				validCount += m_ProbeValid[i];
			}
			if (!gpuProbes.empty())
				context->UpdateSubresource(ProbeBuffer.Get(), 0, nullptr, gpuProbes.data(), 0, 0);
			ErrorLogger::Log("Valid probes: " + std::to_string(validCount) + " / " + std::to_string(probes.size()) +
				" (rest are inside geometry or see nothing)");
		}

		gfx->SetRasterizerState();
	}

	bool ProbeCubemapCreationPass::BuildBricksAndUpload(
		ID3D11Device* device,
		const std::vector<Surfel>& surfels,
		const std::vector<Probe>& probes)
	{
		BrickCount = 0;
		ProbeBrickListCount = 0;
		BrickBuffer.Reset(); BrickSRV.Reset();
		ProbeBrickRangeBuffer.Reset(); ProbeBrickRangeSRV.Reset();
		ProbeBrickListBuffer.Reset(); ProbeBrickListSRV.Reset();
		SurfelRadianceBuffer.Reset(); SurfelRadianceSRV.Reset(); SurfelRadianceUAV.Reset();

		if (!device || surfels.empty())
		{
			UploadMergedSurfelsToGPU(device, surfels);
			return false;
		}

		// ---- 1. Brick grid over the surfel bounds ----
		XMFLOAT3 bmin = surfels[0].position;
		XMFLOAT3 bmax = surfels[0].position;
		for (const Surfel& s : surfels)
		{
			bmin.x = std::min(bmin.x, s.position.x); bmax.x = std::max(bmax.x, s.position.x);
			bmin.y = std::min(bmin.y, s.position.y); bmax.y = std::max(bmax.y, s.position.y);
			bmin.z = std::min(bmin.z, s.position.z); bmax.z = std::max(bmax.z, s.position.z);
		}

		const float bs = std::max(BrickSize, 0.01f);
		const uint64_t nx = static_cast<uint64_t>(std::floor((bmax.x - bmin.x) / bs)) + 1;
		const uint64_t ny = static_cast<uint64_t>(std::floor((bmax.y - bmin.y) / bs)) + 1;
		const uint64_t nz = static_cast<uint64_t>(std::floor((bmax.z - bmin.z) / bs)) + 1;

		auto cellOf = [&](float v, float lo, uint64_t n) -> uint64_t
			{
				float c = std::floor((v - lo) / bs);
				if (c < 0.0f) c = 0.0f;
				return std::min<uint64_t>(static_cast<uint64_t>(c), n - 1);
			};
		auto keyOf = [&](const XMFLOAT3& p) -> uint64_t
			{
				return cellOf(p.x, bmin.x, nx) + nx * (cellOf(p.y, bmin.y, ny) + ny * cellOf(p.z, bmin.z, nz));
			};

		// ---- 2. Sort surfels by brick; only non-empty bricks are stored ----
		std::vector<std::pair<uint64_t, uint32_t>> order(surfels.size());
		for (uint32_t i = 0; i < surfels.size(); ++i)
			order[i] = { keyOf(surfels[i].position), i };
		std::sort(order.begin(), order.end());

		std::vector<Surfel> sorted;
		sorted.reserve(surfels.size());
		std::vector<uint32_t> surfelToBrick(surfels.size(), 0);
		std::vector<GPUSurfelBrick> bricks;
		std::vector<XMFLOAT3> brickMin, brickMax;

		uint64_t lastKey = UINT64_MAX;
		for (const auto& [key, oldIndex] : order)
		{
			const XMFLOAT3& p = surfels[oldIndex].position;
			if (key != lastKey)
			{
				bricks.push_back({ static_cast<uint32_t>(sorted.size()), 0 });
				brickMin.push_back(p);
				brickMax.push_back(p);
				lastKey = key;
			}
			const uint32_t b = static_cast<uint32_t>(bricks.size() - 1);
			bricks[b].SurfelCount++;
			brickMin[b] = { std::min(brickMin[b].x, p.x), std::min(brickMin[b].y, p.y), std::min(brickMin[b].z, p.z) };
			brickMax[b] = { std::max(brickMax[b].x, p.x), std::max(brickMax[b].y, p.y), std::max(brickMax[b].z, p.z) };
			surfelToBrick[oldIndex] = b;
			sorted.push_back(surfels[oldIndex]);
		}

		// ---- 3. Per-probe brick lists: bricks holding surfels the probe saw, within range ----
		std::vector<XMUINT2> ranges(probes.size(), XMUINT2(0, 0));
		std::vector<uint32_t> list;
		std::vector<uint32_t> stamp(bricks.size(), UINT32_MAX);
		const float r2 = ProbeInfluenceRadius * ProbeInfluenceRadius;
		uint32_t maxBricksPerProbe = 0;

		for (uint32_t p = 0; p < probes.size(); ++p)
		{
			ranges[p].x = static_cast<uint32_t>(list.size());
			const XMFLOAT3& pp = probes[p].Position;

			if (p < m_ProbeVisibleSurfels.size())
			{
				for (uint32_t oldIndex : m_ProbeVisibleSurfels[p])
				{
					if (oldIndex >= surfelToBrick.size())
						continue;
					const uint32_t b = surfelToBrick[oldIndex];
					if (stamp[b] == p)
						continue; // already listed for this probe
					stamp[b] = p;

					// Closest distance from probe to the brick's bounds.
					float dx = std::max({ brickMin[b].x - pp.x, 0.0f, pp.x - brickMax[b].x });
					float dy = std::max({ brickMin[b].y - pp.y, 0.0f, pp.y - brickMax[b].y });
					float dz = std::max({ brickMin[b].z - pp.z, 0.0f, pp.z - brickMax[b].z });
					if (dx * dx + dy * dy + dz * dz > r2)
						continue;

					list.push_back(b);
				}
			}
			ranges[p].y = static_cast<uint32_t>(list.size()) - ranges[p].x;
			maxBricksPerProbe = std::max(maxBricksPerProbe, ranges[p].y);
		}

		BrickCount = static_cast<uint32_t>(bricks.size());
		ProbeBrickListCount = static_cast<uint32_t>(list.size());
		if (list.empty())
			list.push_back(0); // D3D11 can't make a zero-sized buffer; ranges are all 0 so it's never read

		// ---- 4. Upload ----
		if (!UploadMergedSurfelsToGPU(device, sorted))
			return false;

		bool ok = true;
		ok &= CreateStructuredBufferWithData(device, bricks, BrickBuffer, BrickSRV);
		ok &= CreateStructuredBufferWithData(device, ranges, ProbeBrickRangeBuffer, ProbeBrickRangeSRV);
		ok &= CreateStructuredBufferWithData(device, list, ProbeBrickListBuffer, ProbeBrickListSRV);

		std::vector<XMFLOAT4> zeroRadiance(sorted.size(), XMFLOAT4(0, 0, 0, 0));
		ok &= CreateStructuredBufferWithData(device, zeroRadiance, SurfelRadianceBuffer, SurfelRadianceSRV, &SurfelRadianceUAV);

		ErrorLogger::Log(
			"Surfel bricks: " + std::to_string(BrickCount) +
			" bricks, " + std::to_string(ProbeBrickListCount) + " probe->brick links" +
			" (max " + std::to_string(maxBricksPerProbe) + " per probe), " +
			std::to_string(sorted.size()) + " surfels");

		if (!ok)
		{
			ErrorLogger::Log("Failed to create surfel brick buffers");
			GlobalSurfelCount = 0;
		}
		return ok;
	}


	void ProbeCubemapCreationPass::LightSurfels(
		Graphics* gfx,
		ID3D11ShaderResourceView* ShadowSRV,
		XMMATRIX Lightspacematrix,
		XMFLOAT3 LightDir,
		XMFLOAT3 LightColor,
		ID3D11ShaderResourceView* PointLightsSRV,
		uint32_t PointLightCount,
		ID3D11ShaderResourceView* SpotLightsSRV,
		uint32_t SpotLightCount)
	{
		// Nothing baked yet (press GenerateProbes).
		if (GlobalSurfelCount == 0 || !SurfelRadianceUAV || !BrickSRV)
			return;

		ID3D11DeviceContext* context = gfx->GetDeviceContext();

		ID3D11ShaderResourceView* nullSRVs[5] = {};

		// No buffer -> treat as no lights.
		if (!PointLightsSRV) PointLightCount = 0;
		if (!SpotLightsSRV) SpotLightCount = 0;
		m_LastPointLightCount = PointLightCount;
		m_LastSpotLightCount = SpotLightCount;
		ID3D11UnorderedAccessView* nullUAVs[1] = {};
		UINT nullCounts[1] = { UINT(-1) };

		// ---------------- Pass 1: light each surfel once ----------------
		m_ConstantBufferSurfelLighting.data.LightColor = LightColor;
		m_ConstantBufferSurfelLighting.data.LightDirection = LightDir;
		m_ConstantBufferSurfelLighting.data.LightIntensity = 1.0f; // Radiance from DirectionalLightComponent already includes intensity
		m_ConstantBufferSurfelLighting.data.ProbeCount = probeCount;
		m_ConstantBufferSurfelLighting.data.RadianceScale = 1.0f;  // unused now (no atomics)
		m_ConstantBufferSurfelLighting.data.SurfelCount = GlobalSurfelCount;
		m_ConstantBufferSurfelLighting.data.ProbeInfluenceRadius = ProbeInfluenceRadius;
		m_ConstantBufferSurfelLighting.data.LightSpaceMatrix = Lightspacematrix;
		m_ConstantBufferSurfelLighting.ApplyChanges();

		context->CSSetConstantBuffers(0, 1, m_ConstantBufferSurfelLighting.GetAddressOf());

		m_ConstantBufferLocalLights.data.PointLightCount = PointLightCount;
		m_ConstantBufferLocalLights.data.SpotLightCount = SpotLightCount;
		m_ConstantBufferLocalLights.data.LocalLightGIScale = LocalLightGIScale;
		m_ConstantBufferLocalLights.data.Padding = 0.0f;
		m_ConstantBufferLocalLights.ApplyChanges();
		context->CSSetConstantBuffers(1, 1, m_ConstantBufferLocalLights.GetAddressOf());

		ID3D11ShaderResourceView* lightSRVs[] =
		{
			GlobalSurfelSRV.Get(), // t0
			ShadowSRV,             // t1
			PointLightsSRV,        // t2
			SpotLightsSRV          // t3
		};
		context->CSSetShaderResources(0, 4, lightSRVs);
		context->CSSetSamplers(0, 1, shadowSampler.GetAddressOf());

		UINT initialCounts[] = { UINT(-1) };
		context->CSSetUnorderedAccessViews(0, 1, SurfelRadianceUAV.GetAddressOf(), initialCounts);

		context->CSSetShader(m_SurfelDirectCS.GetShader(), nullptr, 0);
		context->Dispatch((GlobalSurfelCount + 127) / 128, 1, 1);

		// Unbind radiance UAV before reading it as an SRV.
		context->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullCounts);
		context->CSSetShaderResources(0, 4, nullSRVs);

		// ---------------- Pass 2: each probe gathers from its bricks ----------------
		m_ConstantBufferGather.data.ProbeCount = probeCount;
		m_ConstantBufferGather.data.InfluenceRadius = ProbeInfluenceRadius;
		m_ConstantBufferGather.data.MaxSurfelArea = MaxSurfelArea;
		m_ConstantBufferGather.data.Padding = 0.0f;
		m_ConstantBufferGather.ApplyChanges();

		context->CSSetConstantBuffers(0, 1, m_ConstantBufferGather.GetAddressOf());

		ID3D11ShaderResourceView* gatherSRVs[] =
		{
			GlobalSurfelSRV.Get(),     // t0
			SurfelRadianceSRV.Get(),   // t1
			ProbeBrickRangeSRV.Get(),  // t2
			ProbeBrickListSRV.Get(),   // t3
			BrickSRV.Get()             // t4
		};
		context->CSSetShaderResources(0, 5, gatherSRVs);
		context->CSSetUnorderedAccessViews(0, 1, ProbeUAV.GetAddressOf(), initialCounts);

		context->CSSetShader(m_GatherProbesCS.GetShader(), nullptr, 0);
		if (probeCount > 0)
			context->Dispatch(probeCount, 1, 1); // one group per probe

		context->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullCounts);
		context->CSSetShaderResources(0, 5, nullSRVs);
		context->CSSetShader(nullptr, nullptr, 0);
	}

	void ProbeCubemapCreationPass::NormalizeAndAccumilate(Graphics* gfx)
	{
		// No longer needed: GatherProbeBricks_c writes the probes' ambient cubes directly
		// (no atomics / uint accumulation). Kept so existing call sites still compile.
	}
	void ProbeCubemapCreationPass::ImGuiPass()
	{
		ImGui::Begin("Surfel GI");
		ImGui::Text("Surfels: %u   Bricks: %u   Probe->brick links: %u", GlobalSurfelCount, BrickCount, ProbeBrickListCount);
		ImGui::Text("Lights reaching surfel pass: %u point, %u spot", m_LastPointLightCount, m_LastSpotLightCount);
		ImGui::DragFloat("Point/Spot GI scale", &LocalLightGIScale, 0.5f, 0.0f, 1000.0f);
		ImGui::DragFloat("Probe influence radius", &ProbeInfluenceRadius, 0.5f, 1.0f, 200.0f);
		ImGui::TextDisabled("(influence radius only affects brick lists after GenerateProbes)");
		if (ImGui::Button("Read back surfel/probe values"))
			DebugReadback(m_Device, m_Context);
		if (!m_DebugText.empty())
			ImGui::TextUnformatted(m_DebugText.c_str());
		ImGui::End();
	}

	void ProbeCubemapCreationPass::DebugReadback(ID3D11Device* device, ID3D11DeviceContext* context)
	{
		if (!device || !context || !SurfelRadianceBuffer || !ProbeBuffer)
		{
			m_DebugText = "Nothing to read - press GenerateProbes first.";
			return;
		}

		auto readBack = [&](ID3D11Buffer* src, std::vector<uint8_t>& out) -> bool
			{
				D3D11_BUFFER_DESC desc = {};
				src->GetDesc(&desc);
				desc.Usage = D3D11_USAGE_STAGING;
				desc.BindFlags = 0;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				desc.MiscFlags = 0;
				desc.StructureByteStride = 0;

				Microsoft::WRL::ComPtr<ID3D11Buffer> staging;
				if (FAILED(device->CreateBuffer(&desc, nullptr, staging.GetAddressOf())))
					return false;
				context->CopyResource(staging.Get(), src);

				D3D11_MAPPED_SUBRESOURCE mapped = {};
				if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
					return false;
				out.resize(desc.ByteWidth);
				memcpy(out.data(), mapped.pData, desc.ByteWidth);
				context->Unmap(staging.Get(), 0);
				return true;
			};

		std::vector<uint8_t> surfelBytes, probeBytes;
		if (!readBack(SurfelRadianceBuffer.Get(), surfelBytes) || !readBack(ProbeBuffer.Get(), probeBytes))
		{
			m_DebugText = "Readback failed.";
			return;
		}

		const XMFLOAT4* rad = reinterpret_cast<const XMFLOAT4*>(surfelBytes.data());
		const size_t surfelN = surfelBytes.size() / sizeof(XMFLOAT4);
		uint32_t litSurfels = 0;
		float maxSurfel = 0.0f;
		double sumSurfel = 0.0;
		for (size_t i = 0; i < surfelN; ++i)
		{
			float m = std::max({ rad[i].x, rad[i].y, rad[i].z });
			if (m > 0.0f) ++litSurfels;
			maxSurfel = std::max(maxSurfel, m);
			sumSurfel += m;
		}

		const Probe* probes = reinterpret_cast<const Probe*>(probeBytes.data());
		const size_t probeN = probeBytes.size() / sizeof(Probe);
		uint32_t litProbes = 0;
		float maxProbe = 0.0f;
		for (size_t i = 0; i < probeN; ++i)
		{
			const XMFLOAT3* c[6] = { &probes[i].AmbientCube0, &probes[i].AmbientCube1, &probes[i].AmbientCube2,
									 &probes[i].AmbientCube3, &probes[i].AmbientCube4, &probes[i].AmbientCube5 };
			float m = 0.0f;
			for (auto* v : c) m = std::max({ m, v->x, v->y, v->z });
			if (m > 0.0f) ++litProbes;
			maxProbe = std::max(maxProbe, m);
		}

		m_DebugText =
			"Lit surfels: " + std::to_string(litSurfels) + " / " + std::to_string(surfelN) +
			"\nMax surfel radiance: " + std::to_string(maxSurfel) +
			"   Avg: " + std::to_string(surfelN ? sumSurfel / surfelN : 0.0) +
			"\nLit probes: " + std::to_string(litProbes) + " / " + std::to_string(probeN) +
			"\nMax probe ambient value: " + std::to_string(maxProbe);
	}

	std::vector<ID3D11ShaderResourceView*> ProbeCubemapCreationPass::GetSRVRenderTarget()
	{
		return {nullptr};
	}

}