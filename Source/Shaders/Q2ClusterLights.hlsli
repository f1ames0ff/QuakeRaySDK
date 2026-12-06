// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

// HLSL cluster sky-visibility helper. Declares no resource: consumes `q2ClusterSkyVis`
// declared in ShaderCommonHLSLFunc.hlsli under #ifdef DESC_SET_LIGHT_SOURCES.

#ifndef Q2_CLUSTER_LIGHTS_HLSLI_
#define Q2_CLUSTER_LIGHTS_HLSLI_

/* Per-cluster sky visibility of the host (Q2RTX's sky_visibility): bit c of the table is
   1 when a sun ray from cluster c can still reach the sky, which is the union of the PVS
   of every cluster that holds a sky surface. A cluster the host never classified - the
   solid cluster 0, or one past the table - keeps its sun ray, as Q2RTX keeps it for an
   invalid cluster. */
bool q2ClusterSeesSky(const uint cluster)
{
    if (cluster >= uint(Q2_MAX_CLUSTERS))
    {
        return true;
    }

    return (q2ClusterSkyVis[cluster >> 5] & (1u << (cluster & 31u))) != 0u;
}

#endif // Q2_CLUSTER_LIGHTS_HLSLI_
