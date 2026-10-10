#pragma once
#include <string>
#include <fstream>

#include <iostream>
#include <sstream>

#include <filesystem>

#include <windows.h>
#include <commdlg.h>
#include "pch.h"
#include "src/Graphics/ConstantBufferTypes.h"
namespace Utils
{

	inline std::string OpenFile(const char* filter, HWND hwnd)
	{
		OPENFILENAMEA ofn;
		CHAR szFile[260] = { 0 };
		CHAR currentDir[256] = { 0 };
		ZeroMemory(&ofn, sizeof(OPENFILENAME));
		ofn.lStructSize = sizeof(OPENFILENAME);
		ofn.hwndOwner = hwnd;
		ofn.lpstrFile = szFile;
		ofn.nMaxFile = sizeof(szFile);
		if (GetCurrentDirectoryA(256, currentDir))
			ofn.lpstrInitialDir = currentDir;
		ofn.lpstrFilter = filter;
		ofn.nFilterIndex = 1;
		ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

		if (GetOpenFileNameA(&ofn) == TRUE)
			return ofn.lpstrFile;

		return std::string();

	}

	inline std::string SaveFile(const char* filter, HWND hwnd)
	{
		OPENFILENAMEA ofn;
		CHAR szFile[260] = { 0 };
		CHAR currentDir[256] = { 0 };
		ZeroMemory(&ofn, sizeof(OPENFILENAME));
		ofn.lStructSize = sizeof(OPENFILENAME);
		ofn.hwndOwner = hwnd;
		ofn.lpstrFile = szFile;
		ofn.nMaxFile = sizeof(szFile);
		if (GetCurrentDirectoryA(256, currentDir))
			ofn.lpstrInitialDir = currentDir;
		ofn.lpstrFilter = filter;
		ofn.nFilterIndex = 1;
		ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;

		// Sets the default extension by extracting it from the filter
		ofn.lpstrDefExt = strchr(filter, '\0') + 1;

		if (GetSaveFileNameA(&ofn) == TRUE)
			return ofn.lpstrFile;

		return std::string();
	}

	inline XMFLOAT3 QuaternionToEuler(const XMFLOAT4& q)
	{
		float x = q.x;
		float y = q.y;
		float z = q.z;
		float w = q.w;

		XMFLOAT3 euler;

		// Pitch / X rotation
		float sinp = 2.0f * (w * x + y * z);
		float cosp = 1.0f - 2.0f * (x * x + y * y);
		euler.x = std::atan2(sinp, cosp);

		// Yaw / Y rotation
		float siny = 2.0f * (w * y - z * x);
		if (std::abs(siny) >= 1.0f)
			euler.y = std::copysign(XM_PIDIV2, siny);
		else
			euler.y = std::asin(siny);

		// Roll / Z rotation
		float sinr = 2.0f * (w * z + x * y);
		float cosr = 1.0f - 2.0f * (y * y + z * z);
		euler.z = std::atan2(sinr, cosr);

		return euler;
	}
	inline bool TryParseUUID(const std::string& text, uint64_t& outUUID)
	{
		try
		{
			size_t parsedChars = 0;
			unsigned long long value = std::stoull(text, &parsedChars, 10);

			if (parsedChars != text.size())
				return false;

			outUUID = static_cast<uint64_t>(value);
			return true;
		}
		catch (...)
		{
			return false;
		}
	}
	template<typename T>
	inline bool CreateStructuredBuffer(
		ID3D11Device* device,
		UINT maxElements,
		Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer,
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv
	)
	{
		if (!device || maxElements == 0)
			return false;

		buffer.Reset();
		srv.Reset();

		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.ByteWidth = sizeof(T) * maxElements;
		bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
		bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bufferDesc.StructureByteStride = sizeof(T);

		HRESULT hr = device->CreateBuffer(
			&bufferDesc,
			nullptr,
			buffer.GetAddressOf()
		);

		if (FAILED(hr))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = maxElements;

		hr = device->CreateShaderResourceView(
			buffer.Get(),
			&srvDesc,
			srv.GetAddressOf()
		);

		return SUCCEEDED(hr);
	}
	template<typename T>
	void UpdateStructuredBuffer(
		ID3D11DeviceContext* context,
		ID3D11Buffer* buffer,
		const T* data,
		UINT count,
		UINT maxElements
	)
	{
		if (!context || !buffer)
			return;

		count = std::min(count, maxElements);

		D3D11_MAPPED_SUBRESOURCE mapped{};
		HRESULT hr = context->Map(
			buffer,
			0,
			D3D11_MAP_WRITE_DISCARD,
			0,
			&mapped
		);

		if (FAILED(hr))
			return;

		memset(mapped.pData, 0, sizeof(T) * maxElements);
		memcpy(mapped.pData, data, sizeof(T) * count);

		context->Unmap(buffer, 0);
	}
}

