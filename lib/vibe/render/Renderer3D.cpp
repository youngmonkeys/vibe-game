#include "vibe/render/Renderer3D.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <unordered_map>

#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_log.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_surface.h>

#include "vibe/sdl/Sdl.h"

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#if defined(VIBE_RENDER_3D) && !defined(__EMSCRIPTEN__)
#define VIBE_HAS_GPU_3D 1
#define VIBE_HAS_GL_3D 0
#include "vibe/render/Shaders3D.h"
#elif defined(VIBE_RENDER_3D) && defined(__EMSCRIPTEN__)
#define VIBE_HAS_GPU_3D 0
#define VIBE_HAS_GL_3D 1
#include <GLES3/gl3.h>
#include "vibe/render/ShadersGl3D.h"
#else
#define VIBE_HAS_GPU_3D 0
#define VIBE_HAS_GL_3D 0
#endif

namespace vibe {

namespace render3d {
#if VIBE_HAS_GL_3D
using GpuBuffer = unsigned int;
using GpuTexture = unsigned int;
#else
using GpuBuffer = SDL_GPUBuffer*;
using GpuTexture = SDL_GPUTexture*;
#endif
} // namespace render3d

using render3d::GpuBuffer;
using render3d::GpuTexture;

struct Model3D::Part {
    GpuBuffer vertexBuffer{};
    GpuBuffer indexBuffer{};
    GpuTexture texture{};
    unsigned int vertexArray = 0;
    bool ownsTexture = false;
    std::uint32_t indexCount = 0;
    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};

namespace {

void* g_liveDevice = nullptr;

struct VertexUniforms {
    float mvp[16];
    float model[16];
};

struct FragmentUniforms {
    float color[4];
    float lightDirection[4];
    float lightColor[4];
    float ambient[4];
};

struct ParticleVertex {
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    float u = 0.0f, v = 0.0f;
    std::uint8_t r = 255, g = 255, b = 255, a = 255;
};

struct ParticleBatch {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    ParticleBlend blend = ParticleBlend::Alpha;
};

struct DrawItem {
    const Model3D* model = nullptr;
    Mat4 world;
    float tint[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};

void toFloats(Color color, float out[4]) {
    out[0] = static_cast<float>(color.r) / 255.0f;
    out[1] = static_cast<float>(color.g) / 255.0f;
    out[2] = static_cast<float>(color.b) / 255.0f;
    out[3] = static_cast<float>(color.a) / 255.0f;
}

Vec3 normalize(Vec3 v) {
    const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return length > 0.0f ? v * (1.0f / length) : Vec3{0.0f, 1.0f, 0.0f};
}

Vec3 cross(Vec3 a, Vec3 b) { return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

void growBounds(Bounds3D& bounds, bool& first, Vec3 p) {
    if (first) {
        bounds.min = p;
        bounds.max = p;
        first = false;
        return;
    }
    bounds.min = Vec3{std::min(bounds.min.x, p.x), std::min(bounds.min.y, p.y), std::min(bounds.min.z, p.z)};
    bounds.max = Vec3{std::max(bounds.max.x, p.x), std::max(bounds.max.y, p.y), std::max(bounds.max.z, p.z)};
}

std::string directoryOf(const char* path) {
    const std::string value = path;
    const std::size_t slash = value.find_last_of('/');
    return slash == std::string::npos ? std::string() : value.substr(0, slash + 1);
}

} // namespace

Model3D::Model3D() = default;

Model3D::~Model3D() { reset(); }

Model3D::Model3D(Model3D&& other) noexcept
    : parts_(other.parts_), device_(other.device_), bounds_(other.bounds_) {
    other.parts_ = nullptr;
    other.device_ = nullptr;
}

Model3D& Model3D::operator=(Model3D&& other) noexcept {
    if (this != &other) {
        reset();
        parts_ = other.parts_;
        device_ = other.device_;
        bounds_ = other.bounds_;
        other.parts_ = nullptr;
        other.device_ = nullptr;
    }
    return *this;
}

bool Model3D::valid() const { return parts_ && !parts_->empty(); }

int Model3D::partCount() const { return parts_ ? static_cast<int>(parts_->size()) : 0; }

void Model3D::reset() {
    if (!parts_) {
        return;
    }
    if (device_ && device_ == g_liveDevice) {
#if VIBE_HAS_GL_3D
        for (Part& part : *parts_) {
            if (part.vertexArray) {
                glDeleteVertexArrays(1, &part.vertexArray);
            }
            if (part.vertexBuffer) {
                glDeleteBuffers(1, &part.vertexBuffer);
            }
            if (part.indexBuffer) {
                glDeleteBuffers(1, &part.indexBuffer);
            }
            if (part.texture && part.ownsTexture) {
                glDeleteTextures(1, &part.texture);
            }
        }
#else
        SDL_GPUDevice* device = static_cast<SDL_GPUDevice*>(device_);
        for (Part& part : *parts_) {
            if (part.vertexBuffer) {
                SDL_ReleaseGPUBuffer(device, part.vertexBuffer);
            }
            if (part.indexBuffer) {
                SDL_ReleaseGPUBuffer(device, part.indexBuffer);
            }
            if (part.texture && part.ownsTexture) {
                SDL_ReleaseGPUTexture(device, part.texture);
            }
        }
#endif
    }
    delete parts_;
    parts_ = nullptr;
    device_ = nullptr;
}

struct Renderer3D::Impl {
    Renderer& renderer;
    bool initialized = false;
    bool ready = false;
    SDL_GPUDevice* device = nullptr;
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    SDL_GPUSampler* sampler = nullptr;
    SDL_GPUTexture* white = nullptr;
    SDL_GPUTexture* colorTarget = nullptr;
    SDL_GPUTexture* depthTarget = nullptr;
    SDL_GPUTextureFormat depthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    SDL_Texture* layer = nullptr;
    int targetWidth = 0;
    int targetHeight = 0;
    bool inPass = false;
    Camera camera;
    Light3D light;
    float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::vector<DrawItem> items;
    SDL_GPUGraphicsPipeline* particlePipelines[2] = {nullptr, nullptr};
    SDL_GPUTexture* particleTexture = nullptr;
    SDL_GPUSampler* particleSampler = nullptr;
    SDL_GPUBuffer* particleBuffer = nullptr;
    SDL_GPUTransferBuffer* particleTransfer = nullptr;
    std::uint32_t particleCapacity = 0;
    std::vector<ParticleVertex> particleVertices;
    std::vector<ParticleBatch> particleBatches;
    std::vector<std::uint32_t> particleOrder;
    bool particlesAvailable = false;
    unsigned int glProgram = 0;
    int glMvp = -1;
    int glModel = -1;
    int glColor = -1;
    int glLightDirection = -1;
    int glLightColor = -1;
    int glAmbient = -1;
    int glTexture = -1;
    unsigned int glWhite = 0;
    unsigned int glParticleProgram = 0;
    int glParticleViewProjection = -1;
    int glParticleTexture = -1;
    unsigned int glParticleTextureId = 0;
    unsigned int glParticleBuffer = 0;
    unsigned int glParticleArray = 0;
    unsigned int glFramebuffer = 0;
    unsigned int glDepthBuffer = 0;

    explicit Impl(Renderer& owner) : renderer(owner) {}

    bool init();
    void release();
    GpuTexture uploadTexture(SDL_Surface* surface);
    GpuTexture loadTexture(const std::string& path);
    GpuTexture loadTextureFromMemory(const void* data, std::size_t size);
    bool uploadPart(Model3D::Part& part, const std::vector<Vertex3D>& vertices,
                    const std::vector<std::uint32_t>& indices);
    bool ensureTargets(int width, int height);
    bool initParticles(SDL_GPUTextureFormat depth);
    bool ensureParticleBuffer(std::uint32_t vertexCount);
    void releaseParticles();
    Model3D makeModel(std::vector<Model3D::Part>* parts, const Bounds3D& bounds);
#if VIBE_HAS_GL_3D
    GpuTexture uploadTextureGl(SDL_Surface* source, bool repeat);
    void renderGl();
#endif
};

#if VIBE_HAS_GPU_3D

bool Renderer3D::Impl::init() {
    if (initialized) {
        return ready;
    }
    initialized = true;
    SDL_Renderer* sdlRenderer = sdl::renderer(renderer);
    if (!sdlRenderer) {
        return false;
    }
    device = SDL_GetGPURendererDevice(sdlRenderer);
    if (!device) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: renderer has no GPU device: %s", SDL_GetError());
        return false;
    }
    const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(device);
    SDL_GPUShaderCreateInfo vertexInfo{};
    SDL_GPUShaderCreateInfo fragmentInfo{};
    if (formats & SDL_GPU_SHADERFORMAT_MSL) {
        vertexInfo.code = reinterpret_cast<const Uint8*>(shaders3d::kMsl);
        vertexInfo.code_size = std::strlen(shaders3d::kMsl);
        vertexInfo.entrypoint = "vmain";
        vertexInfo.format = SDL_GPU_SHADERFORMAT_MSL;
        fragmentInfo.code = vertexInfo.code;
        fragmentInfo.code_size = vertexInfo.code_size;
        fragmentInfo.entrypoint = "fmain";
        fragmentInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    } else if ((formats & SDL_GPU_SHADERFORMAT_SPIRV) && shaders3d::kVertexSpirvSize > 0) {
        vertexInfo.code = shaders3d::kVertexSpirv;
        vertexInfo.code_size = shaders3d::kVertexSpirvSize;
        vertexInfo.entrypoint = "main";
        vertexInfo.format = SDL_GPU_SHADERFORMAT_SPIRV;
        fragmentInfo.code = shaders3d::kFragmentSpirv;
        fragmentInfo.code_size = shaders3d::kFragmentSpirvSize;
        fragmentInfo.entrypoint = "main";
        fragmentInfo.format = SDL_GPU_SHADERFORMAT_SPIRV;
    } else if ((formats & SDL_GPU_SHADERFORMAT_DXIL) && shaders3d::kVertexDxilSize > 0) {
        vertexInfo.code = shaders3d::kVertexDxil;
        vertexInfo.code_size = shaders3d::kVertexDxilSize;
        vertexInfo.entrypoint = "main";
        vertexInfo.format = SDL_GPU_SHADERFORMAT_DXIL;
        fragmentInfo.code = shaders3d::kFragmentDxil;
        fragmentInfo.code_size = shaders3d::kFragmentDxilSize;
        fragmentInfo.entrypoint = "main";
        fragmentInfo.format = SDL_GPU_SHADERFORMAT_DXIL;
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: no shader for GPU driver %s",
                     SDL_GetGPUDeviceDriver(device));
        return false;
    }
    vertexInfo.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    vertexInfo.num_uniform_buffers = 1;
    fragmentInfo.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fragmentInfo.num_uniform_buffers = 1;
    fragmentInfo.num_samplers = 1;
    SDL_GPUShader* vertexShader = SDL_CreateGPUShader(device, &vertexInfo);
    SDL_GPUShader* fragmentShader = SDL_CreateGPUShader(device, &fragmentInfo);
    if (!vertexShader || !fragmentShader) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: SDL_CreateGPUShader failed: %s", SDL_GetError());
        if (vertexShader) {
            SDL_ReleaseGPUShader(device, vertexShader);
        }
        if (fragmentShader) {
            SDL_ReleaseGPUShader(device, fragmentShader);
        }
        return false;
    }

    if (SDL_GPUTextureSupportsFormat(device, SDL_GPU_TEXTUREFORMAT_D24_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                     SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
        depthFormat = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
    } else {
        depthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    }

    SDL_GPUVertexBufferDescription bufferDescription{};
    bufferDescription.slot = 0;
    bufferDescription.pitch = sizeof(Vertex3D);
    bufferDescription.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    SDL_GPUVertexAttribute attributes[3]{};
    attributes[0].location = 0;
    attributes[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    attributes[0].offset = 0;
    attributes[1].location = 1;
    attributes[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    attributes[1].offset = sizeof(float) * 3;
    attributes[2].location = 2;
    attributes[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    attributes[2].offset = sizeof(float) * 6;

    SDL_GPUColorTargetDescription colorDescription{};
    colorDescription.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    colorDescription.blend_state.enable_blend = true;
    colorDescription.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    colorDescription.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    colorDescription.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    colorDescription.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    colorDescription.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    colorDescription.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

    SDL_GPUGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.vertex_shader = vertexShader;
    pipelineInfo.fragment_shader = fragmentShader;
    pipelineInfo.vertex_input_state.vertex_buffer_descriptions = &bufferDescription;
    pipelineInfo.vertex_input_state.num_vertex_buffers = 1;
    pipelineInfo.vertex_input_state.vertex_attributes = attributes;
    pipelineInfo.vertex_input_state.num_vertex_attributes = 3;
    pipelineInfo.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pipelineInfo.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pipelineInfo.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    pipelineInfo.depth_stencil_state.enable_depth_test = true;
    pipelineInfo.depth_stencil_state.enable_depth_write = true;
    pipelineInfo.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    pipelineInfo.target_info.color_target_descriptions = &colorDescription;
    pipelineInfo.target_info.num_color_targets = 1;
    pipelineInfo.target_info.has_depth_stencil_target = true;
    pipelineInfo.target_info.depth_stencil_format = depthFormat;
    pipeline = SDL_CreateGPUGraphicsPipeline(device, &pipelineInfo);
    SDL_ReleaseGPUShader(device, vertexShader);
    SDL_ReleaseGPUShader(device, fragmentShader);
    if (!pipeline) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: SDL_CreateGPUGraphicsPipeline failed: %s", SDL_GetError());
        return false;
    }

    SDL_GPUSamplerCreateInfo samplerInfo{};
    samplerInfo.min_filter = SDL_GPU_FILTER_LINEAR;
    samplerInfo.mag_filter = SDL_GPU_FILTER_LINEAR;
    samplerInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    samplerInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    samplerInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    samplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    samplerInfo.max_lod = 16.0f;
    sampler = SDL_CreateGPUSampler(device, &samplerInfo);
    if (!sampler) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: SDL_CreateGPUSampler failed: %s", SDL_GetError());
        return false;
    }

    SDL_Surface* whiteSurface = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_ABGR8888);
    if (whiteSurface) {
        SDL_FillSurfaceRect(whiteSurface, nullptr, 0xFFFFFFFFu);
        white = uploadTexture(whiteSurface);
        SDL_DestroySurface(whiteSurface);
    }
    if (!white) {
        return false;
    }
    particlesAvailable = initParticles(depthFormat);
    if (!particlesAvailable) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "3d: particles not available on %s", SDL_GetGPUDeviceDriver(device));
    }
    g_liveDevice = device;
    ready = true;
    SDL_Log("3d: ready on %s", SDL_GetGPUDeviceDriver(device));
    return true;
}

bool Renderer3D::Impl::initParticles(SDL_GPUTextureFormat depth) {
    if (!(SDL_GetGPUShaderFormats(device) & SDL_GPU_SHADERFORMAT_MSL)) {
        return false;
    }
    SDL_GPUShaderCreateInfo vertexInfo{};
    vertexInfo.code = reinterpret_cast<const Uint8*>(shaders3d::kParticleMsl);
    vertexInfo.code_size = std::strlen(shaders3d::kParticleMsl);
    vertexInfo.entrypoint = "pvmain";
    vertexInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    vertexInfo.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    vertexInfo.num_uniform_buffers = 1;
    SDL_GPUShaderCreateInfo fragmentInfo = vertexInfo;
    fragmentInfo.entrypoint = "pfmain";
    fragmentInfo.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fragmentInfo.num_uniform_buffers = 0;
    fragmentInfo.num_samplers = 1;
    SDL_GPUShader* vertexShader = SDL_CreateGPUShader(device, &vertexInfo);
    SDL_GPUShader* fragmentShader = SDL_CreateGPUShader(device, &fragmentInfo);
    if (!vertexShader || !fragmentShader) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: particle shader failed: %s", SDL_GetError());
        if (vertexShader) {
            SDL_ReleaseGPUShader(device, vertexShader);
        }
        if (fragmentShader) {
            SDL_ReleaseGPUShader(device, fragmentShader);
        }
        return false;
    }
    SDL_GPUVertexBufferDescription bufferDescription{};
    bufferDescription.slot = 0;
    bufferDescription.pitch = sizeof(ParticleVertex);
    bufferDescription.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    SDL_GPUVertexAttribute attributes[3]{};
    attributes[0].location = 0;
    attributes[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    attributes[0].offset = 0;
    attributes[1].location = 1;
    attributes[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    attributes[1].offset = sizeof(float) * 3;
    attributes[2].location = 2;
    attributes[2].format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM;
    attributes[2].offset = sizeof(float) * 5;
    for (int i = 0; i < 2; ++i) {
        SDL_GPUColorTargetDescription colorDescription{};
        colorDescription.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        colorDescription.blend_state.enable_blend = true;
        colorDescription.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        colorDescription.blend_state.dst_color_blendfactor =
            i == 0 ? SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA : SDL_GPU_BLENDFACTOR_ONE;
        colorDescription.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        colorDescription.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        colorDescription.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        colorDescription.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pipelineInfo{};
        pipelineInfo.vertex_shader = vertexShader;
        pipelineInfo.fragment_shader = fragmentShader;
        pipelineInfo.vertex_input_state.vertex_buffer_descriptions = &bufferDescription;
        pipelineInfo.vertex_input_state.num_vertex_buffers = 1;
        pipelineInfo.vertex_input_state.vertex_attributes = attributes;
        pipelineInfo.vertex_input_state.num_vertex_attributes = 3;
        pipelineInfo.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        pipelineInfo.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pipelineInfo.depth_stencil_state.enable_depth_test = true;
        pipelineInfo.depth_stencil_state.enable_depth_write = false;
        pipelineInfo.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        pipelineInfo.target_info.color_target_descriptions = &colorDescription;
        pipelineInfo.target_info.num_color_targets = 1;
        pipelineInfo.target_info.has_depth_stencil_target = true;
        pipelineInfo.target_info.depth_stencil_format = depth;
        particlePipelines[i] = SDL_CreateGPUGraphicsPipeline(device, &pipelineInfo);
    }
    SDL_ReleaseGPUShader(device, vertexShader);
    SDL_ReleaseGPUShader(device, fragmentShader);
    if (!particlePipelines[0] || !particlePipelines[1]) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: particle pipeline failed: %s", SDL_GetError());
        releaseParticles();
        return false;
    }
    SDL_GPUSamplerCreateInfo samplerInfo{};
    samplerInfo.min_filter = SDL_GPU_FILTER_LINEAR;
    samplerInfo.mag_filter = SDL_GPU_FILTER_LINEAR;
    samplerInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    samplerInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    samplerInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    samplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    samplerInfo.max_lod = 16.0f;
    particleSampler = SDL_CreateGPUSampler(device, &samplerInfo);
    constexpr int kSize = 64;
    SDL_Surface* surface = SDL_CreateSurface(kSize, kSize, SDL_PIXELFORMAT_ABGR8888);
    if (surface) {
        for (int y = 0; y < kSize; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(surface->pixels) + y * surface->pitch);
            for (int x = 0; x < kSize; ++x) {
                const float dx = (static_cast<float>(x) + 0.5f) / kSize * 2.0f - 1.0f;
                const float dy = (static_cast<float>(y) + 0.5f) / kSize * 2.0f - 1.0f;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float t = std::clamp(1.0f - d, 0.0f, 1.0f);
                const float alpha = t * t * (3.0f - 2.0f * t);
                const auto a = static_cast<std::uint32_t>(alpha * 255.0f + 0.5f);
                row[x] = (a << 24) | 0x00FFFFFFu;
            }
        }
        particleTexture = uploadTexture(surface);
        SDL_DestroySurface(surface);
    }
    if (!particleSampler || !particleTexture) {
        releaseParticles();
        return false;
    }
    return true;
}

bool Renderer3D::Impl::ensureParticleBuffer(std::uint32_t vertexCount) {
    if (vertexCount <= particleCapacity && particleBuffer && particleTransfer) {
        return true;
    }
    std::uint32_t capacity = std::max<std::uint32_t>(particleCapacity, 6 * 256);
    while (capacity < vertexCount) {
        capacity *= 2;
    }
    if (particleBuffer) {
        SDL_ReleaseGPUBuffer(device, particleBuffer);
        particleBuffer = nullptr;
    }
    if (particleTransfer) {
        SDL_ReleaseGPUTransferBuffer(device, particleTransfer);
        particleTransfer = nullptr;
    }
    const std::uint32_t bytes = capacity * static_cast<std::uint32_t>(sizeof(ParticleVertex));
    SDL_GPUBufferCreateInfo bufferInfo{};
    bufferInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    bufferInfo.size = bytes;
    particleBuffer = SDL_CreateGPUBuffer(device, &bufferInfo);
    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = bytes;
    particleTransfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
    particleCapacity = particleBuffer && particleTransfer ? capacity : 0;
    return particleCapacity > 0;
}

void Renderer3D::Impl::releaseParticles() {
    for (SDL_GPUGraphicsPipeline*& pipeline3d : particlePipelines) {
        if (pipeline3d) {
            SDL_ReleaseGPUGraphicsPipeline(device, pipeline3d);
            pipeline3d = nullptr;
        }
    }
    if (particleTexture) {
        SDL_ReleaseGPUTexture(device, particleTexture);
        particleTexture = nullptr;
    }
    if (particleSampler) {
        SDL_ReleaseGPUSampler(device, particleSampler);
        particleSampler = nullptr;
    }
    if (particleBuffer) {
        SDL_ReleaseGPUBuffer(device, particleBuffer);
        particleBuffer = nullptr;
    }
    if (particleTransfer) {
        SDL_ReleaseGPUTransferBuffer(device, particleTransfer);
        particleTransfer = nullptr;
    }
    particleCapacity = 0;
    particlesAvailable = false;
}

void Renderer3D::Impl::release() {
    if (!device) {
        return;
    }
    releaseParticles();
    if (layer) {
        SDL_DestroyTexture(layer);
        layer = nullptr;
    }
    if (colorTarget) {
        SDL_ReleaseGPUTexture(device, colorTarget);
        colorTarget = nullptr;
    }
    if (depthTarget) {
        SDL_ReleaseGPUTexture(device, depthTarget);
        depthTarget = nullptr;
    }
    if (white) {
        SDL_ReleaseGPUTexture(device, white);
        white = nullptr;
    }
    if (sampler) {
        SDL_ReleaseGPUSampler(device, sampler);
        sampler = nullptr;
    }
    if (pipeline) {
        SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
        pipeline = nullptr;
    }
    if (g_liveDevice == device) {
        g_liveDevice = nullptr;
    }
    device = nullptr;
    ready = false;
}

SDL_GPUTexture* Renderer3D::Impl::uploadTexture(SDL_Surface* source) {
    SDL_Surface* surface = SDL_ConvertSurface(source, SDL_PIXELFORMAT_ABGR8888);
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: SDL_ConvertSurface failed: %s", SDL_GetError());
        return nullptr;
    }
    const Uint32 width = static_cast<Uint32>(surface->w);
    const Uint32 height = static_cast<Uint32>(surface->h);
    Uint32 levels = 1;
    for (Uint32 size = std::max(width, height); size > 1; size >>= 1) {
        ++levels;
    }
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = levels;
    SDL_GPUTexture* texture = SDL_CreateGPUTexture(device, &info);
    if (!texture) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: SDL_CreateGPUTexture failed: %s", SDL_GetError());
        SDL_DestroySurface(surface);
        return nullptr;
    }
    const Uint32 bytes = width * height * 4;
    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = bytes;
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
    if (!transfer) {
        SDL_ReleaseGPUTexture(device, texture);
        SDL_DestroySurface(surface);
        return nullptr;
    }
    auto* mapped = static_cast<Uint8*>(SDL_MapGPUTransferBuffer(device, transfer, false));
    for (Uint32 row = 0; row < height; ++row) {
        std::memcpy(mapped + row * width * 4, static_cast<const Uint8*>(surface->pixels) + row * surface->pitch,
                    width * 4);
    }
    SDL_UnmapGPUTransferBuffer(device, transfer);
    SDL_DestroySurface(surface);
    SDL_GPUCommandBuffer* command = SDL_AcquireGPUCommandBuffer(device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(command);
    SDL_GPUTextureTransferInfo from{};
    from.transfer_buffer = transfer;
    from.pixels_per_row = width;
    from.rows_per_layer = height;
    SDL_GPUTextureRegion to{};
    to.texture = texture;
    to.w = width;
    to.h = height;
    to.d = 1;
    SDL_UploadToGPUTexture(copy, &from, &to, false);
    SDL_EndGPUCopyPass(copy);
    if (levels > 1) {
        SDL_GenerateMipmapsForGPUTexture(command, texture);
    }
    SDL_SubmitGPUCommandBuffer(command);
    SDL_ReleaseGPUTransferBuffer(device, transfer);
    return texture;
}

SDL_GPUTexture* Renderer3D::Impl::loadTexture(const std::string& path) {
    SDL_IOStream* io = SDL_IOFromFile(path.c_str(), "rb");
    if (!io) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot open %s: %s", path.c_str(), SDL_GetError());
        return nullptr;
    }
    SDL_Surface* surface = SDL_LoadPNG_IO(io, true);
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot decode %s: %s", path.c_str(), SDL_GetError());
        return nullptr;
    }
    SDL_GPUTexture* texture = uploadTexture(surface);
    SDL_DestroySurface(surface);
    return texture;
}

SDL_GPUTexture* Renderer3D::Impl::loadTextureFromMemory(const void* data, std::size_t size) {
    SDL_IOStream* io = SDL_IOFromConstMem(data, size);
    if (!io) {
        return nullptr;
    }
    SDL_Surface* surface = SDL_LoadPNG_IO(io, true);
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot decode embedded image: %s", SDL_GetError());
        return nullptr;
    }
    SDL_GPUTexture* texture = uploadTexture(surface);
    SDL_DestroySurface(surface);
    return texture;
}

bool Renderer3D::Impl::uploadPart(Model3D::Part& part, const std::vector<Vertex3D>& vertices,
                                  const std::vector<std::uint32_t>& indices) {
    const Uint32 vertexBytes = static_cast<Uint32>(vertices.size() * sizeof(Vertex3D));
    const Uint32 indexBytes = static_cast<Uint32>(indices.size() * sizeof(std::uint32_t));
    SDL_GPUBufferCreateInfo vertexInfo{};
    vertexInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    vertexInfo.size = vertexBytes;
    SDL_GPUBufferCreateInfo indexInfo{};
    indexInfo.usage = SDL_GPU_BUFFERUSAGE_INDEX;
    indexInfo.size = indexBytes;
    part.vertexBuffer = SDL_CreateGPUBuffer(device, &vertexInfo);
    part.indexBuffer = SDL_CreateGPUBuffer(device, &indexInfo);
    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = vertexBytes + indexBytes;
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
    if (!part.vertexBuffer || !part.indexBuffer || !transfer) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: buffer creation failed: %s", SDL_GetError());
        if (transfer) {
            SDL_ReleaseGPUTransferBuffer(device, transfer);
        }
        return false;
    }
    auto* mapped = static_cast<Uint8*>(SDL_MapGPUTransferBuffer(device, transfer, false));
    std::memcpy(mapped, vertices.data(), vertexBytes);
    std::memcpy(mapped + vertexBytes, indices.data(), indexBytes);
    SDL_UnmapGPUTransferBuffer(device, transfer);
    SDL_GPUCommandBuffer* command = SDL_AcquireGPUCommandBuffer(device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(command);
    SDL_GPUTransferBufferLocation from{};
    from.transfer_buffer = transfer;
    SDL_GPUBufferRegion to{};
    to.buffer = part.vertexBuffer;
    to.size = vertexBytes;
    SDL_UploadToGPUBuffer(copy, &from, &to, false);
    from.offset = vertexBytes;
    to.buffer = part.indexBuffer;
    to.size = indexBytes;
    SDL_UploadToGPUBuffer(copy, &from, &to, false);
    SDL_EndGPUCopyPass(copy);
    SDL_SubmitGPUCommandBuffer(command);
    SDL_ReleaseGPUTransferBuffer(device, transfer);
    part.indexCount = static_cast<std::uint32_t>(indices.size());
    return true;
}

bool Renderer3D::Impl::ensureTargets(int width, int height) {
    if (colorTarget && width == targetWidth && height == targetHeight) {
        return true;
    }
    if (layer) {
        SDL_DestroyTexture(layer);
        layer = nullptr;
    }
    if (colorTarget) {
        SDL_ReleaseGPUTexture(device, colorTarget);
        colorTarget = nullptr;
    }
    if (depthTarget) {
        SDL_ReleaseGPUTexture(device, depthTarget);
        depthTarget = nullptr;
    }
    SDL_GPUTextureCreateInfo colorInfo{};
    colorInfo.type = SDL_GPU_TEXTURETYPE_2D;
    colorInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    colorInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    colorInfo.width = static_cast<Uint32>(width);
    colorInfo.height = static_cast<Uint32>(height);
    colorInfo.layer_count_or_depth = 1;
    colorInfo.num_levels = 1;
    colorTarget = SDL_CreateGPUTexture(device, &colorInfo);
    SDL_GPUTextureCreateInfo depthInfo = colorInfo;
    depthInfo.format = depthFormat;
    depthInfo.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    depthTarget = SDL_CreateGPUTexture(device, &depthInfo);
    if (!colorTarget || !depthTarget) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: target creation failed: %s", SDL_GetError());
        return false;
    }
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ABGR8888);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
    SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, colorTarget);
    layer = SDL_CreateTextureWithProperties(sdl::renderer(renderer), props);
    SDL_DestroyProperties(props);
    if (!layer) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot wrap the 3d layer: %s", SDL_GetError());
        return false;
    }
    SDL_SetTextureBlendMode(layer, SDL_BLENDMODE_BLEND);
    targetWidth = width;
    targetHeight = height;
    return true;
}

#elif VIBE_HAS_GL_3D
#include "Renderer3DGl.inl"
#else

bool Renderer3D::Impl::init() {
    initialized = true;
    return false;
}
void Renderer3D::Impl::release() {}
bool Renderer3D::Impl::initParticles(SDL_GPUTextureFormat) { return false; }
bool Renderer3D::Impl::ensureParticleBuffer(std::uint32_t) { return false; }
void Renderer3D::Impl::releaseParticles() {}
GpuTexture Renderer3D::Impl::uploadTexture(SDL_Surface*) { return {}; }
GpuTexture Renderer3D::Impl::loadTexture(const std::string&) { return {}; }
GpuTexture Renderer3D::Impl::loadTextureFromMemory(const void*, std::size_t) { return {}; }
bool Renderer3D::Impl::uploadPart(Model3D::Part&, const std::vector<Vertex3D>&, const std::vector<std::uint32_t>&) {
    return false;
}
bool Renderer3D::Impl::ensureTargets(int, int) { return false; }

#endif

Model3D Renderer3D::Impl::makeModel(std::vector<Model3D::Part>* parts, const Bounds3D& bounds) {
    Model3D model;
    model.parts_ = parts;
    model.device_ = g_liveDevice;
    model.bounds_ = bounds;
    return model;
}

Renderer3D::Renderer3D(Renderer& renderer) : impl_(std::make_unique<Impl>(renderer)) {}

Renderer3D::~Renderer3D() { destroy(); }

bool Renderer3D::available() const { return impl_->init(); }

void Renderer3D::destroy() { impl_->release(); }

Model3D Renderer3D::createMesh(const std::vector<Vertex3D>& vertices, const std::vector<std::uint32_t>& indices,
                               Color color, const char* texturePath) {
    if (!available() || vertices.empty() || indices.empty()) {
        return {};
    }
    auto* parts = new std::vector<Model3D::Part>(1);
    Model3D::Part& part = parts->front();
    toFloats(color, part.color);
    if (texturePath) {
        part.texture = impl_->loadTexture(texturePath);
        part.ownsTexture = static_cast<bool>(part.texture);
    }
    Bounds3D bounds;
    bool first = true;
    for (const Vertex3D& vertex : vertices) {
        growBounds(bounds, first, Vec3{vertex.px, vertex.py, vertex.pz});
    }
    if (!impl_->uploadPart(part, vertices, indices)) {
        Model3D failed = impl_->makeModel(parts, bounds);
        return {};
    }
    return impl_->makeModel(parts, bounds);
}

Model3D Renderer3D::createBox(Vec3 size, Color color) {
    const Vec3 h = size * 0.5f;
    const Vec3 normals[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    std::vector<Vertex3D> vertices;
    std::vector<std::uint32_t> indices;
    for (const Vec3& n : normals) {
        const Vec3 up = std::fabs(n.y) > 0.5f ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
        const Vec3 side = cross(up, n);
        const std::uint32_t base = static_cast<std::uint32_t>(vertices.size());
        const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (const auto& c : corners) {
            const Vec3 p{n.x * h.x + side.x * c[0] * h.x + up.x * c[1] * h.x,
                         n.y * h.y + side.y * c[0] * h.y + up.y * c[1] * h.y,
                         n.z * h.z + side.z * c[0] * h.z + up.z * c[1] * h.z};
            vertices.push_back(Vertex3D{p.x, p.y, p.z, n.x, n.y, n.z, (c[0] + 1) * 0.5f, (1 - c[1]) * 0.5f});
        }
        indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    return createMesh(vertices, indices, color);
}

Model3D Renderer3D::createPlane(float sizeX, float sizeZ, Color color, const char* texturePath, float uvRepeat) {
    const float hx = sizeX * 0.5f;
    const float hz = sizeZ * 0.5f;
    const std::vector<Vertex3D> vertices = {
        {-hx, 0, -hz, 0, 1, 0, 0, 0},
        {-hx, 0, hz, 0, 1, 0, 0, uvRepeat},
        {hx, 0, hz, 0, 1, 0, uvRepeat, uvRepeat},
        {hx, 0, -hz, 0, 1, 0, uvRepeat, 0},
    };
    const std::vector<std::uint32_t> indices = {0, 1, 2, 0, 2, 3};
    return createMesh(vertices, indices, color, texturePath);
}

Model3D Renderer3D::createCylinder(float radius, float height, int segments, Color color) {
    segments = std::max(segments, 3);
    std::vector<Vertex3D> vertices;
    std::vector<std::uint32_t> indices;
    const float step = 6.2831853f / static_cast<float>(segments);
    for (int i = 0; i <= segments; ++i) {
        const float a = step * static_cast<float>(i);
        const float x = std::cos(a);
        const float z = std::sin(a);
        const float u = static_cast<float>(i) / static_cast<float>(segments);
        vertices.push_back(Vertex3D{x * radius, 0, z * radius, x, 0, z, u, 1});
        vertices.push_back(Vertex3D{x * radius, height, z * radius, x, 0, z, u, 0});
    }
    for (int i = 0; i < segments; ++i) {
        const std::uint32_t b = static_cast<std::uint32_t>(i * 2);
        indices.insert(indices.end(), {b, b + 1, b + 3, b, b + 3, b + 2});
    }
    for (int cap = 0; cap < 2; ++cap) {
        const float y = cap == 0 ? 0.0f : height;
        const float ny = cap == 0 ? -1.0f : 1.0f;
        const std::uint32_t center = static_cast<std::uint32_t>(vertices.size());
        vertices.push_back(Vertex3D{0, y, 0, 0, ny, 0, 0.5f, 0.5f});
        for (int i = 0; i <= segments; ++i) {
            const float a = step * static_cast<float>(i);
            vertices.push_back(Vertex3D{std::cos(a) * radius, y, std::sin(a) * radius, 0, ny, 0,
                                        0.5f + std::cos(a) * 0.5f, 0.5f + std::sin(a) * 0.5f});
        }
        for (int i = 0; i < segments; ++i) {
            const std::uint32_t a = center + 1 + static_cast<std::uint32_t>(i);
            indices.insert(indices.end(), {center, a, a + 1});
        }
    }
    return createMesh(vertices, indices, color);
}

Model3D Renderer3D::createSphere(float radius, int segments, Color color) {
    segments = std::max(segments, 4);
    const int rings = segments / 2;
    std::vector<Vertex3D> vertices;
    std::vector<std::uint32_t> indices;
    for (int r = 0; r <= rings; ++r) {
        const float phi = 3.14159265f * static_cast<float>(r) / static_cast<float>(rings);
        for (int s = 0; s <= segments; ++s) {
            const float theta = 6.2831853f * static_cast<float>(s) / static_cast<float>(segments);
            const Vec3 n{std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta)};
            vertices.push_back(Vertex3D{n.x * radius, n.y * radius, n.z * radius, n.x, n.y, n.z,
                                        static_cast<float>(s) / static_cast<float>(segments),
                                        static_cast<float>(r) / static_cast<float>(rings)});
        }
    }
    const std::uint32_t row = static_cast<std::uint32_t>(segments + 1);
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segments; ++s) {
            const std::uint32_t a = static_cast<std::uint32_t>(r) * row + static_cast<std::uint32_t>(s);
            indices.insert(indices.end(), {a, a + row, a + row + 1, a, a + row + 1, a + 1});
        }
    }
    return createMesh(vertices, indices, color);
}

Model3D Renderer3D::loadModel(const char* path) {
    if (!available()) {
        return {};
    }
    std::size_t size = 0;
    void* data = SDL_LoadFile(path, &size);
    if (!data) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot read %s: %s", path, SDL_GetError());
        return {};
    }
    cgltf_options options{};
    cgltf_data* gltf = nullptr;
    cgltf_result result = cgltf_parse(&options, data, size, &gltf);
    if (result == cgltf_result_success) {
        result = cgltf_load_buffers(&options, gltf, path);
    }
    if (result != cgltf_result_success) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot parse %s (cgltf %d)", path, static_cast<int>(result));
        if (gltf) {
            cgltf_free(gltf);
        }
        SDL_free(data);
        return {};
    }
    const std::string directory = directoryOf(path);
    std::unordered_map<const cgltf_image*, GpuTexture> textures;
    auto textureFor = [&](const cgltf_material* material, bool& owns) -> GpuTexture {
        owns = false;
        if (!material || !material->has_pbr_metallic_roughness) {
            return {};
        }
        const cgltf_texture* texture = material->pbr_metallic_roughness.base_color_texture.texture;
        if (!texture || !texture->image) {
            return {};
        }
        const cgltf_image* image = texture->image;
        const auto found = textures.find(image);
        if (found != textures.end()) {
            return found->second;
        }
        GpuTexture loaded{};
        if (image->buffer_view && image->buffer_view->buffer->data) {
            const auto* bytes = static_cast<const Uint8*>(image->buffer_view->buffer->data) + image->buffer_view->offset;
            loaded = impl_->loadTextureFromMemory(bytes, image->buffer_view->size);
        } else if (image->uri && std::strncmp(image->uri, "data:", 5) != 0) {
            std::string uri = image->uri;
            cgltf_decode_uri(uri.data());
            uri.resize(std::strlen(uri.c_str()));
            loaded = impl_->loadTexture(directory + uri);
        }
        textures[image] = loaded;
        owns = static_cast<bool>(loaded);
        return loaded;
    };

    auto* parts = new std::vector<Model3D::Part>();
    Bounds3D bounds;
    bool first = true;
    for (cgltf_size n = 0; n < gltf->nodes_count; ++n) {
        const cgltf_node* node = &gltf->nodes[n];
        if (!node->mesh) {
            continue;
        }
        float matrix[16];
        cgltf_node_transform_world(node, matrix);
        Mat4 world;
        std::memcpy(world.m, matrix, sizeof(matrix));
        for (cgltf_size p = 0; p < node->mesh->primitives_count; ++p) {
            const cgltf_primitive& primitive = node->mesh->primitives[p];
            if (primitive.type != cgltf_primitive_type_triangles) {
                continue;
            }
            const cgltf_accessor* positions = nullptr;
            const cgltf_accessor* normals = nullptr;
            const cgltf_accessor* uvs = nullptr;
            for (cgltf_size a = 0; a < primitive.attributes_count; ++a) {
                const cgltf_attribute& attribute = primitive.attributes[a];
                if (attribute.type == cgltf_attribute_type_position) {
                    positions = attribute.data;
                } else if (attribute.type == cgltf_attribute_type_normal) {
                    normals = attribute.data;
                } else if (attribute.type == cgltf_attribute_type_texcoord && attribute.index == 0) {
                    uvs = attribute.data;
                }
            }
            if (!positions) {
                continue;
            }
            std::vector<Vertex3D> vertices(positions->count);
            for (cgltf_size v = 0; v < positions->count; ++v) {
                float value[3] = {0, 0, 0};
                cgltf_accessor_read_float(positions, v, value, 3);
                const Vec3 p = world.transformPoint(Vec3{value[0], value[1], value[2]});
                vertices[v].px = p.x;
                vertices[v].py = p.y;
                vertices[v].pz = p.z;
                growBounds(bounds, first, p);
                if (normals) {
                    cgltf_accessor_read_float(normals, v, value, 3);
                    const Vec3 nrm = normalize(Vec3{
                        world.m[0] * value[0] + world.m[4] * value[1] + world.m[8] * value[2],
                        world.m[1] * value[0] + world.m[5] * value[1] + world.m[9] * value[2],
                        world.m[2] * value[0] + world.m[6] * value[1] + world.m[10] * value[2]});
                    vertices[v].nx = nrm.x;
                    vertices[v].ny = nrm.y;
                    vertices[v].nz = nrm.z;
                }
                if (uvs) {
                    float uv[2] = {0, 0};
                    cgltf_accessor_read_float(uvs, v, uv, 2);
                    vertices[v].u = uv[0];
                    vertices[v].v = uv[1];
                }
            }
            std::vector<std::uint32_t> indices;
            if (primitive.indices) {
                indices.resize(primitive.indices->count);
                for (cgltf_size i = 0; i < primitive.indices->count; ++i) {
                    indices[i] = static_cast<std::uint32_t>(cgltf_accessor_read_index(primitive.indices, i));
                }
            } else {
                indices.resize(positions->count);
                for (cgltf_size i = 0; i < positions->count; ++i) {
                    indices[i] = static_cast<std::uint32_t>(i);
                }
            }
            if (!normals) {
                std::vector<Vec3> sums(vertices.size(), Vec3{0, 0, 0});
                for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
                    const Vertex3D& a = vertices[indices[i]];
                    const Vertex3D& b = vertices[indices[i + 1]];
                    const Vertex3D& c = vertices[indices[i + 2]];
                    const Vec3 face = cross(Vec3{b.px - a.px, b.py - a.py, b.pz - a.pz},
                                            Vec3{c.px - a.px, c.py - a.py, c.pz - a.pz});
                    for (int k = 0; k < 3; ++k) {
                        sums[indices[i + k]] = sums[indices[i + k]] + face;
                    }
                }
                for (std::size_t v = 0; v < vertices.size(); ++v) {
                    const Vec3 nrm = normalize(sums[v]);
                    vertices[v].nx = nrm.x;
                    vertices[v].ny = nrm.y;
                    vertices[v].nz = nrm.z;
                }
            }
            Model3D::Part part;
            if (primitive.material && primitive.material->has_pbr_metallic_roughness) {
                const cgltf_float* factor = primitive.material->pbr_metallic_roughness.base_color_factor;
                for (int k = 0; k < 4; ++k) {
                    part.color[k] = factor[k];
                }
            }
            part.texture = textureFor(primitive.material, part.ownsTexture);
            if (impl_->uploadPart(part, vertices, indices)) {
                parts->push_back(part);
            }
        }
    }
    cgltf_free(gltf);
    SDL_free(data);
    if (parts->empty()) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: %s has no triangle meshes", path);
        delete parts;
        return {};
    }
    return impl_->makeModel(parts, bounds);
}

void Renderer3D::begin(const Camera& camera, Color clear, const Light3D& light) {
    impl_->items.clear();
    impl_->particleVertices.clear();
    impl_->particleBatches.clear();
    impl_->inPass = available();
    impl_->camera = camera;
    impl_->light = light;
    toFloats(clear, impl_->clear);
}

void Renderer3D::draw(const Model3D& model, const Mat4& world, Color tint) {
    if (!impl_->inPass || !model.valid()) {
        return;
    }
    DrawItem item;
    item.model = &model;
    item.world = world;
    toFloats(tint, item.tint);
    impl_->items.push_back(item);
}

void Renderer3D::drawParticles(const Particle3D* particles, std::size_t count, ParticleBlend blend) {
    Impl& d = *impl_;
    if (!d.inPass || !particles || count == 0 || !d.particlesAvailable) {
        return;
    }
    const Mat4 world = d.camera.world();
    const Vec3 right{world.m[0], world.m[1], world.m[2]};
    const Vec3 up{world.m[4], world.m[5], world.m[6]};
    const Vec3 forward{-world.m[8], -world.m[9], -world.m[10]};
    d.particleOrder.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        d.particleOrder[i] = static_cast<std::uint32_t>(i);
    }
    if (blend == ParticleBlend::Alpha) {
        const Vec3 eye = d.camera.position;
        auto depthOf = [&](std::uint32_t index) {
            const Vec3 offset = particles[index].position - eye;
            return offset.x * forward.x + offset.y * forward.y + offset.z * forward.z;
        };
        std::sort(d.particleOrder.begin(), d.particleOrder.end(),
                  [&](std::uint32_t a, std::uint32_t b) { return depthOf(a) > depthOf(b); });
    }
    ParticleBatch batch;
    batch.first = static_cast<std::uint32_t>(d.particleVertices.size());
    batch.blend = blend;
    static constexpr float kCorners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (std::uint32_t index : d.particleOrder) {
        const Particle3D& particle = particles[index];
        if (particle.size <= 0.0f || particle.color.a == 0) {
            continue;
        }
        const float half = particle.size * 0.5f;
        const float c = std::cos(particle.rotation) * half;
        const float s = std::sin(particle.rotation) * half;
        const Vec3 axisX = right * c + up * s;
        const Vec3 axisY = up * c - right * s;
        for (const auto& corner : kCorners) {
            const Vec3 p = particle.position + axisX * corner[0] + axisY * corner[1];
            ParticleVertex vertex;
            vertex.px = p.x;
            vertex.py = p.y;
            vertex.pz = p.z;
            vertex.u = corner[0] * 0.5f + 0.5f;
            vertex.v = 0.5f - corner[1] * 0.5f;
            vertex.r = particle.color.r;
            vertex.g = particle.color.g;
            vertex.b = particle.color.b;
            vertex.a = particle.color.a;
            d.particleVertices.push_back(vertex);
        }
    }
    batch.count = static_cast<std::uint32_t>(d.particleVertices.size()) - batch.first;
    if (batch.count > 0) {
        d.particleBatches.push_back(batch);
    }
}

void Renderer3D::end() {
#if VIBE_HAS_GPU_3D
    Impl& d = *impl_;
    if (!d.inPass) {
        return;
    }
    d.inPass = false;
    const Viewport& viewport = d.renderer.viewport();
    if (viewport.empty() || !d.ensureTargets(viewport.widthPx, viewport.heightPx)) {
        return;
    }
    SDL_GPUCommandBuffer* command = SDL_AcquireGPUCommandBuffer(d.device);
    if (!command) {
        return;
    }
    const auto particleVertexCount = static_cast<std::uint32_t>(d.particleVertices.size());
    bool particlesReady = false;
    if (particleVertexCount > 0 && d.ensureParticleBuffer(particleVertexCount)) {
        void* mapped = SDL_MapGPUTransferBuffer(d.device, d.particleTransfer, true);
        if (mapped) {
            const std::uint32_t bytes = particleVertexCount * static_cast<std::uint32_t>(sizeof(ParticleVertex));
            std::memcpy(mapped, d.particleVertices.data(), bytes);
            SDL_UnmapGPUTransferBuffer(d.device, d.particleTransfer);
            SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(command);
            SDL_GPUTransferBufferLocation source{d.particleTransfer, 0};
            SDL_GPUBufferRegion destination{d.particleBuffer, 0, bytes};
            SDL_UploadToGPUBuffer(copy, &source, &destination, true);
            SDL_EndGPUCopyPass(copy);
            particlesReady = true;
        }
    }
    SDL_GPUColorTargetInfo color{};
    color.texture = d.colorTarget;
    color.clear_color = SDL_FColor{d.clear[0], d.clear[1], d.clear[2], d.clear[3]};
    color.load_op = SDL_GPU_LOADOP_CLEAR;
    color.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPUDepthStencilTargetInfo depth{};
    depth.texture = d.depthTarget;
    depth.clear_depth = 1.0f;
    depth.load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(command, &color, 1, &depth);
    SDL_BindGPUGraphicsPipeline(pass, d.pipeline);
    const Mat4 viewProjection = d.camera.viewProjection(viewport.aspect());
    FragmentUniforms fragment{};
    const Vec3 direction = normalize(d.light.direction);
    fragment.lightDirection[0] = direction.x;
    fragment.lightDirection[1] = direction.y;
    fragment.lightDirection[2] = direction.z;
    toFloats(d.light.color, fragment.lightColor);
    toFloats(d.light.ambient, fragment.ambient);
    for (const DrawItem& item : d.items) {
        VertexUniforms vertex{};
        const Mat4 mvp = viewProjection * item.world;
        std::memcpy(vertex.mvp, mvp.m, sizeof(vertex.mvp));
        std::memcpy(vertex.model, item.world.m, sizeof(vertex.model));
        SDL_PushGPUVertexUniformData(command, 0, &vertex, sizeof(vertex));
        for (const Model3D::Part& part : *item.model->parts_) {
            for (int k = 0; k < 4; ++k) {
                fragment.color[k] = part.color[k] * item.tint[k];
            }
            SDL_PushGPUFragmentUniformData(command, 0, &fragment, sizeof(fragment));
            SDL_GPUBufferBinding vertexBinding{part.vertexBuffer, 0};
            SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
            SDL_GPUBufferBinding indexBinding{part.indexBuffer, 0};
            SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_32BIT);
            SDL_GPUTextureSamplerBinding samplerBinding{part.texture ? part.texture : d.white, d.sampler};
            SDL_BindGPUFragmentSamplers(pass, 0, &samplerBinding, 1);
            SDL_DrawGPUIndexedPrimitives(pass, part.indexCount, 1, 0, 0, 0);
        }
    }
    if (particlesReady) {
        SDL_PushGPUVertexUniformData(command, 0, viewProjection.m, sizeof(viewProjection.m));
        SDL_GPUBufferBinding particleBinding{d.particleBuffer, 0};
        SDL_GPUTextureSamplerBinding particleSampler{d.particleTexture, d.particleSampler};
        for (const ParticleBatch& batch : d.particleBatches) {
            SDL_BindGPUGraphicsPipeline(pass, d.particlePipelines[batch.blend == ParticleBlend::Alpha ? 0 : 1]);
            SDL_BindGPUVertexBuffers(pass, 0, &particleBinding, 1);
            SDL_BindGPUFragmentSamplers(pass, 0, &particleSampler, 1);
            SDL_DrawGPUPrimitives(pass, batch.count, 1, batch.first, 0);
        }
    }
    SDL_EndGPURenderPass(pass);
    SDL_SubmitGPUCommandBuffer(command);
    d.items.clear();
    d.particleVertices.clear();
    d.particleBatches.clear();
    SDL_RenderTexture(sdl::renderer(d.renderer), d.layer, nullptr, nullptr);
#elif VIBE_HAS_GL_3D
    impl_->renderGl();
#endif
}

} // namespace vibe
