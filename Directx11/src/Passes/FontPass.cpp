#include "pch.h"
#include "FontPass.h"

namespace Engine
{

	bool FontPass::Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext, std::string fontpath)
	{
		FT_Library ft;
		if (FT_Init_FreeType(&ft))
		{
			std::cout << "ERROR::FREETYPE: Could not init FreeType Library" << std::endl;
			return false;
		}

		FT_Face face;
		if (FT_New_Face(ft, fontpath.c_str(), 0, &face))
		{
			std::cout << "ERROR::FREETYPE: Failed to load font" << std::endl;
			return false;
		}

		FT_Set_Pixel_Sizes(face, 0, 48);

		for (unsigned char c = 0; c < 128; c++)
		{
			// load character glyph 
			if (FT_Load_Char(face, c, FT_LOAD_RENDER))
			{
				std::cout << "ERROR::FREETYTPE: Failed to load Glyph" << std::endl;
				continue;
			}
			// create texture
			Microsoft::WRL::ComPtr<ID3D11Texture2D> tex = nullptr;
			{

				D3D11_TEXTURE2D_DESC texture_desc = {};
				texture_desc.Width = face->glyph->bitmap.width;
				texture_desc.Height = face->glyph->bitmap.rows;
				texture_desc.MipLevels = 1;
				texture_desc.ArraySize = 1;
				texture_desc.Format = DXGI_FORMAT_R8_UNORM;
				texture_desc.SampleDesc.Count = 1;
				texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
				texture_desc.MipLevels = 1;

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

				Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;


				hr = device->CreateShaderResourceView(tex.Get(), &view_desc, srv.GetAddressOf());
				if (FAILED(hr))
				{
					ErrorLogger::Log(hr, L"Failed to create SRV\n");

				}
				deviceContext->UpdateSubresource(tex.Get(), 0, nullptr, face->glyph->bitmap.buffer, face->glyph->bitmap.width, 0);
			    // now store character for later use
			    Character character = {
				srv,
				XMFLOAT2(face->glyph->bitmap.width, face->glyph->bitmap.rows),
				XMFLOAT2(face->glyph->bitmap_left, face->glyph->bitmap_top),
				face->glyph->advance.x
			    };
			    m_Characters.insert(std::pair<char, Character>(c, character));
			}
		}
		FT_Done_Face(face);
		FT_Done_FreeType(ft);
	}

	void FontPass::RenderText(ID3D11DeviceContext* devicecontext, std::string text, float x, float y, float scale, XMFLOAT3 color)
	{
		// activate corresponding render state	
		devicecontext->draw

		// iterate through all characters
		std::string::const_iterator c;
		for (c = text.begin(); c != text.end(); c++)
		{
			Character ch = Characters[*c];

			float xpos = x + ch.Bearing.x * scale;
			float ypos = y - (ch.Size.y - ch.Bearing.y) * scale;

			float w = ch.Size.x * scale;
			float h = ch.Size.y * scale;
			// update VBO for each character
			float vertices[6][4] = {
				{ xpos,     ypos + h,   0.0f, 0.0f },
				{ xpos,     ypos,       0.0f, 1.0f },
				{ xpos + w, ypos,       1.0f, 1.0f },

				{ xpos,     ypos + h,   0.0f, 0.0f },
				{ xpos + w, ypos,       1.0f, 1.0f },
				{ xpos + w, ypos + h,   1.0f, 0.0f }
			};
			// render glyph texture over quad
			glBindTexture(GL_TEXTURE_2D, ch.textureID);
			// update content of VBO memory
			glBindBuffer(GL_ARRAY_BUFFER, VBO);
			glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vertices), vertices);
			glBindBuffer(GL_ARRAY_BUFFER, 0);
			// render quad
			glDrawArrays(GL_TRIANGLES, 0, 6);
			// now advance cursors for next glyph (note that advance is number of 1/64 pixels)
			x += (ch.Advance >> 6) * scale; // bitshift by 6 to get value in pixels (2^6 = 64)
		}
		glBindVertexArray(0);
		glBindTexture(GL_TEXTURE_2D, 0);
	}
	void FontPass::ImGuiPass()
	{
		
	}

	std::vector<ID3D11ShaderResourceView*> FontPass::GetSRVRenderTarget()
	{
		
	}


	void FontPass::Draw(Graphics* gfx)
	{
		
	}

}
