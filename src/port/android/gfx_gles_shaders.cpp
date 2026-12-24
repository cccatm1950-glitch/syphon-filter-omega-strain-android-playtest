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
