#pragma once

#include "BasePass.h"

#include <ft2build.h>
#include FT_FREETYPE_H 
namespace Engine
{
	struct Character {
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> glyph;  // ID handle of the glyph texture
		XMFLOAT2   Size;       // Size of glyph
		XMFLOAT2   Bearing;    // Offset from baseline to left/top of glyph
		unsigned int Advance;    // Offset to advance to next glyph
	};
	class FontPass : public BasePass
	{
	public:
	    bool Initialize(ID3D11Device* device, std::string fontpath);
		void RenderText(ID3D11DeviceContext* devicecontext, std::string text, float x, float y, float scale, XMFLOAT3 color);
		void LoadFont(std::string path);


		void ImGuiPass() override;


		std::vector<ID3D11ShaderResourceView*> GetSRVRenderTarget() override;

	private:
		bool Initialize(ID3D11Device* device) override;


		void Draw(Graphics* gfx) override;
		std::map<char, Character> m_Characters;
	};
}