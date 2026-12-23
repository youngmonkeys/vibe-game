#pragma once

namespace vibe::shaders3d {

inline constexpr const char* kMeshVertexGlsl = R"GLSL(#version 300 es
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
uniform mat4 uMvp;
uniform mat4 uModel;
out vec3 vNormal;
out vec2 vUv;
void main() {
    vec4 position = uMvp * vec4(aPosition, 1.0);
    position.y = -position.y;
    position.z = position.z * 2.0 - position.w;
    gl_Position = position;
    vNormal = (uModel * vec4(aNormal, 0.0)).xyz;
    vUv = aUv;
}
)GLSL";

inline constexpr const char* kMeshFragmentGlsl = R"GLSL(#version 300 es
precision highp float;
in vec3 vNormal;
in vec2 vUv;
uniform sampler2D uTexture;
uniform vec4 uColor;
uniform vec4 uLightDirection;
uniform vec4 uLightColor;
uniform vec4 uAmbient;
out vec4 fragColor;
void main() {
    vec4 base = texture(uTexture, vUv) * uColor;
    vec3 n = normalize(vNormal);
    float diffuse = max(dot(n, -normalize(uLightDirection.xyz)), 0.0);
    vec3 lit = base.rgb * (uAmbient.rgb + uLightColor.rgb * diffuse);
    fragColor = vec4(lit, base.a);
}
)GLSL";

inline constexpr const char* kParticleVertexGlsl = R"GLSL(#version 300 es
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aColor;
uniform mat4 uViewProjection;
out vec2 vUv;
out vec4 vColor;
void main() {
    vec4 position = uViewProjection * vec4(aPosition, 1.0);
    position.y = -position.y;
    position.z = position.z * 2.0 - position.w;
    gl_Position = position;
    vUv = aUv;
    vColor = aColor;
}
)GLSL";

inline constexpr const char* kParticleFragmentGlsl = R"GLSL(#version 300 es
precision mediump float;
in vec2 vUv;
in vec4 vColor;
uniform sampler2D uTexture;
out vec4 fragColor;
void main() {
    fragColor = texture(uTexture, vUv) * vColor;
}
)GLSL";

} // namespace vibe::shaders3d
