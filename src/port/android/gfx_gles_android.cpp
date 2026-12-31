#include "gfx_device.hpp"
#include "gfx_gles_shaders.hpp"
#include "egl_context_android.hpp"
#include "gfx_gles_android.hpp"
#include "android_input.hpp"

#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cmath>
#include <memory>
#include <mutex>
#include <android/log.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace omega::gfx {

namespace {
std::mutex g_touch_overlay_mutex;
TouchOverlayState g_touch_overlay_state{};
touch_layout::Settings g_touch_layout_settings{};
std::function<void(const touch_layout::Settings&)> g_touch_layout_changed;
bool g_touch_layout_edit_mode = false;
}
touch_layout::Settings touch_layout::get_settings() {
    std::lock_guard<std::mutex> lock(g_touch_overlay_mutex);
    return g_touch_layout_settings;
}
void touch_layout::set_settings(const touch_layout::Settings& settings) {
    std::lock_guard<std::mutex> lock(g_touch_overlay_mutex);
    g_touch_layout_settings = settings;
}
void touch_layout::set_layout_changed_callback(std::function<void(const touch_layout::Settings&)> callback) {
    std::lock_guard<std::mutex> lock(g_touch_overlay_mutex);
    g_touch_layout_changed = std::move(callback);
}
void touch_layout::set_settings_from_editor(const touch_layout::Settings& settings) {
    std::function<void(const touch_layout::Settings&)> changed;
    touch_layout::Settings copy = settings;
    {
        std::lock_guard<std::mutex> lock(g_touch_overlay_mutex);
        g_touch_layout_settings = copy;
        changed = g_touch_layout_changed;
    }
    if (changed) changed(copy);
}
void set_android_touch_layout_edit_mode(bool enabled) {
    std::lock_guard<std::mutex> lock(g_touch_overlay_mutex);
    g_touch_layout_edit_mode = enabled;
}
bool android_touch_layout_edit_mode() {
    std::lock_guard<std::mutex> lock(g_touch_overlay_mutex);
    return g_touch_layout_edit_mode;
}
void set_android_touch_overlay_state(const TouchOverlayState& state) {
    std::lock_guard<std::mutex> lock(g_touch_overlay_mutex);
    g_touch_overlay_state = state;
}

namespace {

void check_gl(const char* operation) {
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR)
        throw std::runtime_error(std::string("Android GLES: ") + operation + " failed (GL error " +
                                 std::to_string(error) + ")");
}

class GlesBuffer final : public Buffer {
public:
    explicit GlesBuffer(const BufferDesc& desc) { desc_ = desc; glGenBuffers(1, &id); }
    ~GlesBuffer() override { if (id) glDeleteBuffers(1, &id); }
    GLuint id = 0;
};

class GlesTexture final : public Texture {
public:
    explicit GlesTexture(const TextureDesc& desc) { desc_ = desc; }
    ~GlesTexture() override {
        if (framebuffer) glDeleteFramebuffers(1, &framebuffer);
        if (id) glDeleteTextures(1, &id);
    }
    GLuint id = 0;
    GLuint framebuffer = 0;
    GLenum target() const { return desc().layers > 1 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D; }
};

class GlesBlend final : public BlendState { public: BlendDesc desc; };
class GlesDepth final : public DepthState { public: DepthDesc desc; };
class GlesRaster final : public RasterState { public: RasterDesc desc; };
class GlesSampler final : public SamplerState {
public:
    explicit GlesSampler(const SamplerDesc& value) : desc(value) { glGenSamplers(1, &id); }
    ~GlesSampler() override { if (id) glDeleteSamplers(1, &id); }
    SamplerDesc desc;
    GLuint id = 0;
};

const GlesTexture& texture(const void* p) {
    if (!p) throw std::runtime_error("Android GLES: null texture");
    return *static_cast<const GlesTexture*>(static_cast<const Texture*>(p));
}
const GlesBuffer& buffer(const void* p) {
    if (!p) throw std::runtime_error("Android GLES: null buffer");
    return *static_cast<const GlesBuffer*>(static_cast<const Buffer*>(p));
}

GLenum blend_factor(BlendFactor f) {
    switch (f) {
    case BlendFactor::zero: return GL_ZERO;
    case BlendFactor::one: return GL_ONE;
    case BlendFactor::src_alpha: return GL_SRC_ALPHA;
    case BlendFactor::inv_src_alpha: return GL_ONE_MINUS_SRC_ALPHA;
    case BlendFactor::factor: return GL_CONSTANT_COLOR;
    case BlendFactor::inv_factor: return GL_ONE_MINUS_CONSTANT_COLOR;
    }
    return GL_ONE;
}
GLenum blend_op(BlendOp op) { return op == BlendOp::rev_subtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD; }
GLenum compare_func(Compare c) {
    switch (c) {
    case Compare::never: return GL_NEVER;
    case Compare::less: return GL_LESS;
    case Compare::less_equal: return GL_LEQUAL;
    case Compare::always: return GL_ALWAYS;
    }
    return GL_LEQUAL;
}

class GlesDevice final : public Device {
public:
    explicit GlesDevice(std::string label) : name_(std::move(label)) {
        if (!glGetString(GL_VERSION))
            throw std::runtime_error("Android GLES: a current EGL context is required");
    }
    ~GlesDevice() override {
        programs_.fill(0);
        if (vao_) glDeleteVertexArrays(1, &vao_);
        if (target_framebuffer_) glDeleteFramebuffers(1, &target_framebuffer_);
        if (copy_read_framebuffer_) glDeleteFramebuffers(1, &copy_read_framebuffer_);
        if (copy_draw_framebuffer_) glDeleteFramebuffers(1, &copy_draw_framebuffer_);
    }
    const std::string& name() const override { return name_; }
    Capabilities capabilities() const override { return {}; }

    std::shared_ptr<Buffer> create_buffer(const BufferDesc& desc, const void* initial, const char* label) override {
        auto out = std::make_shared<GlesBuffer>(desc);
        glBindBuffer(GL_ARRAY_BUFFER, out->id);
        const GLenum usage = desc.usage == Usage::dynamic ? GL_DYNAMIC_DRAW :
                             desc.usage == Usage::immutable ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW;
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(desc.bytes), initial, usage);
        check_gl(label ? label : "create buffer");
        return out;
    }

    std::shared_ptr<Texture> create_texture(const TextureDesc& desc, const Level* levels,
                                            const TextureLabels& labels) override {
        if (desc.samples != 1 || desc.format == Format::bc1 || desc.format == Format::bc3) {
            throw std::runtime_error(
                "Android GLES: unsupported texture descriptor (layers=" + std::to_string(desc.layers) +
                ", samples=" + std::to_string(desc.samples) +
                ", format=" + std::to_string(static_cast<unsigned>(desc.format)) +
                ", size=" + std::to_string(desc.width) + "x" + std::to_string(desc.height) +
                ", mips=" + std::to_string(desc.mips) + ")");
        }
        auto out = std::make_shared<GlesTexture>(desc);
        glGenTextures(1, &out->id);
        const GLenum target = out->target();
        glBindTexture(target, out->id);
        GLenum internal = GL_RGBA8, format = GL_RGBA, type = GL_UNSIGNED_BYTE;
        switch (desc.format) {
        case Format::rgba8: internal = GL_RGBA8; format = GL_RGBA; break;
        case Format::bgra8: internal = GL_RGBA8; format = GL_RGBA; break;
        case Format::r8: internal = GL_R8; format = GL_RED; break;
        case Format::r32f: internal = GL_R32F; format = GL_RED; type = GL_FLOAT; break;
        case Format::d24s8: internal = GL_DEPTH24_STENCIL8; format = GL_DEPTH_STENCIL; type = GL_UNSIGNED_INT_24_8; break;
        default: throw std::runtime_error("Android GLES: unsupported texture format");
        }
        if (target == GL_TEXTURE_2D_ARRAY)
            glTexStorage3D(target, static_cast<GLsizei>(std::max(1u, desc.mips)), internal,
                           static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height),
                           static_cast<GLsizei>(desc.layers));
        else
            glTexStorage2D(target, static_cast<GLsizei>(std::max(1u, desc.mips)), internal,
                           static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height));
        if (levels) {
            // Match the D3D11 backend: every supplied mip level is initialized.
            // Leaving allocated mip levels undefined produces speckled or banded
            // surfaces whenever the sampler minifies a texture.
            GLint previous_unpack_alignment = 4;
            GLint previous_unpack_row_length = 0;
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &previous_unpack_alignment);
            glGetIntegerv(GL_UNPACK_ROW_LENGTH, &previous_unpack_row_length);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            const unsigned bytes_per_pixel =
                (desc.format == Format::r8) ? 1u : 4u;
            for (unsigned mip = 0; mip < desc.mips; ++mip) {
                if (!levels[mip].data) continue;
                const unsigned width = std::max(1u, desc.width >> mip);
                const unsigned height = std::max(1u, desc.height >> mip);
                const unsigned row_pitch = levels[mip].row_pitch
                    ? levels[mip].row_pitch : width * bytes_per_pixel;
                if (row_pitch % bytes_per_pixel != 0)
                    throw std::runtime_error("Android GLES: texture mip row pitch is not pixel aligned");
                glPixelStorei(GL_UNPACK_ROW_LENGTH,
                              static_cast<GLint>(row_pitch / bytes_per_pixel));
                if (target == GL_TEXTURE_2D_ARRAY)
                    glTexSubImage3D(target, static_cast<GLint>(mip), 0, 0, 0,
                                    static_cast<GLsizei>(width), static_cast<GLsizei>(height), 1,
                                    format, type, levels[mip].data);
                else
                    glTexSubImage2D(target, static_cast<GLint>(mip), 0, 0,
                                    static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                                    format, type, levels[mip].data);
            }
            glPixelStorei(GL_UNPACK_ROW_LENGTH, previous_unpack_row_length);
            glPixelStorei(GL_UNPACK_ALIGNMENT, previous_unpack_alignment);
        }
        glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(desc.mips - 1));
        // Depth textures can be clear targets without also carrying bind_target.
        // Give them a depth-only framebuffer so clear_depth can operate on them.
        if (desc.bind & (bind_target | bind_depth)) {
            glGenFramebuffers(1, &out->framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, out->framebuffer);
            if (desc.bind & bind_depth) {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, out->id, 0);
                // GLES requires depth-only framebuffers to have no colour read/draw buffer.
                const GLenum no_colour_buffer = GL_NONE;
                glDrawBuffers(1, &no_colour_buffer);
                glReadBuffer(GL_NONE);
            } else {
                if (target == GL_TEXTURE_2D_ARRAY)
                    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, out->id, 0, 0);
                else
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out->id, 0);
            }
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                throw std::runtime_error(std::string("Android GLES: incomplete framebuffer: ") +
                                         (labels.target ? labels.target : "unnamed target"));
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        check_gl(labels.texture ? labels.texture : "create texture");
        return out;
    }

    std::shared_ptr<BlendState> create_blend(const BlendDesc& desc, const char*) override {
        auto out = std::make_shared<GlesBlend>(); out->desc = desc; return out;
    }
    std::shared_ptr<DepthState> create_depth(const DepthDesc& desc, const char*) override {
        auto out = std::make_shared<GlesDepth>(); out->desc = desc; return out;
    }
    std::shared_ptr<RasterState> create_raster(const RasterDesc& desc, const char*) override {
        auto out = std::make_shared<GlesRaster>(); out->desc = desc; return out;
    }
    std::shared_ptr<SamplerState> create_sampler(const SamplerDesc& desc, const char* label) override {
        auto out = std::make_shared<GlesSampler>(desc);
        const bool mipmapped = desc.max_lod > 0.0F;
        GLint min_filter = GL_LINEAR;
        GLint mag_filter = GL_LINEAR;
        if (desc.filter == Filter::point) {
            min_filter = mipmapped ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST;
            mag_filter = GL_NEAREST;
        } else if (desc.filter == Filter::min_point_mag_linear) {
            min_filter = mipmapped ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST;
            mag_filter = GL_LINEAR;
        } else {
            min_filter = mipmapped ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR;
            mag_filter = GL_LINEAR;
        }
        glSamplerParameteri(out->id, GL_TEXTURE_MIN_FILTER, min_filter);
        glSamplerParameteri(out->id, GL_TEXTURE_MAG_FILTER, mag_filter);
        const GLint address = desc.address == Address::wrap ? GL_REPEAT : GL_CLAMP_TO_EDGE;
        glSamplerParameteri(out->id, GL_TEXTURE_WRAP_S, address);
        glSamplerParameteri(out->id, GL_TEXTURE_WRAP_T, address);
        glSamplerParameterf(out->id, GL_TEXTURE_MIN_LOD, 0.0F);
        glSamplerParameterf(out->id, GL_TEXTURE_MAX_LOD, desc.max_lod);
        glSamplerParameteri(out->id, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        check_gl(label ? label : "create sampler");
        return out;
    }

    void prepare(Program program) override {
        const auto index = static_cast<std::size_t>(program);
        if (index >= programs_.size()) throw std::runtime_error("Android GLES: invalid program");
        if (!programs_[index]) {
            switch (program) {
            case Program::gui:
                programs_[index] = gles::create_gui_program();
                break;
            case Program::scene_model:
                programs_[index] = gles::create_scene_model_program();
                break;
            case Program::shadow_buffer:
                programs_[index] = gles::create_shadow_buffer_program();
                break;
            case Program::shadow_receiver:
                programs_[index] = gles::create_shadow_receiver_program();
                break;
            case Program::particle_sprite:
                programs_[index] = gles::create_particle_sprite_program();
                break;
            case Program::particle_copy:
                programs_[index] = gles::create_particle_copy_program();
                break;
            case Program::particle_clip:
                programs_[index] = gles::create_particle_clip_program();
                break;
            case Program::particle_haze:
                programs_[index] = gles::create_particle_haze_program();
                break;
            case Program::corona_probe:
                programs_[index] = gles::create_corona_probe_program();
                break;
            case Program::corona_reduce:
                programs_[index] = gles::create_corona_reduce_program();
                break;
            case Program::corona_element:
                programs_[index] = gles::create_corona_element_program();
                break;
            default:
                throw std::runtime_error("Android GLES: requested shader program is not implemented yet (program " +
                                         std::to_string(index) + ")");
            }
        }
        if (program == Program::scene_model || program == Program::shadow_receiver) {
            const GLuint block = glGetUniformBlockIndex(programs_[index], "SceneBlock");
            if (block != GL_INVALID_INDEX) glUniformBlockBinding(programs_[index], block, 0);
        }
        if (program == Program::shadow_buffer || program == Program::shadow_receiver) {
            const GLuint block = glGetUniformBlockIndex(programs_[index], "ShadowBlock");
            if (block != GL_INVALID_INDEX) glUniformBlockBinding(programs_[index], block, 1);
        }
        check_gl("prepare shader program");
    }

    void submit(CommandList& list) override {
        unsigned scene_draw_calls = 0;
        std::uint64_t scene_indices = 0;
        static unsigned scene_probe_count = 0;
        static bool scene_matrix_logged = false;
        for (const Command& c : list.commands()) {
            switch (c.op) {
            case Command::Op::set_targets: {
                // GLES supports the two simultaneous colour outputs used by heat haze.
                if (c.count > 2)
                    throw std::runtime_error("Android GLES: more than two colour targets are not supported");
                const GlesTexture* colour = (c.count && c.objects[0]) ? &texture(c.objects[0]) : nullptr;
                const GlesTexture* colour1 = (c.count > 1 && c.objects[1]) ? &texture(c.objects[1]) : nullptr;
                const GlesTexture* depth = c.objects[2] ? &texture(c.objects[2]) : nullptr;

                // A null texture or the swap-chain texture denotes EGL framebuffer zero.
                if ((!colour || !colour->id) && !depth) {
                    glBindFramebuffer(GL_FRAMEBUFFER, 0);
                    break;
                }
                if (colour && !colour->id) {
                    // The EGL surface already owns its depth buffer; it cannot be
                    // combined with an application texture in a user-created FBO.
                    glBindFramebuffer(GL_FRAMEBUFFER, 0);
                    break;
                }

                if (!target_framebuffer_)
                    glGenFramebuffers(1, &target_framebuffer_);
                glBindFramebuffer(GL_FRAMEBUFFER, target_framebuffer_);

                const GlesTexture* colours[2]{colour, colour1};
                GLenum draw_buffers[2]{GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
                for (unsigned i = 0; i < 2; ++i) {
                    const GLenum attachment = GL_COLOR_ATTACHMENT0 + i;
                    if (colours[i]) {
                        if (colours[i]->target() == GL_TEXTURE_2D_ARRAY)
                            glFramebufferTextureLayer(GL_FRAMEBUFFER, attachment, colours[i]->id, 0,
                                                      static_cast<GLint>(c.layers[i]));
                        else
                            glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, colours[i]->id, 0);
                    } else {
                        glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, 0, 0);
                    }
                }
                if (colour) {
                    glDrawBuffers(c.count > 1 ? 2 : 1, draw_buffers);
                    glReadBuffer(GL_COLOR_ATTACHMENT0);
                } else {
                    const GLenum no_colour_buffer = GL_NONE;
                    glDrawBuffers(1, &no_colour_buffer);
                    glReadBuffer(GL_NONE);
                }
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                                       GL_TEXTURE_2D, depth ? depth->id : 0, 0);
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    throw std::runtime_error("Android GLES: incomplete combined colour/depth framebuffer");
                break;
            }
            case Command::Op::set_viewport:
                glViewport(static_cast<GLint>(c.values[0]), static_cast<GLint>(c.values[1]),
                           static_cast<GLsizei>(c.values[2]), static_cast<GLsizei>(c.values[3]));
                break;
            case Command::Op::clear_target:
                if (c.objects[0]) {
                    const auto& target = texture(c.objects[0]);
                    GLint previous_framebuffer = 0;
                    GLboolean previous_colour_mask[4]{};
                    const GLboolean scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
                    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_framebuffer);
                    glGetBooleanv(GL_COLOR_WRITEMASK, previous_colour_mask);

                    if (!target.id) {
                        // The EGL swap-chain backbuffer is framebuffer zero, not a GL texture.
                        glBindFramebuffer(GL_FRAMEBUFFER, 0);
                    } else if (target.target() == GL_TEXTURE_2D_ARRAY) {
                        if (!target_framebuffer_) glGenFramebuffers(1, &target_framebuffer_);
                        glBindFramebuffer(GL_FRAMEBUFFER, target_framebuffer_);
                        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target.id, 0,
                                                  static_cast<GLint>(c.layers[0]));
                        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
                        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
                        const GLenum draw_buffer = GL_COLOR_ATTACHMENT0;
                        glDrawBuffers(1, &draw_buffer);
                        glReadBuffer(GL_COLOR_ATTACHMENT0);
                        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                            throw std::runtime_error("Android GLES: incomplete texture-array clear framebuffer");
                    } else {
                        if (!target.framebuffer)
                            throw std::runtime_error("Android GLES: 2D clear target has no framebuffer");
                        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
                    }

                    // D3D11 ClearRenderTargetView ignores the active viewport, scissor,
                    // and colour-write mask. Match that behaviour for every GLES target.
                    glDisable(GL_SCISSOR_TEST);
                    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                    glClearColor(c.values[0], c.values[1], c.values[2], c.values[3]);
                    glClear(GL_COLOR_BUFFER_BIT);

                    glColorMask(previous_colour_mask[0], previous_colour_mask[1],
                                previous_colour_mask[2], previous_colour_mask[3]);
                    if (scissor_enabled) glEnable(GL_SCISSOR_TEST);
                    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_framebuffer));
                }
                break;
            case Command::Op::clear_depth: {
                if (!c.objects[0])
                    throw std::runtime_error("Android GLES: depth clear requires a depth texture");
                const auto& depth = texture(c.objects[0]);
                if (!depth.framebuffer)
                    throw std::runtime_error("Android GLES: depth texture has no framebuffer");

                // Match the D3D/Vulkan clear semantics: a depth clear is independent
                // of the current depth-write mask and scissor rectangle.
                GLint previous_framebuffer = 0;
                GLint previous_stencil_mask = 0;
                GLboolean previous_depth_mask = GL_TRUE;
                const GLboolean scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_framebuffer);
                glGetIntegerv(GL_STENCIL_WRITEMASK, &previous_stencil_mask);
                glGetBooleanv(GL_DEPTH_WRITEMASK, &previous_depth_mask);

                glBindFramebuffer(GL_FRAMEBUFFER, depth.framebuffer);
                glDisable(GL_SCISSOR_TEST);
                glDepthMask(GL_TRUE);
                glStencilMask(~0u);

                const bool clear_depth = (c.flags & CommandList::clear_depth_bit) != 0;
                const bool clear_stencil = (c.flags & CommandList::clear_stencil_bit) != 0;
                const GLint stencil = static_cast<GLint>(c.a);
                if (clear_depth && clear_stencil) {
                    glClearBufferfi(GL_DEPTH_STENCIL, 0, c.values[0], stencil);
                } else if (clear_depth) {
                    glClearBufferfv(GL_DEPTH, 0, &c.values[0]);
                } else if (clear_stencil) {
                    glClearBufferiv(GL_STENCIL, 0, &stencil);
                }

                // The main scene can render directly to EGL framebuffer zero.
                // set_targets cannot attach the renderer's separate depth texture
                // to that framebuffer, so scene draws use EGL's own depth/stencil
                // attachment instead. Clear it too, or stale depth from an earlier
                // frame rejects otherwise valid world and character fragments.
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                if (clear_depth && clear_stencil) {
                    glClearBufferfi(GL_DEPTH_STENCIL, 0, c.values[0], stencil);
                } else if (clear_depth) {
                    glClearBufferfv(GL_DEPTH, 0, &c.values[0]);
                } else if (clear_stencil) {
                    glClearBufferiv(GL_STENCIL, 0, &stencil);
                }

                glDepthMask(previous_depth_mask);
                glStencilMask(static_cast<GLuint>(previous_stencil_mask));
                if (scissor_enabled) glEnable(GL_SCISSOR_TEST);
                glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_framebuffer));
                break;
            }
            case Command::Op::clear_rects: {
                const auto* rects = reinterpret_cast<const Rect*>(list.arena(c.c));
                // gfx::Rect coordinates use a top-left origin; GLES scissor coordinates
                // use a bottom-left origin. Convert against the active viewport so letterbox
                // bars and clipped render targets are cleared on the intended rows.
                GLint viewport[4]{};
                glGetIntegerv(GL_VIEWPORT, viewport);
                glEnable(GL_SCISSOR_TEST);
                glClearColor(c.values[0], c.values[1], c.values[2], c.values[3]);
                for (unsigned i = 0; i < c.count; ++i) {
                    const GLint left = rects[i].left;
                    const GLint bottom = viewport[1] + viewport[3] - rects[i].bottom;
                    glScissor(left, bottom, rects[i].right - rects[i].left,
                              rects[i].bottom - rects[i].top);
                    glClear(GL_COLOR_BUFFER_BIT);
                }
                glDisable(GL_SCISSOR_TEST);
                break;
            }
            case Command::Op::set_raster:
                if (c.objects[0] && static_cast<const GlesRaster*>(static_cast<const RasterState*>(c.objects[0]))->desc.wireframe)
                    throw std::runtime_error("Android GLES: wireframe rasterization is not supported");
                glDisable(GL_CULL_FACE);
                break;
            case Command::Op::set_depth: {
                const auto* s = c.objects[0] ? static_cast<const GlesDepth*>(static_cast<const DepthState*>(c.objects[0])) : nullptr;
                if (s && s->desc.test) { glEnable(GL_DEPTH_TEST); glDepthFunc(compare_func(s->desc.compare)); glDepthMask(s->desc.write ? GL_TRUE : GL_FALSE); }
                else { glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); }
                break;
            }
            case Command::Op::set_blend: {
                const auto* s = c.objects[0] ? static_cast<const GlesBlend*>(static_cast<const BlendState*>(c.objects[0])) : nullptr;
                // D3D11 applies the render-target write mask independently of
                // whether blending is enabled. GLES must update the colour mask
                // for every blend-state change as well.
                const std::uint8_t write_mask = s ? s->desc.targets[0].write_mask : 0x0f;
                glColorMask((write_mask & 0x01) != 0, (write_mask & 0x02) != 0,
                            (write_mask & 0x04) != 0, (write_mask & 0x08) != 0);
                if (!s || !s->desc.targets[0].enable) glDisable(GL_BLEND);
                else {
                    const auto& b = s->desc.targets[0];
                    glEnable(GL_BLEND);
                    glBlendEquationSeparate(blend_op(b.op), blend_op(b.op_alpha));
                    glBlendFuncSeparate(blend_factor(b.src), blend_factor(b.dst),
                                        blend_factor(b.src_alpha), blend_factor(b.dst_alpha));
                    if (c.flags & 1) glBlendColor(c.values[0], c.values[1], c.values[2], c.values[3]);
                }
                break;
            }
            case Command::Op::set_program: {
                const auto index = static_cast<std::size_t>(c.program);
                if (index >= programs_.size() || !programs_[index])
                    throw std::runtime_error("Android GLES: program used before prepare()");
                glUseProgram(programs_[index]);
                current_program_ = c.program;
                if (!vao_) glGenVertexArrays(1, &vao_);
                glBindVertexArray(vao_);
                if (c.program == Program::gui) {
                    const GLint sampler = glGetUniformLocation(programs_[index], "imageTexture");
                    if (sampler >= 0) glUniform1i(sampler, 0);
                } else if (c.program == Program::scene_model || c.program == Program::shadow_buffer) {
                    const GLint sampler = glGetUniformLocation(programs_[index], "surfaceTexture");
                    if (sampler >= 0) glUniform1i(sampler, 0);
                    const GLint multiplier = glGetUniformLocation(programs_[index], "omegaBlendMul");
                    if (multiplier >= 0) glUniform4f(multiplier, 1.0F, 1.0F, 1.0F, -1.0F);
                } else if (c.program == Program::particle_sprite || c.program == Program::particle_clip || c.program == Program::particle_copy) {
                    const GLint sampler = glGetUniformLocation(programs_[index], "imageTexture");
                    if (sampler >= 0) glUniform1i(sampler, 0);
                } else if (c.program == Program::particle_haze) {
                    const GLint image_sampler = glGetUniformLocation(programs_[index], "imageTexture");
                    const GLint fx_sampler = glGetUniformLocation(programs_[index], "screenFxTexture");
                    const GLint copy_sampler = glGetUniformLocation(programs_[index], "frameCopyTexture");
                    if (image_sampler >= 0) glUniform1i(image_sampler, 0);
                    if (fx_sampler >= 0) glUniform1i(fx_sampler, 1);
                    if (copy_sampler >= 0) glUniform1i(copy_sampler, 2);
                } else if (c.program == Program::corona_reduce) {
                    const GLint sampler = glGetUniformLocation(programs_[index], "imageTexture");
                    if (sampler >= 0) glUniform1i(sampler, 0);
                } else if (c.program == Program::corona_element) {
                    const GLint image_sampler = glGetUniformLocation(programs_[index], "imageTexture");
                    const GLint visibility_sampler = glGetUniformLocation(programs_[index], "visibilityTexture");
                    if (image_sampler >= 0) glUniform1i(image_sampler, 0);
                    if (visibility_sampler >= 0) glUniform1i(visibility_sampler, 1);
                } else if (c.program == Program::shadow_receiver) {
                    const GLint shadow_sampler = glGetUniformLocation(programs_[index], "shadowBuffers");
                    const GLint projector_sampler = glGetUniformLocation(programs_[index], "projectorTexture");
                    if (shadow_sampler >= 0) glUniform1i(shadow_sampler, 1);
                    if (projector_sampler >= 0) glUniform1i(projector_sampler, 2);
                }
                break;
            }
            case Command::Op::set_vertex_buffer: {
                const GLuint id = buffer(c.objects[0]).id;
                glBindBuffer(GL_ARRAY_BUFFER, id);
                if (current_program_ == Program::scene_model ||
                    current_program_ == Program::shadow_buffer ||
                    current_program_ == Program::shadow_receiver) {
                    // MeshVertex (60 bytes): position, normal, UV, colour, gore.
                    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b)));
                    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + 3 * sizeof(float))));
                    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + 6 * sizeof(float))));
                    glEnableVertexAttribArray(3); glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + 8 * sizeof(float))));
                    glEnableVertexAttribArray(4); glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + 12 * sizeof(float))));
                } else if (current_program_ == Program::particle_haze) {
                    // HazeVertex (44 bytes): position xyz, UV, screen UV, colour.
                    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b)));
                    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 3)));
                    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 5)));
                    glEnableVertexAttribArray(3); glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 7)));
                    glDisableVertexAttribArray(4);
                } else if (current_program_ == Program::particle_clip) {
                    // ClipVertex (40 bytes): position xyzw, UV, colour.
                    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b)));
                    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 4)));
                    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 6)));
                    glDisableVertexAttribArray(3); glDisableVertexAttribArray(4);
                } else if (current_program_ == Program::particle_sprite || current_program_ == Program::particle_copy) {
                    // ParticleVertex (36 bytes): position xyz, UV, colour.
                    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b)));
                    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 3)));
                    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 5)));
                    glDisableVertexAttribArray(3); glDisableVertexAttribArray(4);
                } else if (current_program_ == Program::corona_probe || current_program_ == Program::corona_reduce || current_program_ == Program::corona_element) {
                    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b)));
                    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 4)));
                    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 6)));
                    glEnableVertexAttribArray(3); glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 10)));
                    glDisableVertexAttribArray(4);
                } else {
                    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b)));
                    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 2)));
                    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 4)));
                    glEnableVertexAttribArray(3); glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, c.a, reinterpret_cast<void*>(static_cast<std::uintptr_t>(c.b + sizeof(float) * 8)));
                    glDisableVertexAttribArray(4);
                }
                break;
            }
            case Command::Op::set_index_buffer:
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer(c.objects[0]).id);
                break;
            case Command::Op::set_constants:
                for (unsigned i = 0; i < c.count; ++i) {
                    if (c.objects[i])
                        glBindBufferBase(GL_UNIFORM_BUFFER, c.slot + i, buffer(c.objects[i]).id);
                    else
                        glBindBufferBase(GL_UNIFORM_BUFFER, c.slot + i, 0);
                }
                break;
            case Command::Op::set_sampler: {
                const auto* sampler = c.objects[0]
                    ? static_cast<const GlesSampler*>(static_cast<const SamplerState*>(c.objects[0]))
                    : nullptr;
                glBindSampler(c.slot, sampler ? sampler->id : 0);
                break;
            }
            case Command::Op::set_textures:
                for (unsigned i = 0; i < c.count; ++i) {
                    glActiveTexture(GL_TEXTURE0 + c.slot + i);
                    const auto* bound = c.objects[i] ? &texture(c.objects[i]) : nullptr;
                    if (bound) {
                        glBindTexture(bound->target(), bound->id);
                    } else {
                        glBindTexture(GL_TEXTURE_2D, 0);
                        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
                    }
                }
                break;
            case Command::Op::update_buffer: {
                const auto& b = buffer(c.objects[0]);
                const GLenum target = (b.desc().bind & bind_constants) ? GL_UNIFORM_BUFFER :
                                      (b.desc().bind & bind_indices) ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
                glBindBuffer(target, b.id);
                if (!scene_matrix_logged && current_program_ == Program::scene_model &&
                    (b.desc().bind & bind_constants) && c.c == 0 && c.b >= sizeof(float) * 16) {
                    float matrix[16]{};
                    std::memcpy(matrix, list.arena(c.a), sizeof matrix);
                    std::cout << "Android GLES: Scene matrix probe: ["
                              << matrix[0] << "," << matrix[1] << "," << matrix[2] << "," << matrix[3] << "] ["
                              << matrix[4] << "," << matrix[5] << "," << matrix[6] << "," << matrix[7] << "] ["
                              << matrix[8] << "," << matrix[9] << "," << matrix[10] << "," << matrix[11] << "] ["
                              << matrix[12] << "," << matrix[13] << "," << matrix[14] << "," << matrix[15] << "]\n";
                    scene_matrix_logged = true;
                }
                glBufferSubData(target, c.c, c.b, list.arena(c.a));
                break;
            }
            case Command::Op::update_texture: {
                const auto& t = texture(c.objects[0]);
                const auto* box = reinterpret_cast<const Box*>(list.arena(c.d));
                glBindTexture(t.target(), t.id);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                if (t.target() == GL_TEXTURE_2D_ARRAY)
                    glTexSubImage3D(t.target(), 0, box->left, box->top, box->front,
                                    box->right - box->left, box->bottom - box->top, 1,
                                    t.desc().format == Format::r8 ? GL_RED : GL_RGBA,
                                    GL_UNSIGNED_BYTE, list.arena(c.a));
                else
                    glTexSubImage2D(GL_TEXTURE_2D, 0, box->left, box->top, box->right - box->left,
                                    box->bottom - box->top, t.desc().format == Format::r8 ? GL_RED : GL_RGBA,
                                    GL_UNSIGNED_BYTE, list.arena(c.a));
                break;
            }
            case Command::Op::draw: glDrawArrays(GL_TRIANGLES, c.b, c.a); break;
            case Command::Op::draw_indexed:
                if (current_program_ == Program::scene_model) {
                    ++scene_draw_calls;
                    scene_indices += c.a;
                }
                glDrawElements(GL_TRIANGLES, c.a, GL_UNSIGNED_INT,
                               reinterpret_cast<const void*>(static_cast<std::uintptr_t>(c.b) * sizeof(std::uint32_t)));
                break;
            case Command::Op::copy:
            case Command::Op::copy_region: {
                const auto& destination = texture(c.objects[0]);
                const auto& source = texture(c.objects[1]);
                const auto& dd = destination.desc();
                const auto& sd = source.desc();
                if (!destination.id)
                    throw std::runtime_error("Android GLES: texture copy destination is not a texture");
                const bool source_is_swap_chain = !source.id;
                if (source_is_swap_chain && (sd.layers != 1 || sd.mips != 1 || sd.samples != 1))
                    throw std::runtime_error("Android GLES: swap-chain copies require a single-sample 2D source");
                if (dd.format != sd.format)
                    throw std::runtime_error("Android GLES: texture copy requires matching formats");
                const bool depth_copy = sd.format == Format::d24s8;
                if (source_is_swap_chain && depth_copy)
                    throw std::runtime_error("Android GLES: the EGL swap-chain has no copyable depth texture");
                if (depth_copy != (dd.format == Format::d24s8))
                    throw std::runtime_error("Android GLES: incompatible colour/depth texture copy");
                if (!copy_read_framebuffer_) glGenFramebuffers(1, &copy_read_framebuffer_);
                if (!copy_draw_framebuffer_) glGenFramebuffers(1, &copy_draw_framebuffer_);

                GLint old_read = 0, old_draw = 0;
                glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
                const auto attach = [&](GLenum framebuffer_target, const GlesTexture& value,
                                        unsigned subresource) {
                    const unsigned mip = subresource % value.desc().mips;
                    const unsigned layer = subresource / value.desc().mips;
                    if (mip >= value.desc().mips || layer >= value.desc().layers)
                        throw std::runtime_error("Android GLES: texture copy subresource is out of range");
                    const GLenum attachment = depth_copy ? GL_DEPTH_STENCIL_ATTACHMENT : GL_COLOR_ATTACHMENT0;
                    if (depth_copy) {
                        glFramebufferTexture2D(framebuffer_target, attachment, GL_TEXTURE_2D, value.id,
                                               static_cast<GLint>(mip));
                        const GLenum no_colour = GL_NONE;
                        if (framebuffer_target == GL_DRAW_FRAMEBUFFER) glDrawBuffers(1, &no_colour);
                        else glReadBuffer(GL_NONE);
                    } else if (value.target() == GL_TEXTURE_2D_ARRAY) {
                        glFramebufferTextureLayer(framebuffer_target, attachment, value.id,
                                                  static_cast<GLint>(mip), static_cast<GLint>(layer));
                        const GLenum colour = GL_COLOR_ATTACHMENT0;
                        if (framebuffer_target == GL_DRAW_FRAMEBUFFER) glDrawBuffers(1, &colour);
                        else glReadBuffer(colour);
                    } else {
                        glFramebufferTexture2D(framebuffer_target, attachment, GL_TEXTURE_2D, value.id,
                                               static_cast<GLint>(mip));
                        const GLenum colour = GL_COLOR_ATTACHMENT0;
                        if (framebuffer_target == GL_DRAW_FRAMEBUFFER) glDrawBuffers(1, &colour);
                        else glReadBuffer(colour);
                    }
                    if (glCheckFramebufferStatus(framebuffer_target) != GL_FRAMEBUFFER_COMPLETE)
                        throw std::runtime_error("Android GLES: incomplete framebuffer during texture copy");
                };

                const auto copy_subresource = [&](unsigned destination_sub, unsigned source_sub,
                                                  unsigned destination_x, unsigned destination_y,
                                                  unsigned source_left, unsigned source_top,
                                                  unsigned source_right, unsigned source_bottom) {
                    const unsigned source_mip = source_sub % sd.mips;
                    const unsigned destination_mip = destination_sub % dd.mips;
                    const unsigned source_width = std::max(1u, sd.width >> source_mip);
                    const unsigned source_height = std::max(1u, sd.height >> source_mip);
                    const unsigned destination_width = std::max(1u, dd.width >> destination_mip);
                    const unsigned destination_height = std::max(1u, dd.height >> destination_mip);
                    if (source_left > source_right || source_top > source_bottom ||
                        source_right > source_width || source_bottom > source_height)
                        throw std::runtime_error("Android GLES: texture copy source rectangle is out of range");
                    const unsigned copy_width = source_right - source_left;
                    const unsigned copy_height = source_bottom - source_top;
                    if (destination_x > destination_width || destination_y > destination_height ||
                        copy_width > destination_width - destination_x ||
                        copy_height > destination_height - destination_y)
                        throw std::runtime_error("Android GLES: texture copy destination rectangle is out of range");

                    // The EGL swap-chain is represented by texture id 0. It is
                    // readable as the default framebuffer, but cannot be attached
                    // to a user FBO like an ordinary GL texture. Blit directly from
                    // framebuffer zero into the destination texture instead.
                    glBindFramebuffer(GL_READ_FRAMEBUFFER,
                                      source_is_swap_chain ? 0u : copy_read_framebuffer_);
                    if (!source_is_swap_chain)
                        attach(GL_READ_FRAMEBUFFER, source, source_sub);
                    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_draw_framebuffer_);
                    attach(GL_DRAW_FRAMEBUFFER, destination, destination_sub);
                    const GLbitfield mask = depth_copy
                        ? (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT) : GL_COLOR_BUFFER_BIT;
                    // gfx::Box and copy_region use a top-left origin (as D3D11 and Vulkan do).
                    // GLES framebuffer blits use a bottom-left origin, so convert both rectangles.
                    const unsigned source_gl_bottom = source_height - source_bottom;
                    const unsigned source_gl_top = source_height - source_top;
                    const unsigned destination_gl_bottom = destination_height - (destination_y + copy_height);
                    const unsigned destination_gl_top = destination_height - destination_y;
                    glBlitFramebuffer(static_cast<GLint>(source_left), static_cast<GLint>(source_gl_bottom),
                                      static_cast<GLint>(source_right), static_cast<GLint>(source_gl_top),
                                      static_cast<GLint>(destination_x), static_cast<GLint>(destination_gl_bottom),
                                      static_cast<GLint>(destination_x + copy_width),
                                      static_cast<GLint>(destination_gl_top),
                                      mask, GL_NEAREST);
                };

                if (c.op == Command::Op::copy) {
                    if (dd.width != sd.width || dd.height != sd.height ||
                        dd.mips != sd.mips || dd.layers != sd.layers)
                        throw std::runtime_error("Android GLES: whole-texture copy requires matching dimensions, mips and layers");
                    const unsigned subresources = sd.mips * sd.layers;
                    for (unsigned sub = 0; sub < subresources; ++sub) {
                        const unsigned mip = sub % sd.mips;
                        copy_subresource(sub, sub, 0, 0, 0, 0,
                                         std::max(1u, sd.width >> mip),
                                         std::max(1u, sd.height >> mip));
                    }
                } else {
                    const Box* box = (c.flags & 1)
                        ? reinterpret_cast<const Box*>(list.arena(c.slot)) : nullptr;
                    const unsigned source_sub = c.d;
                    const unsigned source_mip = source_sub % sd.mips;
                    const unsigned source_width = std::max(1u, sd.width >> source_mip);
                    const unsigned source_height = std::max(1u, sd.height >> source_mip);
                    copy_subresource(c.a, source_sub, c.b, c.c,
                                     box ? box->left : 0u, box ? box->top : 0u,
                                     box ? box->right : source_width,
                                     box ? box->bottom : source_height);
                }
                glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(old_read));
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(old_draw));
                break;
            }
            case Command::Op::flush: glFlush(); break;
            case Command::Op::reset_state:
                glBindVertexArray(0); glUseProgram(0); glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST);
                break;
            }
            check_gl("submit command list");
        }
        if (scene_draw_calls && scene_probe_count < 8) {
            GLint framebuffer = 0, viewport[4]{}, depth_func = 0, program = 0, ubo0 = 0;
            GLboolean depth_write = GL_FALSE, colour_mask[4]{};
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
            glGetIntegerv(GL_VIEWPORT, viewport);
            glGetIntegerv(GL_DEPTH_FUNC, &depth_func);
            glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 0, &ubo0);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_write);
            glGetBooleanv(GL_COLOR_WRITEMASK, colour_mask);
            std::cout << "Android GLES: Scene draw probe #" << scene_probe_count + 1
                      << ": draws=" << scene_draw_calls << " indices=" << scene_indices
                      << " fbo=" << framebuffer << " viewport=" << viewport[0] << "," << viewport[1]
                      << " " << viewport[2] << "x" << viewport[3]
                      << " depth=" << (glIsEnabled(GL_DEPTH_TEST) == GL_TRUE)
                      << " depthFunc=" << depth_func << " depthWrite=" << (depth_write == GL_TRUE)
                      << " colourMask=" << (colour_mask[0] == GL_TRUE) << (colour_mask[1] == GL_TRUE)
                      << (colour_mask[2] == GL_TRUE) << (colour_mask[3] == GL_TRUE)
                      << " program=" << program << " ubo0=" << ubo0 << "\n";
            ++scene_probe_count;
        }
        list.clear();
    }

    void write(const Buffer& resource, const void* data, std::size_t bytes, const char* label) override {
        const auto& b = static_cast<const GlesBuffer&>(resource);
        const GLenum target = (b.desc().bind & bind_constants) ? GL_UNIFORM_BUFFER :
                              (b.desc().bind & bind_indices) ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
        glBindBuffer(target, b.id);
        glBufferSubData(target, 0, static_cast<GLsizeiptr>(bytes), data);
        check_gl(label ? label : "write buffer");
    }
    void read(const Texture&, unsigned, const std::function<void(const std::uint8_t*, unsigned)>&,
              const char*) override {
        throw std::runtime_error("Android GLES: staging texture readback is not implemented yet");
    }
    bool removed() const override { return false; }
    bool wait_idle() override { glFinish(); return glGetError() == GL_NO_ERROR; }

private:
    std::string name_;
    std::array<GLuint, program_count> programs_{};
    GLuint vao_ = 0;
    GLuint target_framebuffer_ = 0;
    GLuint copy_read_framebuffer_ = 0;
    GLuint copy_draw_framebuffer_ = 0;
    Program current_program_ = Program::gui;
};


class TouchOverlay final {
public:
    TouchOverlay() {
        static const char* vertex =
            "#version 300 es\n"
            "layout(location=0) in vec2 position;\n"
            "void main(){ gl_Position=vec4(position,0.0,1.0); }\n";
        static const char* fragment =
            "#version 300 es\n"
            "precision mediump float;\n"
            "uniform vec4 tint;\n"
            "out vec4 colour;\n"
            "void main(){ colour=tint; }\n";
        const auto compile = [](GLenum type, const char* source) {
            GLuint shader=glCreateShader(type);
            glShaderSource(shader,1,&source,nullptr);
            glCompileShader(shader);
            GLint ok=GL_FALSE; glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
            if(!ok){ glDeleteShader(shader); throw std::runtime_error("Android GLES: touch overlay shader compilation failed"); }
            return shader;
        };
        const GLuint vs=compile(GL_VERTEX_SHADER,vertex);
        const GLuint fs=compile(GL_FRAGMENT_SHADER,fragment);
        program_=glCreateProgram();
        glAttachShader(program_,vs); glAttachShader(program_,fs); glLinkProgram(program_);
        glDeleteShader(vs); glDeleteShader(fs);
        GLint linked=GL_FALSE; glGetProgramiv(program_,GL_LINK_STATUS,&linked);
        if(!linked){ glDeleteProgram(program_); program_=0; throw std::runtime_error("Android GLES: touch overlay program link failed"); }
        tint_=glGetUniformLocation(program_,"tint");
        glGenVertexArrays(1,&vao_); glGenBuffers(1,&vbo_);
        if(!vao_||!vbo_) throw std::runtime_error("Android GLES: touch overlay buffers unavailable");
    }
    ~TouchOverlay(){ if(vbo_)glDeleteBuffers(1,&vbo_); if(vao_)glDeleteVertexArrays(1,&vao_); if(program_)glDeleteProgram(program_); }
    void draw(unsigned width,unsigned height) {
        if(width<1||height<1)return;
        TouchOverlayState overlay_state{};
        { std::lock_guard<std::mutex> lock(g_touch_overlay_mutex); overlay_state = g_touch_overlay_state; }
        const auto layout_settings = touch_layout::get_settings();
        GLint old_program=0,old_vao=0,old_array=0,old_viewport[4]{},old_src_rgb=0,old_dst_rgb=0,old_src_alpha=0,old_dst_alpha=0,old_eq_rgb=0,old_eq_alpha=0;
        GLint old_draw_framebuffer=0,old_read_framebuffer=0,old_scissor_box[4]{};
        GLboolean old_depth_mask=GL_TRUE;
        glGetIntegerv(GL_CURRENT_PROGRAM,&old_program); glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&old_vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&old_array); glGetIntegerv(GL_VIEWPORT,old_viewport);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&old_draw_framebuffer);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&old_read_framebuffer);
        glGetIntegerv(GL_SCISSOR_BOX,old_scissor_box);
        glGetBooleanv(GL_DEPTH_WRITEMASK,&old_depth_mask);
        glGetIntegerv(GL_BLEND_SRC_RGB,&old_src_rgb); glGetIntegerv(GL_BLEND_DST_RGB,&old_dst_rgb);
        glGetIntegerv(GL_BLEND_SRC_ALPHA,&old_src_alpha); glGetIntegerv(GL_BLEND_DST_ALPHA,&old_dst_alpha);
        glGetIntegerv(GL_BLEND_EQUATION_RGB,&old_eq_rgb); glGetIntegerv(GL_BLEND_EQUATION_ALPHA,&old_eq_alpha);
        const GLboolean blend=glIsEnabled(GL_BLEND),depth=glIsEnabled(GL_DEPTH_TEST),scissor=glIsEnabled(GL_SCISSOR_TEST),cull=glIsEnabled(GL_CULL_FACE);
        glBindFramebuffer(GL_FRAMEBUFFER,0); glViewport(0,0,(GLsizei)width,(GLsizei)height);
        glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND); glBlendEquation(GL_FUNC_ADD); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(program_); glBindVertexArray(vao_); glBindBuffer(GL_ARRAY_BUFFER,vbo_);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,2*sizeof(float),nullptr);
        const auto circle=[&](float cx,float cy,float radius,float r,float g,float b,float a) {
            std::vector<float> v; v.reserve(2*22);
            v.push_back(2.0F*cx/width-1.0F); v.push_back(1.0F-2.0F*cy/height);
            for(int i=0;i<=20;++i){ const float angle=6.28318530718F*float(i)/20.0F;
                const float x=cx+std::cos(angle)*radius,y=cy+std::sin(angle)*radius;
                v.push_back(2.0F*x/width-1.0F); v.push_back(1.0F-2.0F*y/height); }
            glBufferData(GL_ARRAY_BUFFER,(GLsizeiptr)(v.size()*sizeof(float)),v.data(),GL_STREAM_DRAW);
            glUniform4f(tint_,r,g,b,a*std::clamp(layout_settings.opacity,0.2F,1.0F)); glDrawArrays(GL_TRIANGLE_FAN,0,(GLsizei)(v.size()/2));
        };
        const auto pad_button=[&](float x,float y,float radius,bool pressed=false){
            circle(x,y,radius,pressed?0.22F:0.72F,pressed?0.92F:0.82F,pressed?1.0F:0.94F,pressed?0.66F:0.24F);
            circle(x,y,radius*0.72F,pressed?0.04F:0.08F,pressed?0.34F:0.12F,pressed?0.48F:0.18F,pressed?0.82F:0.38F);
            if(pressed) circle(x,y,radius*1.12F,0.32F,0.92F,1.0F,0.28F);
        };
        // Compact 5x7 labels are drawn as GLES quads, avoiding a font dependency
        // and keeping the on-screen controls readable on Android's high-DPI display.
        const auto glyph=[](char c)->std::array<unsigned char,7>{
            switch(c){
            case 'A':return {14,17,17,31,17,17,17}; case 'C':return {14,17,16,16,16,17,14};
            case 'D':return {30,17,17,17,17,17,30}; case 'E':return {31,16,16,30,16,16,31};
            case 'I':return {31,4,4,4,4,4,31}; case 'L':return {16,16,16,16,16,16,31};
            case 'N':return {17,25,25,21,19,19,17}; case 'Q':return {14,17,17,17,21,18,13};
            case 'R':return {30,17,17,30,20,18,17}; case 'S':return {15,16,16,14,1,1,30};
            case 'T':return {31,4,4,4,4,4,4}; case 'U':return {17,17,17,17,17,17,14};
            case 'X':return {17,17,10,4,10,17,17}; case '1':return {4,12,4,4,4,4,14};
            case '2':return {14,17,1,2,4,8,31}; case '3':return {30,1,1,14,1,1,30};
            default:return {};
            }
        };
        const auto label=[&](float cx,float cy,float pixel,const char* value){
            std::vector<float> vertices;
            const std::string text(value);
            const float advance=pixel*6.0F;
            const float start=cx-(float(text.size())*advance-pixel)*0.5F;
            const float top=cy-pixel*3.5F;
            for(std::size_t ci=0;ci<text.size();++ci){
                const auto rows=glyph(text[ci]);
                for(int row=0;row<7;++row)for(int col=0;col<5;++col){
                    if((rows[static_cast<std::size_t>(row)]&(1U<<(4-col)))==0)continue;
                    const float x0=start+float(ci)*advance+float(col)*pixel;
                    const float y0=top+float(row)*pixel;
                    const float x1=x0+pixel*0.88F,y1=y0+pixel*0.88F;
                    const float x0n=2.0F*x0/width-1.0F,x1n=2.0F*x1/width-1.0F;
                    const float y0n=1.0F-2.0F*y0/height,y1n=1.0F-2.0F*y1/height;
                    vertices.insert(vertices.end(),{x0n,y0n,x1n,y0n,x1n,y1n,x0n,y0n,x1n,y1n,x0n,y1n});
                }
            }
            if(vertices.empty())return;
            glBufferData(GL_ARRAY_BUFFER,(GLsizeiptr)(vertices.size()*sizeof(float)),vertices.data(),GL_STREAM_DRAW);
            glUniform4f(tint_,0.96F,0.99F,1.0F,std::clamp(layout_settings.opacity,0.2F,1.0F));
            glDrawArrays(GL_TRIANGLES,0,(GLsizei)(vertices.size()/2));
        };
        const float unit=std::min((float)width,(float)height);
        const float r=unit*0.052F*std::clamp(layout_settings.button_scale,touch_layout::control_scale_min,touch_layout::control_scale_max);
        // Left D-pad cluster, matching the upper-left touch zone.
        const float dr=r*0.96F;
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_up).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_up).y,dr,(overlay_state.pressed_buttons&omega::ds2::up)!=0); // Up
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_right).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_right).y,dr,(overlay_state.pressed_buttons&omega::ds2::right)!=0); // Right
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_down).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_down).y,dr,(overlay_state.pressed_buttons&omega::ds2::down)!=0); // Down
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_left).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_left).y,dr,(overlay_state.pressed_buttons&omega::ds2::left)!=0); // Left
        // Face-button diamond, positioned inside the matching touch zones.
        const float fr=r*0.96F;
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::face_triangle).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_triangle).y,fr,(overlay_state.pressed_buttons&omega::ds2::triangle)!=0); // Triangle
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::face_circle).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_circle).y,fr,(overlay_state.pressed_buttons&omega::ds2::circle)!=0); // Circle
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::face_cross).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_cross).y,fr,(overlay_state.pressed_buttons&omega::ds2::cross)!=0); // Cross
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::face_square).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_square).y,fr,(overlay_state.pressed_buttons&omega::ds2::square)!=0); // Square
        const float glyph_size=unit*0.0045F;
        label(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_up).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_up).y,glyph_size,"U");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_right).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_right).y,glyph_size,"R");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_down).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_down).y,glyph_size,"D");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::dpad_left).x,height*touch_layout::position(layout_settings, touch_layout::Control::dpad_left).y,glyph_size,"L");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::face_triangle).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_triangle).y,glyph_size,"TRI");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::face_circle).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_circle).y,glyph_size,"CIR");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::face_cross).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_cross).y,glyph_size,"X");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::face_square).x,height*touch_layout::position(layout_settings, touch_layout::Control::face_square).y,glyph_size,"SQ");
        // Analog stick wells and neutral thumb pads.
        const float sr=unit*0.085F*std::clamp(layout_settings.stick_scale,touch_layout::control_scale_min,touch_layout::control_scale_max);
        circle(width*touch_layout::position(layout_settings, touch_layout::Control::left_stick).x,height*touch_layout::position(layout_settings, touch_layout::Control::left_stick).y,sr,0.78F,0.86F,0.96F,overlay_state.left_stick_active?0.38F:0.20F);
        circle(width*touch_layout::position(layout_settings, touch_layout::Control::right_stick).x,height*touch_layout::position(layout_settings, touch_layout::Control::right_stick).y,sr,0.78F,0.86F,0.96F,overlay_state.right_stick_active?0.38F:0.20F);
        const float stick_travel=sr*0.42F;
        const float lcx=width*touch_layout::position(layout_settings, touch_layout::Control::left_stick).x+overlay_state.left_x*stick_travel;
        const float lcy=height*touch_layout::position(layout_settings, touch_layout::Control::left_stick).y+overlay_state.left_y*stick_travel;
        const float rcx=width*touch_layout::position(layout_settings, touch_layout::Control::right_stick).x+overlay_state.right_x*stick_travel;
        const float rcy=height*touch_layout::position(layout_settings, touch_layout::Control::right_stick).y+overlay_state.right_y*stick_travel;
        circle(lcx,lcy,sr*0.58F,overlay_state.left_stick_active?0.18F:0.10F,overlay_state.left_stick_active?0.62F:0.15F,overlay_state.left_stick_active?0.92F:0.22F,overlay_state.left_stick_active?0.88F:0.56F);
        circle(rcx,rcy,sr*0.58F,overlay_state.right_stick_active?0.18F:0.10F,overlay_state.right_stick_active?0.62F:0.15F,overlay_state.right_stick_active?0.92F:0.22F,overlay_state.right_stick_active?0.88F:0.56F);
        label(width*touch_layout::position(layout_settings, touch_layout::Control::left_stick).x,height*touch_layout::position(layout_settings, touch_layout::Control::left_stick).y+sr*0.76F,glyph_size,"L");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::right_stick).x,height*touch_layout::position(layout_settings, touch_layout::Control::right_stick).y+sr*0.76F,glyph_size,"R");
        // Four separate shoulder buttons: L2/L1 on the left, R1/R2 on the right.
        const float pillh=unit*0.040F*std::clamp(layout_settings.bumper_scale,touch_layout::control_scale_min,touch_layout::control_scale_max);
        const auto shoulder=[&](touch_layout::Control control,std::uint16_t mask){const auto point=touch_layout::position(layout_settings,control);const bool down=(overlay_state.pressed_buttons&mask)!=0;circle(width*point.x,height*point.y,pillh,down?0.18F:0.75F,down?0.72F:0.84F,down?1.0F:0.96F,down?0.86F:0.34F);};
        shoulder(touch_layout::Control::shoulder_l2,omega::ds2::l2); shoulder(touch_layout::Control::shoulder_l1,omega::ds2::l1);
        shoulder(touch_layout::Control::shoulder_r1,omega::ds2::r1); shoulder(touch_layout::Control::shoulder_r2,omega::ds2::r2);
        const float shoulder_text=unit*0.0045F;
        const auto shoulder_label=[&](touch_layout::Control control,const char* value){const auto point=touch_layout::position(layout_settings,control);label(width*point.x,height*point.y,shoulder_text,value);};
        shoulder_label(touch_layout::Control::shoulder_l2,"L2");
        shoulder_label(touch_layout::Control::shoulder_l1,"L1");
        shoulder_label(touch_layout::Control::shoulder_r1,"R1");
        shoulder_label(touch_layout::Control::shoulder_r2,"R2");
        // Dedicated L3/R3 click targets, separate from analog movement zones.
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::left_stick_click).x,height*touch_layout::position(layout_settings, touch_layout::Control::left_stick_click).y,fr,(overlay_state.pressed_buttons&omega::ds2::l3)!=0);
        pad_button(width*touch_layout::position(layout_settings, touch_layout::Control::right_stick_click).x,height*touch_layout::position(layout_settings, touch_layout::Control::right_stick_click).y,fr,(overlay_state.pressed_buttons&omega::ds2::r3)!=0);
        label(width*touch_layout::position(layout_settings, touch_layout::Control::left_stick_click).x,height*touch_layout::position(layout_settings, touch_layout::Control::left_stick_click).y,glyph_size,"L3");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::right_stick_click).x,height*touch_layout::position(layout_settings, touch_layout::Control::right_stick_click).y,glyph_size,"R3");
        // Select and Start remain centered above the face controls and light while held.
        const bool select_down=(overlay_state.pressed_buttons&omega::ds2::select)!=0;
        const bool start_down=(overlay_state.pressed_buttons&omega::ds2::start)!=0;
        circle(width*touch_layout::position(layout_settings, touch_layout::Control::select).x,height*touch_layout::position(layout_settings, touch_layout::Control::select).y,pillh*1.25F,select_down?0.18F:0.75F,select_down?0.72F:0.84F,select_down?1.0F:0.96F,select_down?0.86F:0.32F);
        circle(width*touch_layout::position(layout_settings, touch_layout::Control::start).x,height*touch_layout::position(layout_settings, touch_layout::Control::start).y,pillh*1.25F,start_down?0.18F:0.75F,start_down?0.72F:0.84F,start_down?1.0F:0.96F,start_down?0.86F:0.32F);
        label(width*touch_layout::position(layout_settings, touch_layout::Control::select).x,height*touch_layout::position(layout_settings, touch_layout::Control::select).y,unit*0.0030F,"SEL");
        label(width*touch_layout::position(layout_settings, touch_layout::Control::start).x,height*touch_layout::position(layout_settings, touch_layout::Control::start).y,unit*0.0030F,"ST");
        if (android_touch_layout_edit_mode()) {
            constexpr std::array<touch_layout::Control, 18> controls{{
                touch_layout::Control::dpad_up, touch_layout::Control::dpad_right,
                touch_layout::Control::dpad_down, touch_layout::Control::dpad_left,
                touch_layout::Control::face_triangle, touch_layout::Control::face_circle,
                touch_layout::Control::face_cross, touch_layout::Control::face_square,
                touch_layout::Control::left_stick, touch_layout::Control::right_stick,
                touch_layout::Control::left_stick_click, touch_layout::Control::right_stick_click,
                touch_layout::Control::shoulder_l2, touch_layout::Control::shoulder_l1,
                touch_layout::Control::shoulder_r1, touch_layout::Control::shoulder_r2,
                touch_layout::Control::select, touch_layout::Control::start
            }};
            for (const auto control : controls) {
                const auto point = touch_layout::position(layout_settings, control);
                const float radius = unit * touch_layout::editor_hit_radius_units(layout_settings, control);
                circle(width*point.x,height*point.y,radius,0.10F,0.88F,1.0F,0.16F);
            }
            circle(width*0.50F,height*0.055F,unit*0.052F,0.10F,0.85F,0.50F,0.88F);
            label(width*0.50F,height*0.055F,unit*0.0045F,"EXIT");
        }
        glBindVertexArray((GLuint)old_vao); glBindBuffer(GL_ARRAY_BUFFER,(GLuint)old_array);
        glUseProgram((GLuint)old_program); glViewport(old_viewport[0],old_viewport[1],old_viewport[2],old_viewport[3]);
        glBlendEquationSeparate((GLenum)old_eq_rgb,(GLenum)old_eq_alpha);
        glBlendFuncSeparate((GLenum)old_src_rgb,(GLenum)old_dst_rgb,(GLenum)old_src_alpha,(GLenum)old_dst_alpha);
        if(!blend)glDisable(GL_BLEND); if(depth)glEnable(GL_DEPTH_TEST);else glDisable(GL_DEPTH_TEST);
        if(scissor)glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        if(cull)glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        glScissor(old_scissor_box[0],old_scissor_box[1],old_scissor_box[2],old_scissor_box[3]);
        glDepthMask(old_depth_mask);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,static_cast<GLuint>(old_draw_framebuffer));
        glBindFramebuffer(GL_READ_FRAMEBUFFER,static_cast<GLuint>(old_read_framebuffer));
    }
private:
    GLuint program_=0,vao_=0,vbo_=0;
    GLint tint_=-1;
};

class GlesSwapChain final : public SwapChain {
public:
    GlesSwapChain(std::shared_ptr<Device> device, gles::AndroidEglContext& context)
        : device_(std::move(device)), context_(&context) {
        if (!context_->attached())
            throw std::runtime_error("Android GLES: an attached EGL window is required");
        width_ = context_->width();
        height_ = context_->height();
    }
    void size(unsigned& width, unsigned& height, const char*) override {
        width = width_;
        height = height_;
    }
    std::shared_ptr<Texture> buffer(bool, const char*, const char*) override {
        TextureDesc desc{};
        desc.width = width_;
        desc.height = height_;
        desc.mips = 1;
        desc.layers = 1;
        desc.format = Format::rgba8;
        desc.usage = Usage::gpu;
        desc.bind = bind_target;
        desc.samples = 1;
        // The default EGL framebuffer is framebuffer zero; it is not a GL texture.
        return std::make_shared<GlesTexture>(desc);
    }
    void resize(unsigned width, unsigned height, const char*) override {
        if (width != context_->width() || height != context_->height())
            throw std::runtime_error("Android GLES: resize requires the EGL window surface to be recreated");
        width_ = width;
        height_ = height;
    }
    Presented present(unsigned, const char* label) override {
        if (!touch_overlay_disabled_) {
            try {
                if (!touch_overlay_) touch_overlay_ = std::make_unique<TouchOverlay>();
                touch_overlay_->draw(width_, height_);
            } catch (const std::exception& error) {
                // A cosmetic control overlay must never take down the game frontend.
                __android_log_print(ANDROID_LOG_ERROR, "OmegaStrain", "Touch overlay disabled: %s", error.what());
                touch_overlay_.reset();
                touch_overlay_disabled_ = true;
                while (glGetError() != GL_NO_ERROR) {}
            }
        }
        if (!context_->swap_buffers())
            throw std::runtime_error(std::string("Android GLES: EGL surface lost during ") +
                                     (label ? label : "present"));
        return Presented::ok;
    }
private:
    std::shared_ptr<Device> device_;
    gles::AndroidEglContext* context_;
    unsigned width_ = 0, height_ = 0;
    std::unique_ptr<TouchOverlay> touch_overlay_;
    bool touch_overlay_disabled_ = false;
};

}  // namespace

// Hidden/offscreen GUI captures require a separate EGL pbuffer context. The Android
// window backend does not create one yet; fail explicitly rather than leave an
// unresolved backend symbol or accidentally use a window-bound context.
std::shared_ptr<Device> create_offscreen_device(const char* label) {
    throw std::runtime_error(std::string("Android GLES: offscreen device is not available: ") +
                             (label ? label : "unnamed request"));
}

Display create_android_window_display(gles::AndroidEglContext& context) {
    context.make_current();
    Display out;
    out.backend = context.description();
    out.device = std::make_shared<GlesDevice>(out.backend);
    out.swap_chain = std::make_shared<GlesSwapChain>(out.device, context);
    out.owned = false;
    return out;
}


}  // namespace omega::gfx
