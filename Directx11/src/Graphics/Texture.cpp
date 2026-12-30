#include "pch.h"
#include "Texture.h"
#include "stb_image.h"
#include "..\\ErrorLogger.h"
namespace Engine
{
Texture::Texture(ID3D11Device* device, const Color& color, aiTextureType type)
{
	this->Initialize1x1ColorTexture(device, color, type);
}

Texture::Texture(ID3D11Device* device, const Color* colorData, UINT width, UINT height, aiTextureType type)
{
	this->InitializeColorTexture(device, colorData, width, height, type);
}

Texture::Texture(ID3D11Device* device, ID3D11DeviceContext* deviceContext, const std::string& filePath, aiTextureType type)
{
	this->type = type;

	// load image
	unsigned char* data = nullptr;
	int img_width, img_height, img_channels;
	{
		data = stbi_load(filePath.c_str(), &img_width, &img_height, &img_channels, 4);
		if (data == nullptr)
		{
			ErrorLogger::Log("Failed to load image\n");
			return;
		}
	}
	// create texture
	Microsoft::WRL::ComPtr<ID3D11Texture2D> tex = nullptr;
	{

		D3D11_TEXTURE2D_DESC texture_desc = {};
		texture_desc.Width = img_width;
		texture_desc.Height = img_height;
		texture_desc.MipLevels = 1;
		texture_desc.ArraySize = 1;
	if (type == aiTextureType_DIFFUSE)
	{
		texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	}
	else if( type == aiTextureType_NORMALS)
	{
		texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	}
	else if (type == aiTextureType_DIFFUSE_ROUGHNESS)
	{
		texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	}
	else if (type == aiTextureType_LIGHTMAP)
	{
		texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	}
		texture_desc.SampleDesc.Count = 1;
		texture_desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
		texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		texture_desc.MipLevels = 0; // 0 = generate all mip levels

		//D3D11_SUBRESOURCE_DATA subresource_data = {};
		//subresource_data.pSysMem = data;
		//subresource_data.SysMemPitch = img_width * 4;

		HRESULT hr = device->CreateTexture2D(&texture_desc, nullptr, tex.GetAddressOf());
		if (FAILED(hr))
		{
			ErrorLogger::Log(hr, L"Failed to create texture 2d\n");
			return;
		}
	

	// create texture view
	
		D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
		view_desc.Format = texture_desc.Format;
		view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		view_desc.Texture2D.MipLevels = -1;
		view_desc.Texture2D.MostDetailedMip = 0;
		
		hr = device->CreateShaderResourceView(tex.Get(), &view_desc, textureView.GetAddressOf());
		if (FAILED(hr))
		{
			ErrorLogger::Log(hr, L"Failed to create SRV\n");

		}
		deviceContext->UpdateSubresource(tex.Get(), 0, nullptr, data, img_width * 4, 0);
		deviceContext->GenerateMips(textureView.Get());
	}
	texture = tex;
	stbi_image_free(data);
}

Texture::Texture(ID3D11Device* device, aiTexture* intexture, size_t size, aiTextureType type)
{
	this->type = type;


	// load image
	unsigned char* data = nullptr;
	int img_width, img_height, img_channels;
	{
	if (intexture->mHeight == 0)
	{
		data = stbi_load_from_memory(reinterpret_cast<unsigned char*> (intexture->pcData), intexture->mWidth, &img_width, &img_height, &img_channels, 4);
	}
	else
	{
		data = stbi_load_from_memory(reinterpret_cast<unsigned char*> (intexture->pcData), intexture->mWidth * intexture->mHeight, &img_width, &img_height, &img_channels, 4);

	}
		if (data == nullptr)
		{
			ErrorLogger::Log("Failed to load image\n");
			return;
		}
	}

	Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;

	D3D11_TEXTURE2D_DESC textureDesc = {};
	textureDesc.Width = img_width;
	textureDesc.Height = img_height;
	textureDesc.MipLevels = 0; // full mip chain
	textureDesc.ArraySize = 1;
	textureDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	textureDesc.SampleDesc.Count = 1;
	textureDesc.SampleDesc.Quality = 0;
	textureDesc.Usage = D3D11_USAGE_DEFAULT;
	textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	textureDesc.CPUAccessFlags = 0;
	textureDesc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

	HRESULT hr = device->CreateTexture2D(
		&textureDesc,
		nullptr,
		tex.GetAddressOf()
	);

	if (FAILED(hr))
	{
		ErrorLogger::Log(hr, L"Failed to create texture 2D");
		return;
	}

	// create texture view
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
		view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		view_desc.Texture2D.MipLevels = 1;
		HRESULT hr = device->CreateShaderResourceView(tex.Get(), &view_desc, textureView.GetAddressOf());

	COM_ERROR_IF_FAILED(hr, "Failed to create Texture from memory.");
	}
	assert(false && "Not done");



	texture = tex;
}

aiTextureType Texture::GetType()
{
	return this->type;
}

ID3D11Texture2D* Texture::GetRawTexture()
{
	ID3D11Texture2D* pTexture = nullptr;

	// Step 1: Query the resource for a texture interface
	HRESULT hr = texture->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pTexture));
	if (FAILED(hr) || !pTexture)
	{
		ErrorLogger::Log(hr, "Failed to query texture");
		return nullptr;
	}
	return pTexture;
}

ID3D11ShaderResourceView* Texture::GetTextureResourceView()
{
	return this->textureView.Get();
}

ID3D11ShaderResourceView** Texture::GetTextureResourceViewAddress()
{
	return this->textureView.GetAddressOf();
}

void Texture::Initialize1x1ColorTexture(ID3D11Device* device, const Color& colorData, aiTextureType type)
{
	InitializeColorTexture(device, &colorData, 1, 1, type);
}

void Texture::InitializeColorTexture(ID3D11Device* device, const Color* colorData, UINT width, UINT height, aiTextureType type)
{
	this->type = type;
	CD3D11_TEXTURE2D_DESC textureDesc(DXGI_FORMAT_R8G8B8A8_UNORM, width, height);
	ID3D11Texture2D* p2DTexture = nullptr;
	D3D11_SUBRESOURCE_DATA initialData{};
	initialData.pSysMem = colorData;
	initialData.SysMemPitch = width * sizeof(Color);
	HRESULT hr = device->CreateTexture2D(&textureDesc, &initialData, &p2DTexture);
	COM_ERROR_IF_FAILED(hr, "Failed to initialize texture from color data.");
	texture = static_cast<ID3D11Texture2D*>(p2DTexture);
	CD3D11_SHADER_RESOURCE_VIEW_DESC srvDesc(D3D11_SRV_DIMENSION_TEXTURE2D, textureDesc.Format);
	hr = device->CreateShaderResourceView(texture.Get(), &srvDesc, textureView.GetAddressOf());
	COM_ERROR_IF_FAILED(hr, "Failed to create shader resource view from texture generated from color data.");
}
}