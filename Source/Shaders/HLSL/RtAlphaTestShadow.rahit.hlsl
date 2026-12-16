// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#define MATERIAL_MAX_ALBEDO_LAYERS 0

#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#include "ShaderCommonHLSLFunc.hlsli"

#include "TurbWarp.hlsli"

struct HitAttributes
{
    float2 inBaryCoords;
};


#define ALPHA_THRESHOLD 0.5


[shader("anyhit")]
void main(inout ShPayloadShadow g_payloadShadow, in HitAttributes attribs)
{
	const int instId = (int)InstanceIndex();
	const int instCustomIndex = (int)InstanceID();
	const int localGeomIdx = (int)GeometryIndex();
	const int primIdx = (int)PrimitiveIndex();

	const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustomIndex, localGeomIdx)];

	const bool isGlass = (inst.flags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
	const bool glassCutout = (inst.flags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;

	/* Invisible entities share the glass pass-through; they never cut out or
	   tint. */
	if (isGlass && (inst.flags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u)
	{
		return;
	}

	const bool needsTexCoord =
		(!isGlass || glassCutout ||
		 inst.materials0A != MATERIAL_NO_TEXTURE ||
		 inst.materials0B != MATERIAL_NO_TEXTURE ||
		 inst.materials1A != MATERIAL_NO_TEXTURE);
	float2 texCoord = (float2)0.0;
	if (needsTexCoord)
	{
		const float3 baryCoords = float3(1.0f - attribs.inBaryCoords.x - attribs.inBaryCoords.y, attribs.inBaryCoords.x, attribs.inBaryCoords.y);
		texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustomIndex, primIdx, baryCoords));
	}

	if (!isGlass || glassCutout)
	{
		const float4 color = (inst.materials0A != MATERIAL_NO_TEXTURE)
			? (getTextureSampleLod(inst.materials0A, texCoord, 0.0) * inst.materialColors[0])
			: inst.materialColors[0];

		if ((inst.flags & GEOM_INST_FLAG_ALPHA_TRANSMISSION) != 0u)
		{
			uint h = (uint)InstanceID() * 73856093u ^ (uint)PrimitiveIndex() * 19349663u ^ globalUniform.frameId * 83492791u;
			h ^= h >> 13;
			h *= 1274126177u;
			h ^= h >> 16;

			if (float(h) * (1.0 / 4294967296.0) < 1.0 - color.a)
			{
				IgnoreHit();
				return;
			}
		}
		else if ((color.r + color.g + color.b) / 3 * color.a + color.a < ALPHA_THRESHOLD)
		{
			IgnoreHit();
			return;
		}
	}

	if (isGlass)
	{
		/* The light that crosses the pane is filtered by its diffuse colour,
		   bleached by the transparency the normal-map alpha carries: at 1 the
		   texture blocks nothing. The filter comes from the mip the hit
		   distance earns, so a far pane averages its texture instead of
		   aliasing it into the shadow. */
		const float hitDistance = RayTCurrent();
		const float tintLod = clamp(log2(max(hitDistance, 0.025) / 3.2), 0.0, 4.0);

		float3 tint = inst.materialColors[0].rgb;
		if (inst.materials0A != MATERIAL_NO_TEXTURE)
		{
			tint *= getTextureSampleLod(inst.materials0A, texCoord, tintLod).rgb;
		}

		const float thickness = max(inst.materialColors[2].y, 0.0);
		float transparency = 1.0;
		bool hasPerturbedNormal = false;
		float4 nrmSample = float4(128.0 / 255.0, 128.0 / 255.0, 1.0, 1.0);
		if (inst.materials0B != MATERIAL_NO_TEXTURE)
		{
			const float4 nrmTintSample = getTextureSampleLod(inst.materials0B, texCoord, tintLod);
			transparency = nrmTintSample.a;
			if (thickness > 0.0)
			{
				nrmSample = (tintLod > 0.0)
					? getTextureSampleLod(inst.materials0B, texCoord, 0.0)
					: nrmTintSample;
				hasPerturbedNormal =
					max(abs(nrmSample.x - (128.0 / 255.0)), abs(nrmSample.y - (128.0 / 255.0))) > 0.015;
			}
		}
		const float3 glassColor = inst.materialColors[1].xyz;
		float overlayTransmission = 1.0;
		if (inst.materials1A != MATERIAL_NO_TEXTURE)
		{
			overlayTransmission = 1.0 - saturate(getTextureSampleLod(
				inst.materials1A, texCoord, tintLod).a);
		}

		/* The light crossing the pane is filtered exactly as the transmitted view is:
		   transparency is how much passes, the diffuse colour times the glass colour is
		   the tint it is absorbed into. */
		g_payloadShadow.transmittance *= overlayTransmission * glassTransmissionFilter(tint, glassColor, transparency);

		/* Only thick normal-mapped panes bend shadow rays across segments; flat glass
		   (where refr2 == inDir) filters transmittance in place via IgnoreHit() in one TraceRay. */
		if (thickness > 0.0 && hasPerturbedNormal)
		{
			const ShTriangle tr = getTriangle(instId, instCustomIndex, localGeomIdx, primIdx);
			g_payloadShadow.isShadowed |= 2;
			const float3 geomNormal = safeNormalize(cross(
				getColumn(tr.positions, 1) - getColumn(tr.positions, 0),
				getColumn(tr.positions, 2) - getColumn(tr.positions, 0)));
			g_payloadShadow.glassNormal = geomNormal;
			g_payloadShadow.glassDistance = hitDistance;
			g_payloadShadow.glassParams = float4(tr.materialColors[2].x, thickness, 0.0, 0.0);
			const float3 inDir = WorldRayDirection();
			float3 mapped = (nrmSample.xyz * 255.0 - 128.0) / 127.0;
			mapped.z = max(mapped.z, 0.01);
			const float3 bitangent = cross(geomNormal, tr.tangent.xyz) * tr.tangent.w;
			float3 microN = safeNormalize(tr.tangent.xyz * mapped.x + bitangent * mapped.y + geomNormal * mapped.z);

			if (dot(microN, inDir) > 0.0)
			{
				microN = -microN;
			}

			const float3 exitN = dot(geomNormal, inDir) > 0.0 ? -geomNormal : geomNormal;
			const float ior = tr.materialColors[2].x > 0.0 ? clamp(tr.materialColors[2].x, 1.0, 5.0)
			                                               : max(globalUniform.indexOfRefractionGlass, 1.0);
			const float3 refr1 = refract(inDir, microN, 1.0 / ior);
			const float3 refr2 = refract(refr1, exitN, ior);

			if (dot(refr1, refr1) > 0.0 && dot(refr2, refr2) > 0.0)
			{
				g_payloadShadow.glassDirection = refr2;
			}
		}
		else
		{
			IgnoreHit();
		}
	}
}
