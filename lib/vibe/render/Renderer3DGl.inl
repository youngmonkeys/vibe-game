// WebGL2 backend of Renderer3D, included by Renderer3D.cpp inside namespace vibe.

namespace {

GLuint compileGlShader(GLenum stage, const char* source) {
    const GLuint shader = glCreateShader(stage);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {0};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: shader compile failed: %s", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

GLuint linkGlProgram(const char* vertexSource, const char* fragmentSource) {
    const GLuint vertex = compileGlShader(GL_VERTEX_SHADER, vertexSource);
    const GLuint fragment = compileGlShader(GL_FRAGMENT_SHADER, fragmentSource);
    if (!vertex || !fragment) {
        if (vertex) {
            glDeleteShader(vertex);
        }
        if (fragment) {
            glDeleteShader(fragment);
        }
        return 0;
    }
    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint ok = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024] = {0};
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: program link failed: %s", log);
        glDeleteProgram(program);
        return 0;
    }
    return program;
}

void flushSdlRenderer(Renderer& renderer) {
    if (SDL_Renderer* sdlRenderer = sdl::renderer(renderer)) {
        SDL_FlushRenderer(sdlRenderer);
    }
}

} // namespace

bool Renderer3D::Impl::init() {
    if (initialized) {
        return ready;
    }
    initialized = true;
    SDL_Renderer* sdlRenderer = sdl::renderer(renderer);
    if (!sdlRenderer) {
        return false;
    }
    const char* name = SDL_GetRendererName(sdlRenderer);
    if (!name || std::strcmp(name, "opengles2") != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: needs the opengles2 renderer, got %s", name ? name : "none");
        return false;
    }
    SDL_FlushRenderer(sdlRenderer);
    glProgram = linkGlProgram(shaders3d::kMeshVertexGlsl, shaders3d::kMeshFragmentGlsl);
    if (!glProgram) {
        return false;
    }
    glMvp = glGetUniformLocation(glProgram, "uMvp");
    glModel = glGetUniformLocation(glProgram, "uModel");
    glColor = glGetUniformLocation(glProgram, "uColor");
    glLightDirection = glGetUniformLocation(glProgram, "uLightDirection");
    glLightColor = glGetUniformLocation(glProgram, "uLightColor");
    glAmbient = glGetUniformLocation(glProgram, "uAmbient");
    glTexture = glGetUniformLocation(glProgram, "uTexture");

    SDL_Surface* whiteSurface = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_ABGR8888);
    if (whiteSurface) {
        SDL_FillSurfaceRect(whiteSurface, nullptr, 0xFFFFFFFFu);
        glWhite = uploadTextureGl(whiteSurface, true);
        SDL_DestroySurface(whiteSurface);
    }
    if (!glWhite) {
        return false;
    }

    glParticleProgram = linkGlProgram(shaders3d::kParticleVertexGlsl, shaders3d::kParticleFragmentGlsl);
    if (glParticleProgram) {
        glParticleViewProjection = glGetUniformLocation(glParticleProgram, "uViewProjection");
        glParticleTexture = glGetUniformLocation(glParticleProgram, "uTexture");
        constexpr int kSize = 64;
        SDL_Surface* surface = SDL_CreateSurface(kSize, kSize, SDL_PIXELFORMAT_ABGR8888);
        if (surface) {
            for (int y = 0; y < kSize; ++y) {
                auto* row =
                    reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(surface->pixels) + y * surface->pitch);
                for (int x = 0; x < kSize; ++x) {
                    const float dx = (static_cast<float>(x) + 0.5f) / kSize * 2.0f - 1.0f;
                    const float dy = (static_cast<float>(y) + 0.5f) / kSize * 2.0f - 1.0f;
                    const float t = std::clamp(1.0f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
                    const auto a = static_cast<std::uint32_t>(t * t * (3.0f - 2.0f * t) * 255.0f + 0.5f);
                    row[x] = (a << 24) | 0x00FFFFFFu;
                }
            }
            glParticleTextureId = uploadTextureGl(surface, false);
            SDL_DestroySurface(surface);
        }
        glGenBuffers(1, &glParticleBuffer);
        glGenVertexArrays(1, &glParticleArray);
        glBindVertexArray(glParticleArray);
        glBindBuffer(GL_ARRAY_BUFFER, glParticleBuffer);
        const auto stride = static_cast<GLsizei>(sizeof(ParticleVertex));
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride,
                              reinterpret_cast<const void*>(offsetof(ParticleVertex, px)));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(ParticleVertex, u)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride,
                              reinterpret_cast<const void*>(offsetof(ParticleVertex, r)));
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        particlesAvailable = glParticleTextureId != 0;
    }
    if (!particlesAvailable) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "3d: particles not available on webgl2");
    }
    g_liveDevice = this;
    ready = true;
    SDL_Log("3d: ready on webgl2");
    return true;
}

bool Renderer3D::Impl::initParticles(SDL_GPUTextureFormat) { return particlesAvailable; }

bool Renderer3D::Impl::ensureParticleBuffer(std::uint32_t) { return particlesAvailable; }

void Renderer3D::Impl::releaseParticles() {
    if (glParticleArray) {
        glDeleteVertexArrays(1, &glParticleArray);
        glParticleArray = 0;
    }
    if (glParticleBuffer) {
        glDeleteBuffers(1, &glParticleBuffer);
        glParticleBuffer = 0;
    }
    if (glParticleTextureId) {
        glDeleteTextures(1, &glParticleTextureId);
        glParticleTextureId = 0;
    }
    if (glParticleProgram) {
        glDeleteProgram(glParticleProgram);
        glParticleProgram = 0;
    }
    particlesAvailable = false;
}

void Renderer3D::Impl::release() {
    if (!ready) {
        return;
    }
    flushSdlRenderer(renderer);
    releaseParticles();
    if (layer) {
        SDL_DestroyTexture(layer);
        layer = nullptr;
    }
    if (glFramebuffer) {
        glDeleteFramebuffers(1, &glFramebuffer);
        glFramebuffer = 0;
    }
    if (glDepthBuffer) {
        glDeleteRenderbuffers(1, &glDepthBuffer);
        glDepthBuffer = 0;
    }
    if (glWhite) {
        glDeleteTextures(1, &glWhite);
        glWhite = 0;
    }
    if (glProgram) {
        glDeleteProgram(glProgram);
        glProgram = 0;
    }
    if (g_liveDevice == this) {
        g_liveDevice = nullptr;
    }
    targetWidth = 0;
    targetHeight = 0;
    ready = false;
}

GpuTexture Renderer3D::Impl::uploadTextureGl(SDL_Surface* source, bool repeat) {
    SDL_Surface* surface = SDL_ConvertSurface(source, SDL_PIXELFORMAT_ABGR8888);
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: SDL_ConvertSurface failed: %s", SDL_GetError());
        return 0;
    }
    flushSdlRenderer(renderer);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, surface->pitch / 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, surface->w, surface->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, surface->pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    const GLint wrap = repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glBindTexture(GL_TEXTURE_2D, 0);
    SDL_DestroySurface(surface);
    return texture;
}

GpuTexture Renderer3D::Impl::uploadTexture(SDL_Surface* source) { return uploadTextureGl(source, true); }

GpuTexture Renderer3D::Impl::loadTexture(const std::string& path) {
    SDL_IOStream* io = SDL_IOFromFile(path.c_str(), "rb");
    if (!io) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot open %s: %s", path.c_str(), SDL_GetError());
        return 0;
    }
    SDL_Surface* surface = SDL_LoadPNG_IO(io, true);
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot decode %s: %s", path.c_str(), SDL_GetError());
        return 0;
    }
    const GpuTexture texture = uploadTexture(surface);
    SDL_DestroySurface(surface);
    return texture;
}

GpuTexture Renderer3D::Impl::loadTextureFromMemory(const void* data, std::size_t size) {
    SDL_IOStream* io = SDL_IOFromConstMem(data, size);
    if (!io) {
        return 0;
    }
    SDL_Surface* surface = SDL_LoadPNG_IO(io, true);
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot decode embedded image: %s", SDL_GetError());
        return 0;
    }
    const GpuTexture texture = uploadTexture(surface);
    SDL_DestroySurface(surface);
    return texture;
}

bool Renderer3D::Impl::uploadPart(Model3D::Part& part, const std::vector<Vertex3D>& vertices,
                                  const std::vector<std::uint32_t>& indices) {
    flushSdlRenderer(renderer);
    glGenVertexArrays(1, &part.vertexArray);
    glGenBuffers(1, &part.vertexBuffer);
    glGenBuffers(1, &part.indexBuffer);
    if (!part.vertexArray || !part.vertexBuffer || !part.indexBuffer) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: buffer creation failed");
        return false;
    }
    glBindVertexArray(part.vertexArray);
    glBindBuffer(GL_ARRAY_BUFFER, part.vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex3D)), vertices.data(),
                 GL_STATIC_DRAW);
    const auto stride = static_cast<GLsizei>(sizeof(Vertex3D));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex3D, px)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex3D, nx)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex3D, u)));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, part.indexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * sizeof(std::uint32_t)),
                 indices.data(), GL_STATIC_DRAW);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    part.indexCount = static_cast<std::uint32_t>(indices.size());
    return true;
}

bool Renderer3D::Impl::ensureTargets(int width, int height) {
    if (layer && glFramebuffer && width == targetWidth && height == targetHeight) {
        return true;
    }
    SDL_Renderer* sdlRenderer = sdl::renderer(renderer);
    SDL_FlushRenderer(sdlRenderer);
    if (layer) {
        SDL_DestroyTexture(layer);
        layer = nullptr;
    }
    if (glFramebuffer) {
        glDeleteFramebuffers(1, &glFramebuffer);
        glFramebuffer = 0;
    }
    if (glDepthBuffer) {
        glDeleteRenderbuffers(1, &glDepthBuffer);
        glDepthBuffer = 0;
    }
    targetWidth = 0;
    targetHeight = 0;
    layer = SDL_CreateTexture(sdlRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, width, height);
    if (!layer) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: cannot create the 3d layer: %s", SDL_GetError());
        return false;
    }
    SDL_SetTextureBlendMode(layer, SDL_BLENDMODE_BLEND);
    const auto colorTexture = static_cast<GLuint>(
        SDL_GetNumberProperty(SDL_GetTextureProperties(layer), SDL_PROP_TEXTURE_OPENGLES2_TEXTURE_NUMBER, 0));
    if (!colorTexture) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: the 3d layer has no GL texture");
        return false;
    }
    SDL_FlushRenderer(sdlRenderer);
    GLint previous = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
    glGenRenderbuffers(1, &glDepthBuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, glDepthBuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glGenFramebuffers(1, &glFramebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, glFramebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTexture, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, glDepthBuffer);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "3d: framebuffer incomplete (0x%x)", status);
        return false;
    }
    targetWidth = width;
    targetHeight = height;
    return true;
}

void Renderer3D::Impl::renderGl() {
    if (!inPass) {
        return;
    }
    inPass = false;
    const Viewport& viewport = renderer.viewport();
    if (viewport.empty() || !ensureTargets(viewport.widthPx, viewport.heightPx)) {
        items.clear();
        particleVertices.clear();
        particleBatches.clear();
        return;
    }
    SDL_Renderer* sdlRenderer = sdl::renderer(renderer);
    SDL_FlushRenderer(sdlRenderer);
    GLint previous = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
    glBindFramebuffer(GL_FRAMEBUFFER, glFramebuffer);
    glViewport(0, 0, targetWidth, targetHeight);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glClearDepthf(1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);

    const Mat4 viewProjection = camera.viewProjection(viewport.aspect());
    const Vec3 direction = normalize(light.direction);
    float lightColor[4];
    float ambient[4];
    toFloats(light.color, lightColor);
    toFloats(light.ambient, ambient);
    glUseProgram(glProgram);
    glUniform4f(glLightDirection, direction.x, direction.y, direction.z, 0.0f);
    glUniform4fv(glLightColor, 1, lightColor);
    glUniform4fv(glAmbient, 1, ambient);
    glUniform1i(glTexture, 0);
    for (const DrawItem& item : items) {
        const Mat4 mvp = viewProjection * item.world;
        glUniformMatrix4fv(glMvp, 1, GL_FALSE, mvp.m);
        glUniformMatrix4fv(glModel, 1, GL_FALSE, item.world.m);
        for (const Model3D::Part& part : *item.model->parts_) {
            float color[4];
            for (int k = 0; k < 4; ++k) {
                color[k] = part.color[k] * item.tint[k];
            }
            glUniform4fv(glColor, 1, color);
            glBindTexture(GL_TEXTURE_2D, part.texture ? part.texture : glWhite);
            glBindVertexArray(part.vertexArray);
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(part.indexCount), GL_UNSIGNED_INT, nullptr);
        }
    }

    if (particlesAvailable && !particleVertices.empty() && !particleBatches.empty()) {
        glBindBuffer(GL_ARRAY_BUFFER, glParticleBuffer);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(particleVertices.size() * sizeof(ParticleVertex)),
                     particleVertices.data(), GL_STREAM_DRAW);
        glUseProgram(glParticleProgram);
        glUniformMatrix4fv(glParticleViewProjection, 1, GL_FALSE, viewProjection.m);
        glUniform1i(glParticleTexture, 0);
        glBindTexture(GL_TEXTURE_2D, glParticleTextureId);
        glBindVertexArray(glParticleArray);
        glDepthMask(GL_FALSE);
        for (const ParticleBatch& batch : particleBatches) {
            glBlendFuncSeparate(GL_SRC_ALPHA, batch.blend == ParticleBlend::Alpha ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE,
                                GL_ZERO, GL_ONE);
            glDrawArrays(GL_TRIANGLES, static_cast<GLint>(batch.first), static_cast<GLsizei>(batch.count));
        }
        glDepthMask(GL_TRUE);
    }

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glDisable(GL_DEPTH_TEST);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
    items.clear();
    particleVertices.clear();
    particleBatches.clear();
    SDL_RenderTexture(sdlRenderer, layer, nullptr, nullptr);
}
