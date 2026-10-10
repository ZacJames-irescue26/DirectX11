#pragma once
#include "Surfel.h"
#include "../Game/GameObject.h"
#include "src/Acceleration/Octree/Octree.h"
#include <unordered_map>
#include <cmath>
namespace Engine
{
	/*class SurfelGenerator
	{
	public:

		SurfelGenerator(ID3D11Device* device, ID3D11DeviceContext* devicecontext, Octree* octree,  std::vector<GameObject>& Meshes);
		SurfelGenerator(ID3D11Device* device, ID3D11DeviceContext* devicecontext, const std::string& filename);
		~SurfelGenerator();
		void SaveToFile(const std::string& filename);
		bool ReadSurfels(const std::string& filename);
		void GenerateSurfelsOnMesh(ID3D11Device* device, ID3D11DeviceContext* devicecontext, Octree* octree,  std::vector<GameObject>& Meshes);

		std::vector<Surfel*> GeneratedSurfels;
	private:
		
		int openfiletries = 0;
	};*/





	// Merges surfel candidates that are close, face the same way and have similar albedo.
	// Uses a spatial hash grid (cell size = MergeDistance) so it works for any scene size.
	// (The old version used an Octree with hardcoded bounds; any surfel outside those
	//  bounds was silently never inserted, so it could never be merged.)
	class SurfelBuilder
	{
	public:
		SurfelBuilder() = default;

		// Kept so old call sites still compile; the octree is no longer used.
		explicit SurfelBuilder(Engine::Octree&) {}

		uint32_t AddOrMerge(const Surfel& candidate)
		{
			const int64_t cx = Cell(candidate.position.x);
			const int64_t cy = Cell(candidate.position.y);
			const int64_t cz = Cell(candidate.position.z);

			for (int64_t dz = -1; dz <= 1; ++dz)
			for (int64_t dy = -1; dy <= 1; ++dy)
			for (int64_t dx = -1; dx <= 1; ++dx)
			{
				auto it = m_Grid.find(Key(cx + dx, cy + dy, cz + dz));
				if (it == m_Grid.end())
					continue;

				for (uint32_t index : it->second)
				{
					Surfel& existing = m_Surfels[index];
					if (AreSimilar(candidate, existing))
					{
						Merge(existing, candidate);
						return index;
					}
				}
			}

			uint32_t newIndex = static_cast<uint32_t>(m_Surfels.size());
			m_Surfels.push_back(candidate);
			m_Grid[Key(cx, cy, cz)].push_back(newIndex);
			return newIndex;
		}

		const std::vector<Surfel>& GetSurfels() const
		{
			return m_Surfels;
		}

		float MergeDistance = 0.20f;
		float NormalThreshold = 0.90f;
		float AlbedoThreshold = 0.35f;
		float MaxMergedArea = 0.125f; // ~ pi * MergeDistance^2: a surfel can't cover more than its merge disc

	private:
		std::vector<Surfel> m_Surfels;
		std::unordered_map<uint64_t, std::vector<uint32_t>> m_Grid;

		int64_t Cell(float v) const
		{
			return static_cast<int64_t>(std::floor(v / MergeDistance));
		}

		static uint64_t Key(int64_t x, int64_t y, int64_t z)
		{
			// 21 bits per axis (offset so negatives work): +-1M cells per axis.
			const int64_t o = 1 << 20;
			return (static_cast<uint64_t>((x + o) & 0x1FFFFF)) |
				(static_cast<uint64_t>((y + o) & 0x1FFFFF) << 21) |
				(static_cast<uint64_t>((z + o) & 0x1FFFFF) << 42);
		}

		bool AreSimilar(const Surfel& a, const Surfel& b) const
		{
			XMVECTOR pa = XMLoadFloat3(&a.position);
			XMVECTOR pb = XMLoadFloat3(&b.position);

			float distSq = XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(pa, pb)));
			if (distSq > MergeDistance * MergeDistance)
				return false;

			XMVECTOR na = XMVector3Normalize(XMLoadFloat3(&a.normal));
			XMVECTOR nb = XMVector3Normalize(XMLoadFloat3(&b.normal));
			if (XMVectorGetX(XMVector3Dot(na, nb)) < NormalThreshold)
				return false;

			XMVECTOR aa = XMLoadFloat4(&a.albedo);
			XMVECTOR ab = XMLoadFloat4(&b.albedo);
			if (XMVectorGetX(XMVector3Length(XMVectorSubtract(aa, ab))) > AlbedoThreshold)
				return false;

			return true;
		}

		void Merge(Surfel& dst, const Surfel& src)
		{
			float dstArea = std::max(dst.radius, 0.0001f);
			float srcArea = std::max(src.radius, 0.0001f);
			float totalArea = dstArea + srcArea;

			XMVECTOR dp = XMLoadFloat3(&dst.position);
			XMVECTOR sp = XMLoadFloat3(&src.position);
			XMVECTOR dn = XMLoadFloat3(&dst.normal);
			XMVECTOR sn = XMLoadFloat3(&src.normal);
			XMVECTOR da = XMLoadFloat4(&dst.albedo);
			XMVECTOR sa = XMLoadFloat4(&src.albedo);

			XMStoreFloat3(&dst.position, (dp * dstArea + sp * srcArea) / totalArea);
			XMStoreFloat3(&dst.normal, XMVector3Normalize(dn * dstArea + sn * srcArea));
			XMStoreFloat4(&dst.albedo, (da * dstArea + sa * srcArea) / totalArea);

			// The same surface is seen by many probes; summing every sighting would
			// over-count area, so cap it at the merge disc.
			dst.radius = std::min(totalArea, MaxMergedArea);
		}
	};


}


