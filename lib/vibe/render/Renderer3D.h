#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "vibe/math/Transform.h"
#include "vibe/render/Camera.h"
#include "vibe/render/Renderer.h"

namespace vibe {

struct Vertex3D {
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    float nx = 0.0f, ny = 0.0f, nz = 1.0f;
    float u = 0.0f, v = 0.0f;
};

struct Bounds3D {
    Vec3 min{0.0f, 0.0f, 0.0f};
    Vec3 max{0.0f, 0.0f, 0.0f};
};

class Model3D {
public:
    struct Part;

    Model3D();
    ~Model3D();
    Model3D(const Model3D&) = delete;
    Model3D& operator=(const Model3D&) = delete;
    Model3D(Model3D&& other) noexcept;
    Model3D& operator=(Model3D&& other) noexcept;

    bool valid() const;
    const Bounds3D& bounds() const { return bounds_; }
    int partCount() const;

private:
    friend class Renderer3D;
    void reset();

    std::vector<Part>* parts_ = nullptr;
    void* device_ = nullptr;
    Bounds3D bounds_;
};

struct Light3D {
    Vec3 direction{-0.4f, -1.0f, -0.3f};
    Color color{255, 244, 230, 255};
    Color ambient{110, 115, 130, 255};
};

enum class ParticleBlend { Alpha, Additive };

struct Particle3D {
    Vec3 position;
    float size = 1.0f;
    float rotation = 0.0f;
    Color color{255, 255, 255, 255};
};

class Renderer3D {
public:
    struct Impl;

    explicit Renderer3D(Renderer& renderer);
    ~Renderer3D();
    Renderer3D(const Renderer3D&) = delete;
    Renderer3D& operator=(const Renderer3D&) = delete;

    bool available() const;
    void destroy();

    Model3D loadModel(const char* path);
    Model3D createMesh(const std::vector<Vertex3D>& vertices, const std::vector<std::uint32_t>& indices,
                       Color color, const char* texturePath = nullptr);
    Model3D createBox(Vec3 size, Color color);
    Model3D createPlane(float sizeX, float sizeZ, Color color, const char* texturePath = nullptr,
                        float uvRepeat = 1.0f);
    Model3D createCylinder(float radius, float height, int segments, Color color);
    Model3D createSphere(float radius, int segments, Color color);

    void begin(const Camera& camera, Color clear, const Light3D& light = Light3D{});
    void draw(const Model3D& model, const Mat4& world, Color tint = Color{255, 255, 255, 255});
    void drawParticles(const Particle3D* particles, std::size_t count, ParticleBlend blend = ParticleBlend::Alpha);
    void end();

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace vibe
