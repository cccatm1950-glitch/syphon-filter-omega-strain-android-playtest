#include "gfx_gles_shaders.hpp"

#include <stdexcept>
#include <string_view>
#include <string>
#include <vector>

namespace omega::gfx::gles {
namespace {

constexpr char scene_vertex_source[] = R"glsl(#version 300 es
precision highp float;

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec4 color;
layout(location = 4) in vec3 gore;

layout(std140) uniform SceneBlock { vec4 Scene[11]; };

out highp vec3 vNormal;
out highp vec2 vUv;
out highp vec4 vColor;
out highp vec3 vGore;
out highp vec2 vFog;

void main() {
    vec4 options = Scene[4];
    vec4 eye = Scene[5];
    vec4 up = Scene[6];
    vec4 uvOffset = Scene[8];
    vec4 fogColour = Scene[9];
    vec4 fogTerms = Scene[10];

    vec4 clipPosition =
        position.x * Scene[0] +
        position.y * Scene[1] +
        position.z * Scene[2] + Scene[3];

    float fogFactor = 255.0;
    if (fogColour.w > 0.5) {
        float q = clipPosition.w != 0.0
            ? fogTerms.y / clipPosition.w
            : (fogTerms.y < 0.0 ? -3.4e38 : 3.4e38);
        fogFactor = clamp(fogTerms.x + q, 0.0, 255.0);
    }

    // Perspective-correct interpolation of (fogFactor * w, w), followed by
    // division in the fragment shader, reproduces the original screen-linear fog.
    vFog = vec2(fogFactor * clipPosition.w, clipPosition.w);
    vNormal = normal;
    vUv = uv - uvOffset.xy;

    if (options.w > 0.5 && options.w < 1.5) {
        vec3 m = -normal;
        vec3 t = cross(up.xyz, m);
        vec3 b = cross(m, t);
        vec3 viewDirection = normalize(eye.xyz - position);
        vUv = 0.5 + 0.5 * vec2(dot(t, viewDirection), dot(b, viewDirection));
    } else if (options.w > 2.5) {
        vUv = uv - vec2(1.0 / 64.0);
    }

    vColor = color;
    vGore = gore;
    gl_Position = clipPosition;
}
)glsl";

constexpr char scene_fragment_source[] = R"glsl(#version 300 es
precision highp float;

in highp vec3 vNormal;
in highp vec2 vUv;
in highp vec4 vColor;
in highp vec3 vGore;
in highp vec2 vFog;

uniform sampler2D surfaceTexture;
layout(std140) uniform SceneBlock { vec4 Scene[11]; };
uniform vec4 omegaBlendMul;

layout(location = 0) out vec4 fragmentColor;

vec4 omegaBlend(vec4 c, vec4 multiplier) {
    float useMultiplierAlpha = step(0.0, multiplier.a);
    c.rgb *= multiplier.rgb;
    c.a = c.a * (1.0 - useMultiplierAlpha) + multiplier.a * useMultiplierAlpha;
    return c;
}

void main() {
    vec4 options = Scene[4];
    vec4 alphaTest = Scene[7];
    vec4 fogColour = Scene[9];

    if (options.y > 0.5) {
        fragmentColor = omegaBlend(vec4(1.0, 0.35, 0.05, 1.0), omegaBlendMul);
        return;
    }

    vec4 color = vColor;
    vec4 texel = vec4(1.0);
    if (options.x > 0.5) {
        texel = texture(surfaceTexture, vUv);
        color *= texel;
    }

    bool raw = alphaTest.z > 0.5;
    if (alphaTest.w > 0.5) {
        float alphaTop = ceil(color.a * 127.5 - 0.001);
        float alphaScaled = floor(alphaTop * (alphaTest.w - 1.0) / 128.0);
        bool passed = alphaScaled >= alphaTest.x;
        if (passed == (alphaTest.y > 0.5)) discard;
        color.a = alphaScaled / 128.0;
    } else if (alphaTest.x >= 0.0) {
        bool passed = round(color.a * (raw ? 255.0 : 127.5)) > alphaTest.x;
        if (passed == (alphaTest.y > 0.5)) discard;
    }

    float normalLengthSquared = dot(vNormal, vNormal);
    float lighting = 0.28;
    vec3 rgb = color.rgb;
    if (options.z <= 0.5) {
        if (normalLengthSquared > 0.00001) {
            lighting += 0.72 * abs(dot(
                vNormal * inversesqrt(normalLengthSquared),
                normalize(vec3(-0.35, 0.5, 0.8))));
        }
        rgb *= lighting;
    }

    if (any(greaterThan(vGore, vec3(0.0)))) {
        vec3 lit = vColor.rgb * (options.z <= 0.5 ? lighting : 1.0);
        rgb = max(lit - vGore, vec3(0.0)) * texel.rgb;
    }

    if (fogColour.w > 0.5) {
        rgb = mix(fogColour.rgb, clamp(rgb, 0.0, 1.0),
                  (vFog.x / vFog.y) / 255.0);
    }

    if (raw) {
        float alpha128 = color.a * 255.0 / 128.0;
        fragmentColor = omegaBlend(vec4(
            clamp(clamp(rgb, 0.0, 1.0) * alpha128, 0.0, 1.0),
            clamp(alpha128, 0.0, 1.0)), omegaBlendMul);
        return;
    }

    fragmentColor = omegaBlend(clamp(vec4(rgb, color.a), 0.0, 1.0), omegaBlendMul);
}
)glsl";

std::string shader_log(GLuint shader) {
    GLint length = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) return {};
    std::vector<char> log(static_cast<std::size_t>(length), '\0');
    GLsizei written = 0;
    glGetShaderInfoLog(shader, length, &written, log.data());
    return std::string(log.data(), static_cast<std::size_t>(written));
}

std::string program_log(GLuint program) {
    GLint length = 0;
    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) return {};
    std::vector<char> log(static_cast<std::size_t>(length), '\0');
    GLsizei written = 0;
    glGetProgramInfoLog(program, length, &written, log.data());
    return std::string(log.data(), static_cast<std::size_t>(written));
}

GLuint compile_shader(GLenum type, const char* source, const char* label, const char* define = nullptr) {
    const GLuint shader = glCreateShader(type);
    if (!shader) throw std::runtime_error(std::string("GLES could not create ") + label);

    std::string specializedSource;
    const char* shaderSource = source;
    if (define && *define) {
        const std::size_t versionEnd = std::char_traits<char>::length("#version 300 es");
        specializedSource.reserve(std::char_traits<char>::length(source) + std::char_traits<char>::length(define) + 2);
        specializedSource.append(source, versionEnd);
        specializedSource.push_back('\n');
        specializedSource.append(define);
        specializedSource.append(source + versionEnd);
        shaderSource = specializedSource.c_str();
    }
    glShaderSource(shader, 1, &shaderSource, nullptr);
    glCompileShader(shader);

    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled != GL_TRUE) {
        const std::string log = shader_log(shader);
        glDeleteShader(shader);
        throw std::runtime_error(std::string("GLES ") + label + " compilation failed: " + log);
    }
    return shader;
}

constexpr char shadow_buffer_vertex_source[] = R"glsl(#version 300 es
precision highp float;
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 uv;
layout(location=3) in vec4 color;
layout(location=4) in vec3 gore;
layout(std140) uniform ShadowBlock { vec4 Shadow[8]; };
out highp vec2 vUv;
out highp vec4 vColor;
void main() {
    vec4 X = position.x * Shadow[0] + position.y * Shadow[1] +
             position.z * Shadow[2] + Shadow[3];
    vec4 scale = Shadow[4];
    vec4 offset = Shadow[5];
    gl_Position = vec4((2.0 * offset.x - 1.0) * X.w + 2.0 * scale.x * X.x,
                       (1.0 - 2.0 * offset.y) * X.w - 2.0 * scale.y * X.y,
                       0.5 * X.w, X.w);
    vUv = uv;
    vColor = color;
}
)glsl";

constexpr char shadow_buffer_fragment_source[] = R"glsl(#version 300 es
precision highp float;
in highp vec2 vUv;
in highp vec4 vColor;
uniform sampler2D surfaceTexture;
layout(std140) uniform ShadowBlock { vec4 Shadow[8]; };
layout(location=0) out vec4 fragmentColor;
void main() {
    vec4 params = Shadow[7];
    if (params.y < 1.5) {
        fragmentColor = vec4(params.xxx, 128.0 / 255.0);
        return;
    }
    vec4 color = vColor;
    if (params.w > 0.5) color *= texture(surfaceTexture, vUv);
    fragmentColor = vec4(clamp(color.rgb, 0.0, 1.0),
                         clamp(color.a, 0.0, 1.0) * 128.0 / 255.0);
}
)glsl";

constexpr char shadow_receiver_vertex_source[] = R"glsl(#version 300 es
precision highp float;
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 uv;
layout(location=3) in vec4 color;
layout(location=4) in vec3 gore;
layout(std140) uniform SceneBlock { vec4 Scene[11]; };
layout(std140) uniform ShadowBlock { vec4 Shadow[8]; };
out highp vec4 vX;
out highp float vIntensityW;
out highp float vW;
out highp vec3 vNormal;
void main() {
    vec4 clipPosition = position.x * Scene[0] + position.y * Scene[1] +
                        position.z * Scene[2] + Scene[3];
    vX = position.x * Shadow[0] + position.y * Shadow[1] +
         position.z * Shadow[2] + Shadow[3];
    vec4 scale = Shadow[4];
    vec4 offset = Shadow[5];
    vec4 params = Shadow[7];
    float intensity = params.y > 2.5 ? trunc(offset.z) : trunc(offset.z + scale.z * vX.z / vX.w);
    vIntensityW = intensity * clipPosition.w;
    vW = clipPosition.w;
    vNormal = normal;
    gl_Position = clipPosition;
}
)glsl";

constexpr char shadow_receiver_fragment_source[] = R"glsl(#version 300 es
precision highp float;
in highp vec4 vX;
in highp float vIntensityW;
in highp float vW;
in highp vec3 vNormal;
uniform sampler2DArray shadowBuffers;
uniform sampler2D projectorTexture;
layout(std140) uniform ShadowBlock { vec4 Shadow[8]; };
layout(location=0) out vec4 fragmentColor;
void main() {
    vec4 scale = Shadow[4];
    vec4 offset = Shadow[5];
    vec4 facing = Shadow[6];
    vec4 params = Shadow[7];
    if (any(greaterThan(abs(vX.xyz), vec3(abs(vX.w))))) discard;
    if (dot(facing.xyz, vNormal) >= 0.0) discard;
    float inputIntensity = vIntensityW / vW;
    vec2 uv = offset.xy + scale.xy * vX.xy / vX.w;
    if (params.y > 2.5) {
        vec4 t = round(texture(projectorTexture, uv) * 255.0);
        float raw = params.w > 0.5 ? t.a : (t.a >= 254.5 ? 128.0 : floor(t.a / 2.0));
        float a3 = floor(raw * floor(inputIntensity) / 128.0);
        if (a3 <= 0.0) discard;
        fragmentColor = vec4(floor(t.rgb * a3 / 128.0) / 255.0, 0.0);
        return;
    }
    float layer = clamp(round(params.z), 0.0, 31.0);
    vec4 texel = round(texture(shadowBuffers, vec3(uv, layer)) * 255.0);
    float intensity = floor(inputIntensity);
    float alpha = floor(texel.a * intensity / 128.0);
    if (alpha <= 0.0) discard;
    if (params.y < 1.5) {
        fragmentColor = vec4(floor(texel.rgb * intensity / 128.0) / 255.0, 0.0);
        return;
    }
    fragmentColor = vec4(texel.rgb / 255.0, min(alpha / 128.0, 1.0));
}
)glsl";

GLuint link_program(const char* vertex_source, const char* fragment_source, const char* label) {
    const std::string vertex_label = std::string(label) + " vertex shader";
    const GLuint vertex = compile_shader(GL_VERTEX_SHADER, vertex_source, vertex_label.c_str());
    GLuint fragment = 0;
    GLuint program = 0;
    try {
        const std::string fragment_label = std::string(label) + " fragment shader";
        fragment = compile_shader(GL_FRAGMENT_SHADER, fragment_source, fragment_label.c_str());
        program = glCreateProgram();
        if (!program) throw std::runtime_error(std::string("GLES could not create ") + label + " program");
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE)
            throw std::runtime_error(std::string("GLES ") + label + " program link failed: " + program_log(program));
        glDetachShader(program, vertex);
        glDetachShader(program, fragment);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        return program;
    } catch (...) {
        if (program) glDeleteProgram(program);
        if (fragment) glDeleteShader(fragment);
        glDeleteShader(vertex);
        throw;
    }
}

}  // namespace

GLuint create_scene_model_program(SceneAlphaVariant variant) {
    const char* alphaDefine = nullptr;
    switch (variant) {
        case SceneAlphaVariant::normal: break;
        case SceneAlphaVariant::no_test: alphaDefine = "#define OMEGA_NO_ALPHA_TEST 1\n"; break;
        case SceneAlphaVariant::man_fail: alphaDefine = "#define OMEGA_MAN_ALPHA_FAIL 1\n"; break;
    }

    const GLuint vertex = compile_shader(GL_VERTEX_SHADER, scene_vertex_source, "scene vertex shader");
    GLuint fragment = 0;
    GLuint program = 0;
    try {
        fragment = compile_shader(GL_FRAGMENT_SHADER, scene_fragment_source, "scene fragment shader", alphaDefine);
        program = glCreateProgram();
        if (!program) throw std::runtime_error("GLES could not create scene-model program");

        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);

        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE) {
            throw std::runtime_error("GLES scene-model program link failed: " + program_log(program));
        }

        glDetachShader(program, vertex);
        glDetachShader(program, fragment);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        return program;
    } catch (...) {
        if (program) glDeleteProgram(program);
        if (fragment) glDeleteShader(fragment);
        glDeleteShader(vertex);
        throw;
    }
}

GLuint create_shadow_buffer_program() {
    return link_program(shadow_buffer_vertex_source, shadow_buffer_fragment_source, "shadow-buffer");
}

GLuint create_shadow_receiver_program() {
    return link_program(shadow_receiver_vertex_source, shadow_receiver_fragment_source, "shadow-receiver");
}

namespace {
constexpr char gui_vertex_source[] = R"glsl(#version 300 es
precision highp float;
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 colour;
layout(location = 3) in vec2 depth;
out highp vec2 vUv;
out highp vec4 vColour;
void main() {
    gl_Position = vec4(position.x / 320.0, position.y / 224.0, depth.x, depth.y);
    vUv = uv;
    vColour = colour;
}
)glsl";

constexpr char gui_fragment_source[] = R"glsl(#version 300 es
precision highp float;
in highp vec2 vUv;
in highp vec4 vColour;
uniform sampler2D imageTexture;
layout(location = 0) out vec4 fragmentColor;
void main() {
    fragmentColor = clamp(texture(imageTexture, vUv) * vColour, 0.0, 1.0);
}
)glsl";
}  // namespace

GLuint create_gui_program() {
    const GLuint vertex = compile_shader(GL_VERTEX_SHADER, gui_vertex_source, "GUI vertex shader");
    GLuint fragment = 0;
    GLuint program = 0;
    try {
        fragment = compile_shader(GL_FRAGMENT_SHADER, gui_fragment_source, "GUI fragment shader");
        program = glCreateProgram();
        if (!program) throw std::runtime_error("GLES could not create GUI program");
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE)
            throw std::runtime_error("GLES GUI program link failed: " + program_log(program));
        glDetachShader(program, vertex);
        glDetachShader(program, fragment);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        return program;
    } catch (...) {
        if (program) glDeleteProgram(program);
        if (fragment) glDeleteShader(fragment);
        glDeleteShader(vertex);
        throw;
    }
}

}  // namespace omega::gfx::gles
