#pragma once

#include <cstddef>
#include <cstdint>

namespace vibe::shaders3d {

inline constexpr const char* kMsl = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VertexIn {
    float3 position [[attribute(0)]];
    float3 normal [[attribute(1)]];
    float2 uv [[attribute(2)]];
};

struct VertexOut {
    float4 position [[position]];
    float3 normal;
    float2 uv;
};

struct VertexUniforms {
    float4x4 mvp;
    float4x4 model;
};

struct FragmentUniforms {
    float4 color;
    float4 lightDirection;
    float4 lightColor;
    float4 ambient;
};

vertex VertexOut vmain(VertexIn in [[stage_in]], constant VertexUniforms& u [[buffer(0)]]) {
    VertexOut out;
    out.position = u.mvp * float4(in.position, 1.0);
    out.normal = (u.model * float4(in.normal, 0.0)).xyz;
    out.uv = in.uv;
    return out;
}

fragment float4 fmain(VertexOut in [[stage_in]], constant FragmentUniforms& u [[buffer(0)]],
                      texture2d<float> baseTexture [[texture(0)]], sampler baseSampler [[sampler(0)]]) {
    float4 base = baseTexture.sample(baseSampler, in.uv) * u.color;
    float3 n = normalize(in.normal);
    float diffuse = max(dot(n, -normalize(u.lightDirection.xyz)), 0.0);
    float3 lit = base.rgb * (u.ambient.rgb + u.lightColor.rgb * diffuse);
    return float4(lit, base.a);
}
)MSL";

inline constexpr const char* kParticleMsl = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct ParticleIn {
    float3 position [[attribute(0)]];
    float2 uv [[attribute(1)]];
    float4 color [[attribute(2)]];
};

struct ParticleOut {
    float4 position [[position]];
    float2 uv;
    float4 color;
};

struct ParticleUniforms {
    float4x4 viewProjection;
};

vertex ParticleOut pvmain(ParticleIn in [[stage_in]], constant ParticleUniforms& u [[buffer(0)]]) {
    ParticleOut out;
    out.position = u.viewProjection * float4(in.position, 1.0);
    out.uv = in.uv;
    out.color = in.color;
    return out;
}

fragment float4 pfmain(ParticleOut in [[stage_in]], texture2d<float> particleTexture [[texture(0)]],
                       sampler particleSampler [[sampler(0)]]) {
    return particleTexture.sample(particleSampler, in.uv) * in.color;
}
)MSL";

inline const std::uint8_t* kVertexSpirv = nullptr;
inline constexpr std::size_t kVertexSpirvSize = 0;
inline const std::uint8_t* kFragmentSpirv = nullptr;
inline constexpr std::size_t kFragmentSpirvSize = 0;
inline const std::uint8_t* kVertexDxil = nullptr;
inline constexpr std::size_t kVertexDxilSize = 0;
inline const std::uint8_t* kFragmentDxil = nullptr;
inline constexpr std::size_t kFragmentDxilSize = 0;

} // namespace vibe::shaders3d
