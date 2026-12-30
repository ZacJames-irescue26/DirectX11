#include "pch.h"
#include "RayTracedShadowPass.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <ctime>

namespace Engine
{
	namespace
	{
		struct BuildTri
		{
			XMFLOAT3 V0, V1, V2;
			XMFLOAT3 Centroid;
			XMFLOAT3 Albedo = { 0.7f, 0.7f, 0.7f }; // linear diffuse colour (used by GI rays)
		};

		// A small CPU copy of a texture (one low mip), linear colour, for per-triangle albedo.
		struct CpuImage
		{
			uint32_t W = 0, H = 0;
			std::vector<XMFLOAT3> Px;

			XMFLOAT3 Sample(float u, float v) const
			{
				if (Px.empty()) return { 0.7f, 0.7f, 0.7f };
				u -= std::floor(u);
				v -= std::floor(v);
				uint32_t x = std::min(W - 1, static_cast<uint32_t>(u * W));
				uint32_t y = std::min(H - 1, static_cast<uint32_t>(v * H));
				return Px[size_t(y) * W + x];
			}
		};

		float SrgbToLinear(float c)
		{
			return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
		}

		// Reads back the first mip that is <= maxSize on its longest side.
		bool ReadTextureMip(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11ShaderResourceView* srv, uint32_t maxSize, CpuImage& out)
		{
			if (!srv) return false;
			Microsoft::WRL::ComPtr<ID3D11Resource> res;
			srv->GetResource(res.GetAddressOf());
			Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
			if (!res || FAILED(res.As(&tex))) return false;

			D3D11_TEXTURE2D_DESC d = {};
			tex->GetDesc(&d);
			const bool srgb = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
			if (!srgb && d.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
				return false;

			uint32_t mip = 0;
			while (mip + 1 < d.MipLevels && std::max(d.Width >> mip, d.Height >> mip) > maxSize)
				++mip;
			const uint32_t w = std::max(1u, d.Width >> mip), h = std::max(1u, d.Height >> mip);

			D3D11_TEXTURE2D_DESC sd = {};
			sd.Width = w; sd.Height = h; sd.MipLevels = 1; sd.ArraySize = 1;
			sd.Format = d.Format; sd.SampleDesc.Count = 1;
			sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
			if (FAILED(device->CreateTexture2D(&sd, nullptr, staging.GetAddressOf()))) return false;

			context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex.Get(), D3D11CalcSubresource(mip, 0, d.MipLevels), nullptr);
			D3D11_MAPPED_SUBRESOURCE m = {};
			if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;

			out.W = w; out.H = h;
			out.Px.resize(size_t(w) * h);
			for (uint32_t y = 0; y < h; ++y)
			{
				const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
				for (uint32_t x = 0; x < w; ++x)
				{
					float r = row[x * 4 + 0] / 255.0f, g = row[x * 4 + 1] / 255.0f, b = row[x * 4 + 2] / 255.0f;
					if (srgb) { r = SrgbToLinear(r); g = SrgbToLinear(g); b = SrgbToLinear(b); }
					out.Px[size_t(y) * w + x] = { r, g, b };
				}
			}
			context->Unmap(staging.Get(), 0);
			return true;
		}

		struct Bounds
		{
			XMFLOAT3 Min = { FLT_MAX,  FLT_MAX,  FLT_MAX };
			XMFLOAT3 Max = { -FLT_MAX, -FLT_MAX, -FLT_MAX };

			void Grow(const XMFLOAT3& p)
			{
				Min = { std::min(Min.x, p.x), std::min(Min.y, p.y), std::min(Min.z, p.z) };
				Max = { std::max(Max.x, p.x), std::max(Max.y, p.y), std::max(Max.z, p.z) };
			}
			void Grow(const Bounds& b)
			{
				if (b.Min.x > b.Max.x) return; // empty
				Grow(b.Min);
				Grow(b.Max);
			}
			float Area() const
			{
				if (Min.x > Max.x) return 0.0f;
				float ex = Max.x - Min.x, ey = Max.y - Min.y, ez = Max.z - Min.z;
				return 2.0f * (ex * ey + ey * ez + ez * ex);
			}
		};

		float Axis(const XMFLOAT3& v, int a) { return a == 0 ? v.x : (a == 1 ? v.y : v.z); }

		struct BuildNode
		{
			Bounds Box;
			uint32_t First = 0;
			uint32_t Count = 0;
			uint32_t Left = 0; // index of left child (right = Left + 1) when Count == 0
		};

		// Binned SAH BVH builder (12 bins). Children of a node are stored next to each other.
		class SAHBuilder
		{
		public:
			SAHBuilder(std::vector<BuildTri>& tris, int maxLeafTris)
				: m_Tris(tris), m_MaxLeaf(std::max(1, maxLeafTris))
			{
				m_Index.resize(tris.size());
				for (uint32_t i = 0; i < tris.size(); ++i)
					m_Index[i] = i;
			}

			void Build()
			{
				m_Nodes.clear();
				m_Nodes.reserve(m_Tris.size() * 2);
				if (m_Tris.empty())
					return;

				BuildNode root;
				root.First = 0;
				root.Count = static_cast<uint32_t>(m_Tris.size());
				m_Nodes.push_back(root);
				UpdateBounds(0);

				// Explicit stack: (node, depth)
				std::vector<std::pair<uint32_t, uint32_t>> stack;
				stack.push_back({ 0, 1 });
				while (!stack.empty())
				{
					auto [nodeIndex, depth] = stack.back();
					stack.pop_back();
					MaxDepth = std::max(MaxDepth, depth);

					uint32_t left, right;
					if (Split(nodeIndex, left, right))
					{
						stack.push_back({ left, depth + 1 });
						stack.push_back({ right, depth + 1 });
					}
				}
			}

			std::vector<BuildNode> m_Nodes;
			std::vector<uint32_t> m_Index;
			uint32_t MaxDepth = 0;

		private:
			std::vector<BuildTri>& m_Tris;
			int m_MaxLeaf;
			static constexpr int BINS = 12;

			void UpdateBounds(uint32_t n)
			{
				BuildNode& node = m_Nodes[n];
				node.Box = Bounds();
				for (uint32_t i = 0; i < node.Count; ++i)
				{
					const BuildTri& t = m_Tris[m_Index[node.First + i]];
					node.Box.Grow(t.V0);
					node.Box.Grow(t.V1);
					node.Box.Grow(t.V2);
				}
			}

			bool Split(uint32_t n, uint32_t& outLeft, uint32_t& outRight)
			{
				const uint32_t first = m_Nodes[n].First;
				const uint32_t count = m_Nodes[n].Count;
				if (count <= static_cast<uint32_t>(m_MaxLeaf))
					return false;

				// Centroid bounds
				Bounds cb;
				for (uint32_t i = 0; i < count; ++i)
					cb.Grow(m_Tris[m_Index[first + i]].Centroid);

				int bestAxis = -1;
				int bestSplit = -1;
				float bestCost = FLT_MAX;

				for (int axis = 0; axis < 3; ++axis)
				{
					float lo = Axis(cb.Min, axis), hi = Axis(cb.Max, axis);
					if (hi - lo < 1e-6f)
						continue;

					Bounds binBox[BINS];
					uint32_t binCount[BINS] = {};
					float scale = BINS / (hi - lo);

					for (uint32_t i = 0; i < count; ++i)
					{
						const BuildTri& t = m_Tris[m_Index[first + i]];
						int b = std::min(BINS - 1, static_cast<int>((Axis(t.Centroid, axis) - lo) * scale));
						binCount[b]++;
						binBox[b].Grow(t.V0);
						binBox[b].Grow(t.V1);
						binBox[b].Grow(t.V2);
					}

					// Sweep from both sides
					float leftArea[BINS - 1], rightArea[BINS - 1];
					uint32_t leftCount[BINS - 1], rightCount[BINS - 1];
					Bounds lb, rb;
					uint32_t lc = 0, rc = 0;
					for (int i = 0; i < BINS - 1; ++i)
					{
						lc += binCount[i];
						lb.Grow(binBox[i]);
						leftCount[i] = lc;
						leftArea[i] = lb.Area();

						rc += binCount[BINS - 1 - i];
						rb.Grow(binBox[BINS - 1 - i]);
						rightCount[BINS - 2 - i] = rc;
						rightArea[BINS - 2 - i] = rb.Area();
					}

					for (int i = 0; i < BINS - 1; ++i)
					{
						if (leftCount[i] == 0 || rightCount[i] == 0)
							continue;
						float cost = leftCount[i] * leftArea[i] + rightCount[i] * rightArea[i];
						if (cost < bestCost)
						{
							bestCost = cost;
							bestAxis = axis;
							bestSplit = i;
						}
					}
				}

				uint32_t leftCountFinal = 0;
				const float parentCost = m_Nodes[n].Box.Area() * count;

				if (bestAxis >= 0 && bestCost < parentCost)
				{
					float lo = Axis(cb.Min, bestAxis), hi = Axis(cb.Max, bestAxis);
					float scale = BINS / (hi - lo);
					auto mid = std::partition(m_Index.begin() + first, m_Index.begin() + first + count,
						[&](uint32_t ti)
						{
							int b = std::min(BINS - 1, static_cast<int>((Axis(m_Tris[ti].Centroid, bestAxis) - lo) * scale));
							return b <= bestSplit;
						});
					leftCountFinal = static_cast<uint32_t>(mid - (m_Index.begin() + first));
				}

				// SAH said "don't split" or failed: only split anyway if the leaf would be too big.
				if (leftCountFinal == 0 || leftCountFinal == count)
				{
					if (count <= 16)
						return false;

					// Median split on the longest centroid axis.
					float ex = cb.Max.x - cb.Min.x, ey = cb.Max.y - cb.Min.y, ez = cb.Max.z - cb.Min.z;
					int axis = (ex > ey && ex > ez) ? 0 : (ey > ez ? 1 : 2);
					auto begin = m_Index.begin() + first;
					std::nth_element(begin, begin + count / 2, begin + count,
						[&](uint32_t a, uint32_t b) { return Axis(m_Tris[a].Centroid, axis) < Axis(m_Tris[b].Centroid, axis); });
					leftCountFinal = count / 2;
				}

				outLeft = static_cast<uint32_t>(m_Nodes.size());
				outRight = outLeft + 1;

				BuildNode leftNode;
				leftNode.First = first;
				leftNode.Count = leftCountFinal;
				BuildNode rightNode;
				rightNode.First = first + leftCountFinal;
				rightNode.Count = count - leftCountFinal;

				m_Nodes.push_back(leftNode);
				m_Nodes.push_back(rightNode);
				UpdateBounds(outLeft);
				UpdateBounds(outRight);

				m_Nodes[n].Left = outLeft;
				m_Nodes[n].Count = 0; // now an inner node
				return true;
			}
		};

		// Debug output window only (ErrorLogger::Log pops a message box).
		void RTLog(const std::string& msg)
		{
			OutputDebugStringA(("[RTShadows] " + msg + "\n").c_str());
		}

		// IEEE half -> float (avoids depending on DirectXPackedVector.h).
		float HalfToFloat(uint16_t h)
		{
			uint32_t sign = (h & 0x8000u) << 16;
			uint32_t exp = (h >> 10) & 0x1Fu;
			uint32_t mant = h & 0x3FFu;
			uint32_t bits;
			if (exp == 0)
			{
				if (mant == 0)
					bits = sign; // +-0
				else
				{
					// Subnormal: normalise it.
					exp = 1;
					while ((mant & 0x400u) == 0) { mant <<= 1; --exp; }
					mant &= 0x3FFu;
					bits = sign | ((exp + 112u) << 23) | (mant << 13);
				}
			}
			else if (exp == 31)
				bits = sign | 0x7F800000u | (mant << 13); // inf / NaN
			else
				bits = sign | ((exp + 112u) << 23) | (mant << 13);

			float f;
			std::memcpy(&f, &bits, sizeof(f));
			return f;
		}

		// ---- CPU mirror of the shader's traversal (used by the centre-pixel probe) ----
		XMFLOAT3 Sub3(XMFLOAT3 a, XMFLOAT3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		XMFLOAT3 Cross3(XMFLOAT3 a, XMFLOAT3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		float Dot3(XMFLOAT3 a, XMFLOAT3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

		bool CpuRayBox(XMFLOAT3 o, XMFLOAT3 inv, XMFLOAT3 mn, XMFLOAT3 mx, float tMax, float& tEnter)
		{
			float O[3] = { o.x, o.y, o.z }, I[3] = { inv.x, inv.y, inv.z }, A[3] = { mn.x, mn.y, mn.z }, B[3] = { mx.x, mx.y, mx.z };
			float tn = 0.0f, tf = tMax;
			for (int a = 0; a < 3; ++a)
			{
				float t0 = (A[a] - O[a]) * I[a], t1 = (B[a] - O[a]) * I[a];
				tn = std::max(tn, std::min(t0, t1));
				tf = std::min(tf, std::max(t0, t1));
			}
			tEnter = tn;
			return tn <= tf;
		}

		bool CpuRayTri(XMFLOAT3 o, XMFLOAT3 d, const RTTriangle& tri, float tMax, float& tHit)
		{
			XMFLOAT3 e1 = { tri.E1.x, tri.E1.y, tri.E1.z }, e2 = { tri.E2.x, tri.E2.y, tri.E2.z }, v0 = { tri.V0.x, tri.V0.y, tri.V0.z };
			XMFLOAT3 p = Cross3(d, e2);
			float det = Dot3(e1, p);
			if (std::fabs(det) <= 1e-10f) return false;
			float inv = 1.0f / det;
			XMFLOAT3 s = Sub3(o, v0);
			float u = Dot3(s, p) * inv;
			XMFLOAT3 q = Cross3(s, e1);
			float v = Dot3(d, q) * inv;
			float tt = Dot3(e2, q) * inv;
			if (u >= 0.0f && v >= 0.0f && u + v <= 1.0f && tt > 1e-4f && tt < tMax) { tHit = tt; return true; }
			return false;
		}

		// ---- Compressed node encoding ----
		constexpr uint32_t QNODE_NONE = 0xFFFFFFFFu;

		uint32_t PackChildInfo(int32_t index, uint32_t count)
		{
			if (index < 0) return QNODE_NONE;
			return (std::min(count, 30u) << 27) | (static_cast<uint32_t>(index) & 0x07FFFFFFu);
		}

		// Quantise [cmin, cmax] to 8 bits inside [origin, origin + 255 * scale], rounding outwards.
		void QuantiseBox(XMFLOAT3 cmin, XMFLOAT3 cmax, XMFLOAT3 origin, XMFLOAT3 scale, uint32_t qmin[3], uint32_t qmax[3])
		{
			const float mn[3] = { cmin.x, cmin.y, cmin.z }, mx[3] = { cmax.x, cmax.y, cmax.z };
			const float o[3] = { origin.x, origin.y, origin.z }, s[3] = { scale.x, scale.y, scale.z };
			for (int a = 0; a < 3; ++a)
			{
				int lo = static_cast<int>(std::floor((mn[a] - o[a]) / s[a]));
				int hi = static_cast<int>(std::ceil((mx[a] - o[a]) / s[a]));
				lo = std::clamp(lo, 0, 255);
				hi = std::clamp(hi, 0, 255);
				// Guard against float rounding (and the GPU fusing the multiply-add): keep a
				// margin of a thousandth of a step on both sides.
				while (lo > 0 && o[a] + lo * s[a] > mn[a] - s[a] * 1e-3f) --lo;
				while (hi < 255 && o[a] + hi * s[a] < mx[a] + s[a] * 1e-3f) ++hi;
				qmin[a] = static_cast<uint32_t>(lo);
				qmax[a] = static_cast<uint32_t>(hi);
			}
		}

		RTQNode EncodeQNode(const RTBVHNode& n)
		{
			RTQNode q = {};
			q.LInfo = PackChildInfo(n.LIndex, n.LCount);
			q.RInfo = PackChildInfo(n.RIndex, n.RCount);

			// Union of the children that exist
			XMFLOAT3 umin = { FLT_MAX, FLT_MAX, FLT_MAX }, umax = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
			auto grow = [&](XMFLOAT3 a, XMFLOAT3 b)
				{
					umin = { std::min(umin.x, a.x), std::min(umin.y, a.y), std::min(umin.z, a.z) };
					umax = { std::max(umax.x, b.x), std::max(umax.y, b.y), std::max(umax.z, b.z) };
				};
			if (n.LIndex >= 0) grow(n.LMin, n.LMax);
			if (n.RIndex >= 0) grow(n.RMin, n.RMax);
			if (umin.x > umax.x) { umin = umax = { 0, 0, 0 }; }

			// Pad so the 0..255 range strictly contains the union (and flat boxes get a size).
			float ext[3] = { umax.x - umin.x, umax.y - umin.y, umax.z - umin.z };
			float maxExt = std::max({ ext[0], ext[1], ext[2], 1e-6f });
			float pad = maxExt * 1e-4f + 1e-6f;
			q.Origin = { umin.x - pad, umin.y - pad, umin.z - pad };
			q.Scale = { (ext[0] + 2 * pad) / 254.0f, (ext[1] + 2 * pad) / 254.0f, (ext[2] + 2 * pad) / 254.0f };

			uint32_t lmin[3] = {}, lmax[3] = {}, rmin[3] = {}, rmax[3] = {};
			if (n.LIndex >= 0) QuantiseBox(n.LMin, n.LMax, q.Origin, q.Scale, lmin, lmax);
			if (n.RIndex >= 0) QuantiseBox(n.RMin, n.RMax, q.Origin, q.Scale, rmin, rmax);
			q.Q[0] = lmin[0] | (lmin[1] << 8) | (lmin[2] << 16) | (lmax[0] << 24);
			q.Q[1] = lmax[1] | (lmax[2] << 8) | (rmin[0] << 16) | (rmin[1] << 24);
			q.Q[2] = rmin[2] | (rmax[0] << 8) | (rmax[1] << 16) | (rmax[2] << 24);
			q.Q[3] = 0;
			return q;
		}

		// Decode exactly like the shader does (used by tests / tools).
		void DecodeQBoxes(const RTQNode& q, XMFLOAT3& lmin, XMFLOAT3& lmax, XMFLOAT3& rmin, XMFLOAT3& rmax)
		{
			auto b = [](uint32_t v, int s) { return static_cast<float>((v >> s) & 255u); };
			lmin = { q.Origin.x + b(q.Q[0], 0) * q.Scale.x,  q.Origin.y + b(q.Q[0], 8) * q.Scale.y,  q.Origin.z + b(q.Q[0], 16) * q.Scale.z };
			lmax = { q.Origin.x + b(q.Q[0], 24) * q.Scale.x, q.Origin.y + b(q.Q[1], 0) * q.Scale.y,  q.Origin.z + b(q.Q[1], 8) * q.Scale.z };
			rmin = { q.Origin.x + b(q.Q[1], 16) * q.Scale.x, q.Origin.y + b(q.Q[1], 24) * q.Scale.y, q.Origin.z + b(q.Q[2], 0) * q.Scale.z };
			rmax = { q.Origin.x + b(q.Q[2], 8) * q.Scale.x,  q.Origin.y + b(q.Q[2], 16) * q.Scale.y, q.Origin.z + b(q.Q[2], 24) * q.Scale.z };
		}

		struct CpuTraceResult { bool Hit = false; float T = 0.0f; uint32_t Steps = 0; uint32_t TriTests = 0; uint32_t MaxStack = 0; };

		CpuTraceResult CpuAnyHit(const std::vector<RTBVHNode>& nodes, const std::vector<RTTriangle>& tris,
			XMFLOAT3 o, XMFLOAT3 d, float tMax)
		{
			CpuTraceResult r;
			if (nodes.empty()) return r;
			auto safe = [](float v) { return std::fabs(v) > 1e-8f ? v : (v >= 0.0f ? 1e-8f : -1e-8f); };
			XMFLOAT3 inv = { 1.0f / safe(d.x), 1.0f / safe(d.y), 1.0f / safe(d.z) };
			uint32_t stack[64]; uint32_t sp = 0; uint32_t node = 0;
			for (;;)
			{
				const RTBVHNode& n = nodes[node];
				++r.Steps;
				float tl, tr;
				bool hl = CpuRayBox(o, inv, n.LMin, n.LMax, tMax, tl) && n.LIndex >= 0;
				bool hr = CpuRayBox(o, inv, n.RMin, n.RMax, tMax, tr) && n.RIndex >= 0;
				auto leaf = [&](int32_t first, uint32_t count) {
					for (uint32_t i = 0; i < count; ++i) { ++r.TriTests; float th; if (CpuRayTri(o, d, tris[first + i], tMax, th)) { r.Hit = true; r.T = th; return true; } }
					return false; };
				if (hl && n.LCount > 0) { if (leaf(n.LIndex, n.LCount)) return r; hl = false; }
				if (hr && n.RCount > 0) { if (leaf(n.RIndex, n.RCount)) return r; hr = false; }
				if (hl && hr) { bool lf = tl <= tr; if (sp < 64) stack[sp++] = (uint32_t)(lf ? n.RIndex : n.LIndex); node = (uint32_t)(lf ? n.LIndex : n.RIndex); }
				else if (hl) node = (uint32_t)n.LIndex;
				else if (hr) node = (uint32_t)n.RIndex;
				else { if (sp == 0) break; node = stack[--sp]; }
				r.MaxStack = std::max(r.MaxStack, sp);
			}
			return r;
		}

		template<typename T>
		bool CreateStructured(ID3D11Device* device, const std::vector<T>& data,
			Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv)
		{
			buffer.Reset();
			srv.Reset();
			if (!device || data.empty())
				return false;

			D3D11_BUFFER_DESC desc = {};
			desc.ByteWidth = static_cast<UINT>(sizeof(T) * data.size());
			desc.Usage = D3D11_USAGE_IMMUTABLE;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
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
			return SUCCEEDED(device->CreateShaderResourceView(buffer.Get(), &srvDesc, srv.GetAddressOf()));
		}
	}

	bool RayTracedShadowPass::Initialize(ID3D11Device* device)
	{
		return false;
	}

	bool RayTracedShadowPass::Initialize(ID3D11Device* device, ID3D11DeviceContext* deviceContext)
	{
		m_Device = device;

		if (!m_ShadowCS.Initialize(device, Project::GetEditorShaderPath("RayTracedShadows_c.cso").wstring().c_str()))
			return false;

		COM_ERROR_IF_FAILED(m_CB.Initialize(device, deviceContext), "Failed to create RT shadow constant buffer");
		CreateTimers(device);

		return CreateMask(device);
	}

	bool RayTracedShadowPass::CreateMask(ID3D11Device* device)
	{
		m_MaskTexture.Reset();
		m_MaskSRV.Reset();
		m_MaskUAV.Reset();
		m_HistoryValid = false;

		const uint32_t ds = std::max(1u, m_Downscale);
		m_MaskWidth = std::max(1u, (static_cast<uint32_t>(Graphics::windowWidth) + ds - 1) / ds);
		m_MaskHeight = std::max(1u, (static_cast<uint32_t>(Graphics::windowHeight) + ds - 1) / ds);

		auto make = [&](DXGI_FORMAT fmt,
			Microsoft::WRL::ComPtr<ID3D11Texture2D>& tex,
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,
			Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>& uav) -> bool
			{
				tex.Reset(); srv.Reset(); uav.Reset();
				D3D11_TEXTURE2D_DESC desc = {};
				desc.Width = m_MaskWidth;
				desc.Height = m_MaskHeight;
				desc.MipLevels = 1;
				desc.ArraySize = 1;
				desc.Format = fmt;
				desc.SampleDesc.Count = 1;
				desc.Usage = D3D11_USAGE_DEFAULT;
				desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
				return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, tex.GetAddressOf())) &&
					   SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf())) &&
					   SUCCEEDED(device->CreateUnorderedAccessView(tex.Get(), nullptr, uav.GetAddressOf()));
			};

		for (int i = 0; i < 2; ++i)
		{
			if (!make(DXGI_FORMAT_R16_FLOAT, m_MaskTex[i], m_MaskSRVs[i], m_MaskUAVs[i])) return false;
			if (!make(DXGI_FORMAT_R32_FLOAT, m_DistTex[i], m_DistSRVs[i], m_DistUAVs[i])) return false;
		}
		m_Current = 0;
		m_MaskTexture = m_MaskTex[0];
		m_MaskSRV = m_MaskSRVs[0];
		m_MaskUAV = m_MaskUAVs[0];
		return true;
	}

	void RayTracedShadowPass::CreateTimers(ID3D11Device* device)
	{
		D3D11_QUERY_DESC disjoint = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
		D3D11_QUERY_DESC stamp = { D3D11_QUERY_TIMESTAMP, 0 };
		for (int i = 0; i < TIMER_FRAMES; ++i)
		{
			device->CreateQuery(&disjoint, m_TimerDisjoint[i].ReleaseAndGetAddressOf());
			device->CreateQuery(&stamp, m_TimerStart[i].ReleaseAndGetAddressOf());
			device->CreateQuery(&stamp, m_TimerEnd[i].ReleaseAndGetAddressOf());
			m_TimerIssued[i] = false;
		}
	}

	void RayTracedShadowPass::ReadTimers(ID3D11DeviceContext* context)
	{
		// Read the oldest frame in the ring; skip (don't wait) if it isn't ready yet.
		const int i = (m_TimerIndex + 1) % TIMER_FRAMES;
		if (!m_TimerIssued[i] || !m_TimerDisjoint[i])
			return;

		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
		UINT64 t0 = 0, t1 = 0;
		if (context->GetData(m_TimerDisjoint[i].Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
		if (context->GetData(m_TimerStart[i].Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
		if (context->GetData(m_TimerEnd[i].Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
		m_TimerIssued[i] = false;

		if (dj.Disjoint || dj.Frequency == 0 || t1 < t0)
			return;
		m_GpuMs = static_cast<float>(double(t1 - t0) / double(dj.Frequency) * 1000.0);
		m_GpuMsAvg = m_GpuMsAvg <= 0.0f ? m_GpuMs : m_GpuMsAvg * 0.95f + m_GpuMs * 0.05f;
	}

	void RayTracedShadowPass::BuildAccel(Scene& scene, ID3D11Device* device)
	{
		auto start = std::chrono::high_resolution_clock::now();

		m_NeedsRebuild = false;
		m_LastScene = &scene;
		m_HistoryValid = false;
		m_NodeCount = m_TriCount = m_LeafCount = m_MaxDepth = 0;
		m_NodeBuffer.Reset(); m_NodeSRV.Reset();
		m_TriBuffer.Reset(); m_TriSRV.Reset();
		m_TriAlbedoBuffer.Reset(); m_TriAlbedoSRV.Reset();

		// ---- 1. Gather world-space triangles from every STATIC mesh ----
		// Skip anything that moves: physics objects and anything attached to a camera
		// (e.g. the player and the first-person gun). Baking those in leaves a phantom
		// copy at its build-time position that casts wrong shadows and costs a lot to trace.
		auto isDynamic = [&](Entity* e) -> bool
			{
				for (int guard = 0; e && guard < 64; ++guard)
				{
					if (e->HasComponent<PhysicsComponent>() || e->HasComponent<CameraComponent>())
						return true;
					UUID parent = e->GetParent();
					if (parent == 0)
						break;
					auto p = scene.GetEntityByID(parent);
					e = p.get();
				}
				return false;
			};

		m_BuildLog.clear();
		std::vector<BuildTri> tris;

		// Per-texture CPU copies for per-triangle albedo (read once per texture).
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate;
		device->GetImmediateContext(immediate.GetAddressOf());
		std::unordered_map<ID3D11ShaderResourceView*, CpuImage> imageCache;
		auto diffuseImage = [&](Mesh& mesh) -> const CpuImage*
			{
				for (Texture& tex : mesh.textures)
				{
					if (tex.GetType() != aiTextureType_DIFFUSE)
						continue;
					ID3D11ShaderResourceView* srv = tex.GetTextureResourceView();
					auto it = imageCache.find(srv);
					if (it == imageCache.end())
					{
						CpuImage img;
						ReadTextureMip(device, immediate.Get(), srv, 128, img);
						it = imageCache.emplace(srv, std::move(img)).first;
					}
					return it->second.Px.empty() ? nullptr : &it->second;
				}
				return nullptr;
			};
		for (auto& ent : scene.GetEntities())
		{
			auto* sm = ent->GetComponent<StaticMeshComponent>();
			if (!sm)
				continue;

			if (!m_IncludeDynamic && isDynamic(ent.get()))
			{
				m_BuildLog += "skipped (moves): " + ent->GetName() + "\n";
				continue;
			}
			const size_t trisBefore = tris.size();

			XMMATRIX world = scene.GetWorldMatrix(ent.get());

			for (Mesh& mesh : sm->m_Model.GetMeshes())
			{
				const auto& v = mesh.vertices;
				if(v.size() <= 0)
					return;

				const auto& idx = mesh.indices;
				const CpuImage* image = diffuseImage(mesh);
				
				for (size_t i = 0; i + 2 < idx.size(); i += 3)
				{
					if (idx[i] >= v.size() || idx[i + 1] >= v.size() || idx[i + 2] >= v.size())
						continue;

					BuildTri t;
					XMStoreFloat3(&t.V0, XMVector3TransformCoord(XMLoadFloat3(&v[idx[i + 0]].pos), world));
					XMStoreFloat3(&t.V1, XMVector3TransformCoord(XMLoadFloat3(&v[idx[i + 1]].pos), world));
					XMStoreFloat3(&t.V2, XMVector3TransformCoord(XMLoadFloat3(&v[idx[i + 2]].pos), world));

					// Skip degenerate triangles
					XMVECTOR e1 = XMVectorSubtract(XMLoadFloat3(&t.V1), XMLoadFloat3(&t.V0));
					XMVECTOR e2 = XMVectorSubtract(XMLoadFloat3(&t.V2), XMLoadFloat3(&t.V0));
					if (XMVectorGetX(XMVector3LengthSq(XMVector3Cross(e1, e2))) < 1e-14f)
						continue;

					t.Centroid = { (t.V0.x + t.V1.x + t.V2.x) / 3.0f,
								   (t.V0.y + t.V1.y + t.V2.y) / 3.0f,
								   (t.V0.z + t.V1.z + t.V2.z) / 3.0f };

					if (image && v.size() > 0)
					{
						// Average of the texture at the 3 corners and the centre (GI is blurry anyway).
						const XMFLOAT2& a = v[idx[i + 0]].texCoord;
						const XMFLOAT2& b = v[idx[i + 1]].texCoord;
						const XMFLOAT2& c = v[idx[i + 2]].texCoord;
						XMFLOAT3 s0 = image->Sample(a.x, a.y), s1 = image->Sample(b.x, b.y), s2 = image->Sample(c.x, c.y);
						XMFLOAT3 s3 = image->Sample((a.x + b.x + c.x) / 3.0f, (a.y + b.y + c.y) / 3.0f);
						t.Albedo = { (s0.x + s1.x + s2.x + s3.x) * 0.25f, (s0.y + s1.y + s2.y + s3.y) * 0.25f, (s0.z + s1.z + s2.z + s3.z) * 0.25f };
					}
					tris.push_back(t);
				}
			}
			m_BuildLog += "included: " + ent->GetName() + " (" + std::to_string(tris.size() - trisBefore) + " tris)\n";
		}
		RTLog("RT shadows BVH contents:\n" + m_BuildLog);

		if (tris.empty())
		{
			RTLog("RT shadows: no static mesh triangles found, BVH not built.");
			return;
		}

		// ---- 2. Build ----
		SAHBuilder builder(tris, m_MaxLeafTris);
		builder.Build();

		// ---- 3. Flatten to GPU layout: only inner nodes become GPU nodes, each holding
		//         both children's boxes. Breadth-first so parents sit near their children.
		std::vector<RTBVHNode> nodes;
		std::vector<RTTriangle> gpuTris(tris.size());
		{
			const auto& bn = builder.m_Nodes;
			auto fillChild = [&](const BuildNode& c, XMFLOAT3& mn, XMFLOAT3& mx, int32_t& index, uint32_t& count, uint32_t gpuIndexIfInner)
				{
					mn = c.Box.Min;
					mx = c.Box.Max;
					if (c.Count > 0)
					{
						index = static_cast<int32_t>(c.First);
						count = c.Count;
					}
					else
					{
						index = static_cast<int32_t>(gpuIndexIfInner);
						count = 0;
					}
				};

			if (bn[0].Count > 0)
			{
				// Whole scene fits in one leaf: one node, left child = that leaf.
				RTBVHNode g = {};
				fillChild(bn[0], g.LMin, g.LMax, g.LIndex, g.LCount, 0);
				g.RIndex = -1;
				nodes.push_back(g);
				m_LeafCount = 1;
			}
			else
			{
				std::vector<uint32_t> queue;     // build-node indices of inner nodes, in GPU order
				queue.push_back(0);
				for (size_t q = 0; q < queue.size(); ++q)
				{
					const BuildNode& b = bn[queue[q]];
					for (uint32_t c = 0; c < 2; ++c)
						if (bn[b.Left + c].Count == 0)
							queue.push_back(b.Left + c);
				}
				std::vector<uint32_t> gpuIndex(bn.size(), 0);
				for (uint32_t q = 0; q < queue.size(); ++q)
					gpuIndex[queue[q]] = q;

				nodes.resize(queue.size());
				for (uint32_t q = 0; q < queue.size(); ++q)
				{
					const BuildNode& b = bn[queue[q]];
					const BuildNode& l = bn[b.Left];
					const BuildNode& r = bn[b.Left + 1];
					RTBVHNode& g = nodes[q];
					fillChild(l, g.LMin, g.LMax, g.LIndex, g.LCount, gpuIndex[b.Left]);
					fillChild(r, g.RMin, g.RMax, g.RIndex, g.RCount, gpuIndex[b.Left + 1]);
					m_LeafCount += (l.Count > 0) + (r.Count > 0);
				}
			}
		}

		std::vector<XMFLOAT4> triAlbedo(tris.size());
		for (size_t i = 0; i < builder.m_Index.size(); ++i)
		{
			const BuildTri& t = tris[builder.m_Index[i]];
			triAlbedo[i] = { t.Albedo.x, t.Albedo.y, t.Albedo.z, 1.0f };
			RTTriangle& g = gpuTris[i];
			g.V0 = { t.V0.x, t.V0.y, t.V0.z, 0.0f };
			g.E1 = { t.V1.x - t.V0.x, t.V1.y - t.V0.y, t.V1.z - t.V0.z, 0.0f };
			g.E2 = { t.V2.x - t.V0.x, t.V2.y - t.V0.y, t.V2.z - t.V0.z, 0.0f };
		}

		std::vector<RTQNode> qnodes;
		qnodes.reserve(nodes.size());
		for (const RTBVHNode& n : nodes)
			qnodes.push_back(EncodeQNode(n));

		bool ok = CreateStructured(device, qnodes, m_NodeBuffer, m_NodeSRV) &&
				  CreateStructured(device, triAlbedo, m_TriAlbedoBuffer, m_TriAlbedoSRV) &&
				  CreateStructured(device, gpuTris, m_TriBuffer, m_TriSRV);
		if (!ok)
		{
			RTLog("RT shadows: failed to create BVH buffers.");
			m_NodeBuffer.Reset(); m_NodeSRV.Reset();
			m_TriBuffer.Reset(); m_TriSRV.Reset();
			return;
		}

		m_NodeCount = static_cast<uint32_t>(nodes.size());
		m_TriCount = static_cast<uint32_t>(gpuTris.size());

		{
			Bounds root;
			if (nodes[0].LIndex >= 0) { root.Grow(nodes[0].LMin); root.Grow(nodes[0].LMax); }
			if (nodes[0].RIndex >= 0) { root.Grow(nodes[0].RMin); root.Grow(nodes[0].RMax); }
			m_RootMin = root.Min;
			m_RootMax = root.Max;
		}
		m_CpuNodes = std::move(nodes);
		m_CpuTris = std::move(gpuTris);
		++m_BVHVersion;
		m_MaxDepth = builder.MaxDepth;

		auto end = std::chrono::high_resolution_clock::now();
		m_BuildMs = std::chrono::duration<float, std::milli>(end - start).count();

		RTLog("RT shadows BVH: " + std::to_string(m_TriCount) + " tris, " +
			std::to_string(m_NodeCount) + " nodes, depth " + std::to_string(m_MaxDepth) +
			", built in " + std::to_string(m_BuildMs) + " ms");
	}

	void RayTracedShadowPass::Draw(Graphics* gfx, Scene& scene, const GBufferSRV& gbuffer, XMFLOAT3 lightDir)
	{
		if (!m_Enabled || !m_MaskUAV)
		{
			m_HistoryValid = false; // camera may move while disabled
			return;
		}

		if (m_NeedsRebuild || m_LastScene != &scene)
			BuildAccel(scene, gfx->GetDevice());

		if (m_NodeCount == 0)
			return;

		ID3D11DeviceContext* context = gfx->GetDeviceContext();

		// Unbind the mask from the pixel shader before writing it (lighting pass reads it at t18).
		ID3D11ShaderResourceView* nullPS[1] = { nullptr };
		context->PSSetShaderResources(18, 1, nullPS);

		// ---- Temporal reuse bookkeeping ----
		// Swap: write into [cur], read last frame's result from [prev].
		const int prev = m_Current;
		const int cur = 1 - m_Current;
		m_Current = cur;
		m_MaskTexture = m_MaskTex[cur];
		m_MaskSRV = m_MaskSRVs[cur];
		m_MaskUAV = m_MaskUAVs[cur];

		const XMMATRIX viewProj = gfx->camera.GetViewMatrix() * gfx->camera.GetProjectionMatrix();
		const XMFLOAT3 camPos = gfx->camera.GetPositionFloat3();

		// History is only usable if nothing that changes the answer has changed.
		auto differs = [](XMFLOAT3 a, XMFLOAT3 b) { return std::fabs(a.x - b.x) > 1e-5f || std::fabs(a.y - b.y) > 1e-5f || std::fabs(a.z - b.z) > 1e-5f; };
		if (differs(lightDir, m_PrevLightDir) || m_PrevBias != m_NormalBias || m_DebugMode != 0)
			m_HistoryValid = false;
		const bool useHistory = m_Temporal && m_HistoryValid;

		m_CB.data.Width = m_MaskWidth;
		m_CB.data.Height = m_MaskHeight;
		m_CB.data.NormalBias = m_NormalBias;
		m_CB.data.ConeAngle = XMConvertToRadians(std::max(0.0f, m_ConeAngleDegrees));
		m_CB.data.LightDir = lightDir;
		m_CB.data.FrameIndex = m_FrameIndex++;
		m_CB.data.SamplesPerPixel = static_cast<uint32_t>(std::clamp(m_SamplesPerPixel, 1, 16));
		m_CB.data.NodeCount = m_NodeCount;
		m_CB.data.MaxDistance = m_MaxDistance;
		m_CB.data.Downscale = std::max(1u, m_Downscale);
		m_CB.data.DebugMode = static_cast<uint32_t>(m_DebugMode);
		m_CB.data.MaxSteps = static_cast<uint32_t>(std::max(16, m_MaxSteps));
		m_CB.data.HeatScale = std::max(1.0f, m_HeatScale);
		m_CB.data.TemporalMode = m_Temporal ? 1u : 0u;
		m_CB.data.PrevCamPos = m_PrevCamPos;
		m_CB.data.HistoryValid = useHistory ? 1u : 0u;
		m_CB.data.CamPos = camPos;
		{
			static const uint32_t order[4] = { 0, 3, 1, 2 }; // diagonal first, spreads samples
			m_CB.data.Phase = order[m_FrameIndex & 3u];
		}
		m_CB.data.PrevViewProj = XMMatrixTranspose(m_PrevViewProj);
		m_CB.data.TemporalAlpha = std::clamp(m_TemporalAlpha, 0.01f, 1.0f);
		m_CB.data.DistTolerance = std::max(0.0f, m_DistTolerance);
		m_CB.data.Pad1 = 0.0f;
		m_CB.data.Pad2 = 0.0f;
		m_CB.ApplyChanges();
		m_TracedFraction = useHistory ? 25u : 100u;

		if (m_ProbeRequested)
		{
			m_ProbeRequested = false;
			ProbeCentrePixel(context, gbuffer, lightDir);
		}

		context->CSSetShader(m_ShadowCS.GetShader(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, m_CB.GetAddressOf());

		ID3D11ShaderResourceView* srvs[] =
		{
			m_NodeSRV.Get(),            // t0
			m_TriSRV.Get(),             // t1
			gbuffer.m_position,         // t2
			gbuffer.m_normal,           // t3
			m_MaskSRVs[prev].Get(),     // t4 previous visibility
			m_DistSRVs[prev].Get()      // t5 previous camera distance
		};
		context->CSSetShaderResources(0, 6, srvs);

		UINT initialCounts[2] = { UINT(-1), UINT(-1) };
		UINT initialCount = UINT(-1);
		ID3D11UnorderedAccessView* uavs[2] = { m_MaskUAVs[cur].Get(), m_DistUAVs[cur].Get() };
		context->CSSetUnorderedAccessViews(0, 2, uavs, initialCounts);

		ReadTimers(context);
		const bool timing = m_TimerDisjoint[m_TimerIndex] != nullptr;
		if (timing)
		{
			context->Begin(m_TimerDisjoint[m_TimerIndex].Get());
			context->End(m_TimerStart[m_TimerIndex].Get());
		}

		context->Dispatch((m_MaskWidth + 7) / 8, (m_MaskHeight + 7) / 8, 1);

		if (timing)
		{
			context->End(m_TimerEnd[m_TimerIndex].Get());
			context->End(m_TimerDisjoint[m_TimerIndex].Get());
			m_TimerIssued[m_TimerIndex] = true;
			m_TimerIndex = (m_TimerIndex + 1) % TIMER_FRAMES;
		}

		// Every ~2 seconds, write what the pass is doing to RTShadowDebug.txt.
		if (m_AutoDump && (m_DumpCounter++ % 120) == 0)
			WriteDebugDump(context, gbuffer, lightDir);

		ID3D11UnorderedAccessView* nullUAV[2] = { nullptr, nullptr };
		ID3D11ShaderResourceView* nullSRVs[6] = {};
		context->CSSetUnorderedAccessViews(0, 2, nullUAV, initialCounts);
		context->CSSetShaderResources(0, 6, nullSRVs);
		context->CSSetShader(nullptr, nullptr, 0);

		// This frame becomes next frame's history.
		m_PrevViewProj = viewProj;
		m_PrevCamPos = camPos;
		m_PrevLightDir = lightDir;
		m_PrevBias = m_NormalBias;
		m_HistoryValid = true;
	}

	void RayTracedShadowPass::Draw(Graphics* gfx)
	{
	}

	void RayTracedShadowPass::WriteDebugDump(ID3D11DeviceContext* context, const GBufferSRV& gbuffer, XMFLOAT3 lightDir)
	{
		// Make sure the mask isn't still bound as a UAV (it was unbound after the dispatch).
		ProbeCentrePixel(context, gbuffer, lightDir);

		// Read back the whole GPU mask: centre value + how much of the frame is lit.
		std::string maskInfo = "mask readback failed";
		std::vector<float> maskValues;
		uint32_t maskW = 0, maskH = 0;
		if (m_MaskTexture)
		{
			D3D11_TEXTURE2D_DESC d = {};
			m_MaskTexture->GetDesc(&d);
			d.Usage = D3D11_USAGE_STAGING;
			d.BindFlags = 0;
			d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			d.MiscFlags = 0;
			Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
			if (SUCCEEDED(m_Device->CreateTexture2D(&d, nullptr, staging.GetAddressOf())))
			{
				context->CopyResource(staging.Get(), m_MaskTexture.Get());
				D3D11_MAPPED_SUBRESOURCE m = {};
				if (SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
				{
					uint64_t lit = 0, total = 0;
					float centre = -1.0f;
					// The CPU probe reads full-res pixel (W/2, H/2); the mask texel for it is that / downscale.
					uint32_t cx = (static_cast<uint32_t>(Graphics::windowWidth) / 2) / std::max(1u, m_Downscale);
					uint32_t cy = (static_cast<uint32_t>(Graphics::windowHeight) / 2) / std::max(1u, m_Downscale);
					for (uint32_t y = 0; y < d.Height; ++y)
					{
						const uint16_t* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + y * m.RowPitch);
						for (uint32_t x = 0; x < d.Width; ++x)
						{
							float v = HalfToFloat(row[x]);
							maskValues.push_back(v);
							lit += v > 0.5f;
							++total;
							if (x == cx && y == cy) centre = v;
						}
					}
					context->Unmap(staging.Get(), 0);
					maskW = d.Width; maskH = d.Height;
					char b[256];
					snprintf(b, sizeof(b), "GPU mask: centre texel (%u,%u) = %.3f   lit texels %.1f%% of %llu",
						cx, cy, centre, total ? 100.0 * lit / total : 0.0, (unsigned long long)total);
					maskInfo = b;
				}
			}
		}

		// ---- CPU vs GPU over a 64x36 grid of the real G-buffer ----
		std::string gridInfo = "grid compare skipped";
		auto readWhole = [&](ID3D11ShaderResourceView* srv, std::vector<uint8_t>& out, uint32_t& w, uint32_t& h, uint32_t& pitch, DXGI_FORMAT& fmt) -> bool
			{
				if (!srv) return false;
				Microsoft::WRL::ComPtr<ID3D11Resource> res; srv->GetResource(res.GetAddressOf());
				Microsoft::WRL::ComPtr<ID3D11Texture2D> tex; if (FAILED(res.As(&tex))) return false;
				D3D11_TEXTURE2D_DESC d = {}; tex->GetDesc(&d);
				fmt = d.Format; w = d.Width; h = d.Height;
				d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
				Microsoft::WRL::ComPtr<ID3D11Texture2D> st; if (FAILED(m_Device->CreateTexture2D(&d, nullptr, st.GetAddressOf()))) return false;
				context->CopyResource(st.Get(), tex.Get());
				D3D11_MAPPED_SUBRESOURCE m = {}; if (FAILED(context->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
				pitch = m.RowPitch;
				out.assign(static_cast<uint8_t*>(m.pData), static_cast<uint8_t*>(m.pData) + size_t(m.RowPitch) * h);
				context->Unmap(st.Get(), 0);
				return true;
			};
		std::vector<uint8_t> posBytes, nrmBytes;
		uint32_t pw = 0, ph = 0, pp = 0, nw = 0, nh = 0, np = 0;
		DXGI_FORMAT pf = DXGI_FORMAT_UNKNOWN, nf = DXGI_FORMAT_UNKNOWN;
		if (!maskValues.empty() &&
			readWhole(gbuffer.m_position, posBytes, pw, ph, pp, pf) &&
			readWhole(gbuffer.m_normal, nrmBytes, nw, nh, np, nf) &&
			pf == DXGI_FORMAT_R32G32B32A32_FLOAT && nf == DXGI_FORMAT_R16G16B16A16_FLOAT)
		{
			XMFLOAT3 L; XMStoreFloat3(&L, XMVector3Normalize(XMVectorNegate(XMLoadFloat3(&lightDir))));
			const XMFLOAT3 Lup = { 0.0f, 1.0f, 0.0f };
			uint32_t samples = 0, sky = 0, backface = 0, agree = 0, gpuLit = 0, cpuLit = 0, cpuLitOverhead = 0;
			uint32_t gpuLitCpuHit = 0, gpuDarkCpuMiss = 0;
			const uint32_t ds = std::max(1u, m_Downscale);
			for (uint32_t gy = 0; gy < 36; ++gy)
				for (uint32_t gx = 0; gx < 64; ++gx)
				{
					// sample on mask texel centres so CPU and GPU look at the same full-res pixel
					uint32_t mx = (gx * maskW) / 64 + maskW / 128, my = (gy * maskH) / 36 + maskH / 72;
					if (mx >= maskW || my >= maskH) continue;
					uint32_t px = mx * ds, py = my * ds;
					if (px >= pw || py >= ph) continue;
					const float* pf4 = reinterpret_cast<const float*>(posBytes.data() + size_t(py) * pp) + px * 4;
					const uint16_t* nh4 = reinterpret_cast<const uint16_t*>(nrmBytes.data() + size_t(py) * np) + px * 4;
					XMFLOAT3 P = { pf4[0], pf4[1], pf4[2] };
					++samples;
					if (P.x == 0.0f && P.y == 0.0f && P.z == 0.0f) { ++sky; continue; }
					XMFLOAT3 N = { HalfToFloat(nh4[0]), HalfToFloat(nh4[1]), HalfToFloat(nh4[2]) };
					XMStoreFloat3(&N, XMVector3Normalize(XMLoadFloat3(&N)));
					float g = maskValues[size_t(my) * maskW + mx];
					bool gLit = g > 0.5f;
					gpuLit += gLit;

					// overhead-sun reference (same origin rule)
					if (Dot3(N, Lup) > 0.0f)
					{
						XMFLOAT3 o2 = { P.x + N.x * m_NormalBias, P.y + N.y * m_NormalBias + 0.5f * m_NormalBias, P.z + N.z * m_NormalBias };
						cpuLitOverhead += !CpuAnyHit(m_CpuNodes, m_CpuTris, o2, Lup, m_MaxDistance).Hit;
					}

					if (Dot3(N, L) <= 0.0f) { ++backface; agree += !gLit; continue; }
					XMFLOAT3 o = { P.x + N.x * m_NormalBias + L.x * m_NormalBias * 0.5f,
								   P.y + N.y * m_NormalBias + L.y * m_NormalBias * 0.5f,
								   P.z + N.z * m_NormalBias + L.z * m_NormalBias * 0.5f };
					bool cLit = !CpuAnyHit(m_CpuNodes, m_CpuTris, o, L, m_MaxDistance).Hit;
					cpuLit += cLit;
					agree += (cLit == gLit);
					gpuLitCpuHit += (gLit && !cLit);
					gpuDarkCpuMiss += (!gLit && cLit);
				}
			const uint32_t geo = samples - sky;
			char b[640];
			snprintf(b, sizeof(b),
				"Grid compare (%u samples, %u sky, %u facing away from sun):\n"
				"  GPU lit %u   CPU lit %u   agree %u / %u   [GPU lit but CPU blocked: %u   GPU dark but CPU lit: %u]\n"
				"  With the sun straight overhead the CPU says %u of %u geometry samples would be lit",
				samples, sky, backface, gpuLit, cpuLit, agree, geo, gpuLitCpuHit, gpuDarkCpuMiss, cpuLitOverhead, geo);
			gridInfo = b;
		}
		else
		{
			char b[160];
			snprintf(b, sizeof(b), "grid compare skipped (formats pos %d nrm %d, mask %zu)", (int)pf, (int)nf, maskValues.size());
			gridInfo = b;
		}

		std::time_t now = std::time(nullptr);
		char when[64];
		std::tm localTm = {};
		localtime_s(&localTm, &now);
		std::strftime(when, sizeof(when), "%H:%M:%S", &localTm);

		char head[512];
		snprintf(head, sizeof(head),
			"time %s  frame %u\n"
			"lightDir passed to pass (Direction): (%.3f, %.3f, %.3f)\n"
			"settings: enabled %d  downscale %u  normalBias %.3f  cone %.3f deg  spp %d  maxDist %.1f  maxSteps %d  debugView %d  includeMoving %d\n"
			"BVH: %u tris  %u nodes  depth %u  bounds (%.1f %.1f %.1f) -> (%.1f %.1f %.1f)\n"
			"window %d x %d   mask %u x %u\n",
			when, m_FrameIndex, lightDir.x, lightDir.y, lightDir.z,
			(int)m_Enabled, m_Downscale, m_NormalBias, m_ConeAngleDegrees, m_SamplesPerPixel, m_MaxDistance, m_MaxSteps, m_DebugMode, (int)m_IncludeDynamic,
			m_TriCount, m_NodeCount, m_MaxDepth, m_RootMin.x, m_RootMin.y, m_RootMin.z, m_RootMax.x, m_RootMax.y, m_RootMax.z,
			Graphics::windowWidth, Graphics::windowHeight, m_MaskWidth, m_MaskHeight);

		std::error_code ec;
		std::filesystem::path path = std::filesystem::absolute("RTShadowDebug.txt", ec);
		m_DumpPath = path.string();
		FILE* f = nullptr;
		if (fopen_s(&f, m_DumpPath.c_str(), "w") == 0 && f)
		{
			std::fprintf(f, "%s%s\n%s\n\nCPU probe of centre pixel:\n%s\n\nBVH contents:\n%s", head, maskInfo.c_str(), gridInfo.c_str(), m_ProbeText.c_str(), m_BuildLog.c_str());
			std::fclose(f);
		}
	}

	void RayTracedShadowPass::ProbeCentrePixel(ID3D11DeviceContext* context, const GBufferSRV& gbuffer, XMFLOAT3 lightDir)
	{
		// Copy the centre G-buffer pixel (position + normal) to the CPU and trace the
		// same shadow ray the shader would, reporting what happened.
		auto readPixel = [&](ID3D11ShaderResourceView* srv, std::vector<uint8_t>& out, DXGI_FORMAT& fmt) -> bool
			{
				if (!srv) return false;
				Microsoft::WRL::ComPtr<ID3D11Resource> res;
				srv->GetResource(res.GetAddressOf());
				Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
				if (FAILED(res.As(&tex))) return false;
				D3D11_TEXTURE2D_DESC d = {};
				tex->GetDesc(&d);
				fmt = d.Format;

				D3D11_TEXTURE2D_DESC sd = {};
				sd.Width = 1; sd.Height = 1; sd.MipLevels = 1; sd.ArraySize = 1;
				sd.Format = d.Format; sd.SampleDesc.Count = 1;
				sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
				if (FAILED(m_Device->CreateTexture2D(&sd, nullptr, staging.GetAddressOf()))) return false;

				D3D11_BOX box = { d.Width / 2, d.Height / 2, 0, d.Width / 2 + 1, d.Height / 2 + 1, 1 };
				context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex.Get(), 0, &box);
				D3D11_MAPPED_SUBRESOURCE m = {};
				if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
				out.assign(static_cast<uint8_t*>(m.pData), static_cast<uint8_t*>(m.pData) + 16);
				context->Unmap(staging.Get(), 0);
				return true;
			};
		auto toFloat3 = [](const std::vector<uint8_t>& px, DXGI_FORMAT fmt) -> XMFLOAT3
			{
				if (fmt == DXGI_FORMAT_R32G32B32A32_FLOAT)
				{
					const float* f = reinterpret_cast<const float*>(px.data());
					return { f[0], f[1], f[2] };
				}
				const uint16_t* h = reinterpret_cast<const uint16_t*>(px.data()); // R16G16B16A16_FLOAT
				return { HalfToFloat(h[0]), HalfToFloat(h[1]), HalfToFloat(h[2]) };
			};

		std::vector<uint8_t> pPix, nPix;
		DXGI_FORMAT pFmt = DXGI_FORMAT_UNKNOWN, nFmt = DXGI_FORMAT_UNKNOWN;
		if (!readPixel(gbuffer.m_position, pPix, pFmt) || !readPixel(gbuffer.m_normal, nPix, nFmt))
		{
			m_ProbeText = "Probe failed: could not read the G-buffer.";
			return;
		}
		XMFLOAT3 P = toFloat3(pPix, pFmt);
		XMFLOAT3 N = toFloat3(nPix, nFmt);
		XMStoreFloat3(&N, XMVector3Normalize(XMLoadFloat3(&N)));
		XMFLOAT3 L;
		XMStoreFloat3(&L, XMVector3Normalize(XMVectorNegate(XMLoadFloat3(&lightDir))));

		bool insideRoot = P.x >= m_RootMin.x && P.x <= m_RootMax.x && P.y >= m_RootMin.y && P.y <= m_RootMax.y && P.z >= m_RootMin.z && P.z <= m_RootMax.z;
		float NoL = Dot3(N, L);
		XMFLOAT3 o = { P.x + N.x * m_NormalBias + L.x * m_NormalBias * 0.5f,
					   P.y + N.y * m_NormalBias + L.y * m_NormalBias * 0.5f,
					   P.z + N.z * m_NormalBias + L.z * m_NormalBias * 0.5f };

		CpuTraceResult toSun = CpuAnyHit(m_CpuNodes, m_CpuTris, o, L, m_MaxDistance);
		// Also trace straight up: under a roof this must hit.
		CpuTraceResult up = CpuAnyHit(m_CpuNodes, m_CpuTris, o, XMFLOAT3(0, 1, 0), m_MaxDistance);

		char buf[1024];
		snprintf(buf, sizeof(buf),
			"Centre pixel: P (%.2f, %.2f, %.2f)  N (%.2f, %.2f, %.2f)\n"
			"Inside BVH bounds: %s   N.L = %.3f%s\n"
			"Ray to sun: %s%s  steps %u  tri tests %u  stack %u\n"
			"Ray straight up: %s%s  steps %u  tri tests %u",
			P.x, P.y, P.z, N.x, N.y, N.z,
			insideRoot ? "yes" : "NO (BVH is somewhere else!)", NoL, NoL <= 0.0f ? " (faces away, shader skips the ray)" : "",
			toSun.Hit ? "HIT at t = " : "miss", toSun.Hit ? std::to_string(toSun.T).c_str() : "", toSun.Steps, toSun.TriTests, toSun.MaxStack,
			up.Hit ? "HIT at t = " : "miss", up.Hit ? std::to_string(up.T).c_str() : "", up.Steps, up.TriTests);
		m_ProbeText = buf;
	}

	void RayTracedShadowPass::ImGuiPass()
	{
		ImGui::Begin("Ray Traced Shadows");
		ImGui::Checkbox("Enabled (off = shadow map)", &m_Enabled);
		ImGui::Text("GPU: %.2f ms (avg %.2f ms)   tracing %u%% of pixels", m_GpuMs, m_GpuMsAvg, m_TracedFraction);
		if (ImGui::Checkbox("Temporal reuse (trace 1/4 of pixels per frame)", &m_Temporal))
			m_HistoryValid = false;
		if (m_Temporal)
		{
			ImGui::DragFloat("History reject tolerance", &m_DistTolerance, 0.001f, 0.0f, 0.2f);
			ImGui::DragFloat("Soft shadow blend (new sample weight)", &m_TemporalAlpha, 0.01f, 0.01f, 1.0f);
		}

		bool halfRes = m_Downscale == 2;
		if (ImGui::Checkbox("Half resolution", &halfRes))
		{
			m_Downscale = halfRes ? 2 : 1;
			CreateMask(m_Device);
		}

		ImGui::DragFloat("Normal bias", &m_NormalBias, 0.005f, 0.0f, 2.0f);
		ImGui::DragFloat("Sun cone angle (deg)", &m_ConeAngleDegrees, 0.05f, 0.0f, 10.0f);
		ImGui::SliderInt("Rays per pixel", &m_SamplesPerPixel, 1, 16);
		ImGui::DragFloat("Max ray distance", &m_MaxDistance, 1.0f, 1.0f, 100000.0f);
		ImGui::SliderInt("Max steps per ray", &m_MaxSteps, 64, 16384);

		ImGui::Separator();
		const char* modes[] = { "Shadows", "Debug: traversal cost (red = expensive)", "Debug: raw hits (black = blocked, ignores N.L)" };
		ImGui::Combo("View", &m_DebugMode, modes, 3);
		if (m_DebugMode == 1)
			ImGui::DragFloat("Heat scale (steps for full red)", &m_HeatScale, 4.0f, 8.0f, 16384.0f);
		if (m_DebugMode != 0)
			ImGui::TextDisabled("(debug views replace the shadow mask, so the scene lighting looks wrong)");
		ImGui::Checkbox("Write RTShadowDebug.txt every 2 s", &m_AutoDump);
		if (!m_DumpPath.empty())
			ImGui::TextDisabled("%s", m_DumpPath.c_str());
		if (ImGui::Button("Probe centre pixel (CPU trace)"))
			m_ProbeRequested = true;
		if (!m_ProbeText.empty())
			ImGui::TextUnformatted(m_ProbeText.c_str());
		ImGui::Text("BVH bounds: (%.1f, %.1f, %.1f) -> (%.1f, %.1f, %.1f)",
			m_RootMin.x, m_RootMin.y, m_RootMin.z, m_RootMax.x, m_RootMax.y, m_RootMax.z);

		ImGui::Separator();
		ImGui::Text("BVH: %u tris, %u nodes (2 boxes each), %u leaves, depth %u", m_TriCount, m_NodeCount, m_LeafCount, m_MaxDepth);
		if (m_MaxDepth > 48)
			ImGui::TextColored(ImVec4(1, 0.6f, 0.2f, 1), "Depth > 48 (shader stack): some occluders may be missed");
		if (ImGui::Checkbox("Include moving objects (physics / camera-attached)", &m_IncludeDynamic))
			m_NeedsRebuild = true;
		if (!m_BuildLog.empty())
			ImGui::TextUnformatted(m_BuildLog.c_str());
		ImGui::Text("Last build: %.1f ms   Mask: %u x %u", m_BuildMs, m_MaskWidth, m_MaskHeight);
		ImGui::SliderInt("Max tris per leaf", &m_MaxLeafTris, 1, 16);
		if (ImGui::Button("Rebuild BVH (after moving static objects)"))
			m_NeedsRebuild = true;

		if (m_MaskSRV)
		{
			float w = 256.0f;
			float h = w * (m_MaskHeight / static_cast<float>(std::max(1u, m_MaskWidth)));
			ImGui::Image((ImTextureID)m_MaskSRV.Get(), ImVec2(w, h));
		}
		ImGui::End();
	}

	std::vector<ID3D11ShaderResourceView*> RayTracedShadowPass::GetSRVRenderTarget()
	{
		return { m_MaskSRV.Get() };
	}
}
