"""PICA200 effects upstream's renderer lacks, in the runtime of the menu, its applets and installed titles
(applied last by prepare_runtime.py): the clip plane, flat shading, logic ops, cube textures, shadow maps
(rendering them and sampling them, 2D and cube).

Shadow maps: a colour buffer whose 32 bits are a 24-bit depth (R high, G, B low) and 8 bits of light (A,
255 = lit). A fragment whose combined green is 0 is an occluder: it keeps the nearest depth. Any other is
penumbra: in front of the stored depth it keeps the smallest light. The GPU has no such blending, so a map
has a depth buffer of its own (seeded from the map when something else wrote it) and each draw goes out
twice: occluders with the depth test, then penumbra with MIN blending.

Gas (GPUREG_COLOR_OPERATION mode 1, fog mode 7) is in pica_gas.py.
"""
from pica_gas import gas

SEED_SHADER = """#version 450
// a shadow map's own depth buffer, from the depth in its colours (see pica_effects.py)
layout(set = 2, binding = 0) uniform sampler2D map;
void main() {
    ivec3 c = ivec3(texelFetch(map, ivec2(gl_FragCoord.xy), 0).rgb * 255.0 + 0.5);
    gl_FragDepth = float(c.r << 16 | c.g << 8 | c.b) / 16777215.0;
}
"""


def pica_effects(edit):
    triangles(edit)
    textures(edit)
    shader(edit)
    renderer(edit)
    gas(edit)


def triangles(edit):
    # both renderers: the user clip plane cuts triangles in clip space; flat shading takes the last vertex's colour
    edit("video/pica.cpp",
         ("void emit_triangle(const Vertex &v0, const Vertex &v1, const Vertex &v2) {\n",
          """void submit_triangle(const Vertex &v0, const Vertex &v1, const Vertex &v2) {
    const bool flat = regs[0x058] & 1, clip = regs[0x047] & 1;
    if (!flat && !clip) return draw_triangle(v0, v1, v2);
    Vertex in[3] = {v0, v1, v2};
    if (flat)
        for (int i = 0; i < 2; i++) std::memcpy(&in[i].a[COLOR], &in[2].a[COLOR], 4 * sizeof(float));
    if (!clip) return draw_triangle(in[0], in[1], in[2]);
    float side[3];
    for (int i = 0; i < 3; i++) {
        side[i] = 0;
        for (int c = 0; c < 4; c++) side[i] += f24(regs[0x048 + c]) * in[i].a[POS + c];
    }
    Vertex out[4];
    int n = 0;
    for (int i = 0; i < 3; i++) {
        const int j = (i + 1) % 3;
        if (side[i] >= 0) out[n++] = in[i];
        if ((side[i] >= 0) == (side[j] >= 0)) continue;
        const float t = side[i] / (side[i] - side[j]);
        for (int k = 0; k < SEMANTIC_COUNT; k++) out[n].a[k] = in[i].a[k] + t * (in[j].a[k] - in[i].a[k]);
        n++;
    }
    for (int i = 2; i < n; i++) draw_triangle(out[0], out[i - 1], out[i]);
}

void emit_triangle(const Vertex &v0, const Vertex &v1, const Vertex &v2) {
"""),
         ("    if (!deferring) return draw_triangle(v0, v1, v2);\n", "    if (!deferring) return submit_triangle(v0, v1, v2);\n"),
         ("i += 3) draw_triangle(deferred[i], deferred[i + 1], deferred[i + 2]);",
          "i += 3) submit_triangle(deferred[i], deferred[i + 1], deferred[i + 2]);"))


def textures(edit):
    edit("video/internal.h",
         ("    float lod_bias = 0;\n};\n",
          "    float lod_bias = 0;\n    uint32_t type = 0; // unit 0: 0 2D, 1 cube, 2 shadow, 3 projected, 4 shadow cube\n};\n"))
    edit("video/texture.cpp",
         ("    if (unit == 0 && ((param >> 28) & 7) != 0 && ((param >> 28) & 7) != 3) { // cube/shadow: TODO\n",
          """    if (unit == 0) t.type = (param >> 28) & 7;
    if (t.type == 5) return Texture{}; // disabled
    if (t.type > 5 || ((t.type == 1 || t.type == 2 || t.type == 4) && !gpu::active())) { // the software renderer
"""),
         ("        const uint32_t type = (param >> 28) & 7;\n", "        const uint32_t type = t.type;\n"),
         ("not drawn yet (format %u)\", names[type], regs[UNIT_FORMAT[0]] & 0xF);\n        return t;",
          "not drawn yet (format %u)\", names[type], regs[UNIT_FORMAT[0]] & 0xF);\n        return Texture{};"),
         ("        while (n <= t.max_level && w >= 16 && h >= 16) {",
          "        while ((t.type == 0 || t.type == 1 || t.type == 3) && n <= t.max_level && w >= 16 && h >= 16) {"))
    if '"gpu/gpu.h"' not in edit.read("video/texture.cpp"):
        edit("video/texture.cpp", ('#include "internal.h"\n', '#include "internal.h"\n#include "gpu/gpu.h"\n'))


def shader(edit):
    (edit.src / "video" / "gpu" / "shaders" / "shadow_seed.frag").write_text(SEED_SHADER, encoding="utf-8")
    edit("video/gpu/shaders/pica.frag",
         ("layout(set = 3, binding = 0) uniform Frag {",
          "layout(set = 2, binding = 4) uniform sampler2D behind; // the target before this draw, when `effect` reads it\n\n"
          "layout(set = 3, binding = 0) uniform Frag {"),
         ("    ivec4 proctex_noise; // 0xA9, 0xAA, 0xAB\n",
          """    ivec4 proctex_noise; // 0xA9, 0xAA, 0xAB
    ivec4 effect;        // x: texture unit 0's type (1 cube, 2 shadow, 4 shadow cube), y: shadow bias, z: not perspective
                         // (a cube's: y: level bias * 256, z: lowest level | highest << 8, 0 without levels),
                         // w: 1 logic op (bits 4-7 which), 2 shadow map's occluders, 3 its penumbra
    vec4 penumbra;       // x: constant, y: factor of the depth ratio
"""),
         ("// ---- fragment lighting ----\n",
          r"""// ---- cube and shadow textures ----

// a direction's place in a face, and how far along the face's axis it goes
vec2 cube_on(vec3 r, int face, out float major) {
    vec2 c;
    if (face < 2) major = abs(r.x), c = vec2(face == 1 ? r.z : -r.z, -r.y);
    else if (face < 4) major = abs(r.y), c = vec2(r.x, face == 3 ? -r.z : r.z);
    else major = abs(r.z), c = vec2(face == 5 ? -r.x : r.x, -r.y);
    return major > 0.0 ? (c / major + 1.0) * 0.5 : vec2(0.5);
}
// a direction's face (+X -X +Y -Y +Z -Z) and place in it; the faces are 3 x 2 in tex0
vec2 cube_place(vec3 r, out int face, out float major) {
    vec3 a = abs(r);
    if (a.x >= a.y && a.x >= a.z) face = r.x < 0.0 ? 1 : 0;
    else if (a.y >= a.z) face = r.y < 0.0 ? 3 : 2;
    else face = r.z < 0.0 ? 5 : 4;
    return cube_on(r, face, major);
}

vec4 sample_cube(vec3 r) {
    if ((flags.y & 1) == 0) return vec4(0.0);
    vec3 dx = dFdx(r), dy = dFdy(r);
    int face;
    float major, other;
    vec2 at = cube_place(r, face, major);
    vec2 size = vec2(textureSize(tex0, 0)) / vec2(3.0, 2.0);
    // how many texels a pixel covers, on this face (its neighbour may be on another): the mip level
    vec2 tx = (cube_on(r + dx, face, other) - at) * size, ty = (cube_on(r + dy, face, other) - at) * size;
    float lod = 0.5 * log2(max(max(dot(tx, tx), dot(ty, ty)), 1e-12)) + float(effect.y) / 256.0;
    if (effect.z == 0) lod = 0.0;
    else lod = clamp(lod, float(effect.z & 255), float(effect.z >> 8));
    vec2 edge = 0.5 * exp2(ceil(max(lod, 0.0))) / size; // the faces are neighbours in tex0: keep inside
    at = clamp(vec2(at.x, 1.0 - at.y), edge, 1.0 - edge);
    return textureLod(tex0, (vec2(face % 3, face / 3) + at) / vec2(3.0, 2.0), lod);
}

float shadow_texel(ivec2 p, ivec2 origin, ivec2 size, int z) {
    if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, size))) return 1.0;
    ivec4 c = ivec4(texelFetch(tex0, origin + p, 0) * 255.0 + 0.5);
    return (c.r << 16 | c.g << 8 | c.b) <= z ? 0.0 : float(c.a) / 255.0;
}

vec4 sample_shadow(vec3 r) {
    if ((flags.y & 1) == 0) return vec4(0.0);
    vec2 at = r.xy;
    float depth = abs(r.z);
    ivec2 size = textureSize(tex0, 0), origin = ivec2(0);
    if (effect.x == 4) {
        int face;
        at = cube_place(r, face, depth);
        size /= ivec2(3, 2);
        origin = ivec2(face % 3, face / 3) * size;
    } else if (effect.z == 0 && r.z != 0.0) {
        at /= r.z;
    }
    int z = max(min(int(min(depth, 1.0) * 16777215.0), 0xFFFFFF) - effect.y, 0);
    vec2 texel = vec2(at.x, 1.0 - at.y) * vec2(size) - 0.5;
    vec2 low = floor(texel), part = texel - low;
    ivec2 p = ivec2(low);
    float a = shadow_texel(p, origin, size, z), b = shadow_texel(p + ivec2(1, 0), origin, size, z);
    float c = shadow_texel(p + ivec2(0, 1), origin, size, z), d = shadow_texel(p + ivec2(1, 1), origin, size, z);
    return vec4(mix(mix(a, b, part.x), mix(c, d, part.x), part.y));
}

ivec4 logic_op(int op, ivec4 s, ivec4 d) {
    ivec4 r = s;
    if (op == 0) r = ivec4(0);
    else if (op == 1) r = s & d;
    else if (op == 2) r = s & ~d;
    else if (op == 4) r = ivec4(255);
    else if (op == 5) r = ~s;
    else if (op == 6) r = d;
    else if (op == 7) r = ~d;
    else if (op == 8) r = ~(s & d);
    else if (op == 9) r = s | d;
    else if (op == 10) r = ~(s | d);
    else if (op == 11) r = s ^ d;
    else if (op == 12) r = ~(s ^ d);
    else if (op == 13) r = ~s & d;
    else if (op == 14) r = s | ~d;
    else if (op == 15) r = ~s | d;
    return r & 255;
}

// ---- fragment lighting ----
"""),
         ("    tex[0] = to_u8(sample_unit(0, tex0, uv0));\n",
          """    vec3 direction = vec3(v_tc01.xy, v_tc2w.z);
    tex[0] = to_u8(effect.x == 0 ? sample_unit(0, tex0, uv0) : effect.x == 1 ? sample_cube(direction) : sample_shadow(direction));
"""),
         ("    out_color = vec4(color) / 255.0;\n",
          """    int kind = effect.w & 15;
    if (kind == 1) {
        color = logic_op(effect.w >> 4, color, ivec4(texelFetch(behind, ivec2(gl_FragCoord.xy), 0) * 255.0 + 0.5));
    } else if (kind >= 2) {
        if ((color.g == 0) != (kind == 2)) discard;
        int z = min(int(clamp(depth, 0.0, 1.0) * 16777215.0), 0xFFFFFF);
        color = ivec4(z >> 16, (z >> 8) & 255, z & 255, color.g);
        if (kind == 3 && penumbra.y != 0.0) {
            ivec3 c = ivec3(texelFetch(behind, ivec2(gl_FragCoord.xy), 0).rgb * 255.0 + 0.5);
            float softer = penumbra.x + penumbra.y * float(z) / float(max(c.r << 16 | c.g << 8 | c.b, 1));
            color.a = softer > 0.0 ? int(min(float(color.a) / softer, 255.0)) : 255;
        } else if (kind == 3 && penumbra.x > 0.0) {
            color.a = int(min(float(color.a) / penumbra.x, 255.0));
        }
    }
    out_color = vec4(color) / 255.0;
"""))


def renderer(edit):
    edit("video/gpu/gpu.cpp",
         ("    int32_t proctex_noise[4]; // 0xA9, 0xAA, 0xAB\n};\nstatic_assert(sizeof(FragUniforms) == 1632,",
          "    int32_t proctex_noise[4]; // 0xA9, 0xAA, 0xAB\n    int32_t effect[4];        // see pica.frag\n"
          "    float penumbra[4];\n};\nstatic_assert(sizeof(FragUniforms) == 1664,"),
         ("    uint32_t bpp() const { return depth ?",
          """    // effects: the image before a draw that reads it; a map drawn in shadow mode, and (its depth buffer)
    // the version of it that buffer agrees with
    SDL_GPUTexture *behind = nullptr;
    bool shadow_map = false;
    uint64_t shadow_seen = 0;

    uint32_t bpp() const { return depth ?"""),
         ("struct PipelineKey {",
          """// a cube texture's six faces, 3 x 2 in one texture: copied again (compose_cube) when one changes
struct CubeAtlas {
    SDL_GPUTexture *tex = nullptr;
    uint32_t w = 0, h = 0, levels = 1; // of a face
    uint64_t seen[6] = {}, last_used = 0;
};
std::map<std::vector<uint32_t>, CubeAtlas> cubes;
struct CubeDraw {
    CubeAtlas *atlas;
    struct Face {
        SDL_GPUTexture *tex;
        Surface *from; // drawn by the game: `stamp` is its version when the draw's turn comes
        uint64_t stamp;
        uint32_t w, h, levels; // mip levels it has; the rest are made from the first
    } face[6];
};

struct PipelineKey {"""),
         ("    Surface *mips[3]; // surfaces sampled through their copy with levels\n",
          """    Surface *mips[3]; // surfaces sampled through their copy with levels
    std::shared_ptr<CubeDraw> cube; // texture unit 0's
    bool reads_target = false, shadow = false;
    SDL_GPUGraphicsPipeline *penumbra = nullptr; // a shadow map's second pass
"""),
         ("    blit.filter = SDL_GPU_FILTER_LINEAR;\n    SDL_BlitGPUTexture(cmd, &blit);\n    SDL_GPUTransferBufferCreateInfo tbi{SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, w * h * 4, 0};",
          "    blit.filter = s->shadow_map ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;\n    SDL_BlitGPUTexture(cmd, &blit);\n"
          "    SDL_GPUTransferBufferCreateInfo tbi{SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, w * h * 4, 0};"),
         ("void update_luts(bool lighting, bool fog, bool proc) {\n",
          """std::shared_ptr<CubeDraw> cube_for(const Texture &t) {
    auto c = std::make_shared<CubeDraw>();
    std::vector<uint32_t> key{t.width, t.height, t.format};
    uint32_t w = 0, h = 0;
    for (int i = 0; i < 6; i++) {
        Texture f = t;
        if (i) f.addr = ((regs[TEX0_ADDR] & 0x0FC00000) | (regs[TEX0_ADDR + i] & 0x003FFFFF)) << 3;
        f.data = phys(f.addr, f.bytes);
        if (!f.data) return nullptr;
        key.push_back(f.addr);
        CubeDraw::Face &o = c->face[i];
        o = {texture_for(f), nullptr, 0, 0, 0, 1};
        if (sampled_mips) o.tex = sampled_mips->tex; // its copy with levels isn't kept up for a cube
        sampled_mips = nullptr;
        for (auto &s : surfaces)
            if (s->tex == o.tex) o.from = s.get(), o.w = s->tw, o.h = s->th;
        for (auto &[k, cached] : textures)
            if (!o.from && cached.tex == o.tex) o.stamp = cached.hash | 1, o.w = cached.w, o.h = cached.h, o.levels = cached.w == t.width ? t.levels : 1;
        w = std::max(w, o.w), h = std::max(h, o.h);
    }
    uint32_t levels = t.levels; // bigger faces (drawn by the game): as many more to reach the same size
    for (uint32_t k = t.width; t.levels > 1 && k < w; k *= 2) levels++;
    while (levels > 1 && !(std::min(w, h) >> (levels - 1))) levels--;
    CubeAtlas &a = cubes[key];
    if (a.tex && (a.w != w || a.h != h || a.levels != levels)) {
        flush(); // draws queued with the old one
        SDL_ReleaseGPUTexture(dev, a.tex);
        a.tex = nullptr;
    }
    if (!a.tex) {
        a = CubeAtlas{};
        make_texture_levels = levels;
        a.tex = make_texture(w * 3, h * 2, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                             SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
        make_texture_levels = 1;
        a.w = w, a.h = h, a.levels = levels;
    }
    a.last_used = use_clock;
    c->atlas = &a;
    return c;
}

// a draw's turn: the cube faces changed since they were last copied (outside a render pass)
bool cube_changed(const CubeDraw::Face &f, uint64_t seen) { return (f.from ? f.from->version << 1 : f.stamp) != seen; }
void compose_cube(SDL_GPUCommandBuffer *cmd, CubeDraw &c) {
    for (int i = 0; i < 6; i++) {
        const CubeDraw::Face &f = c.face[i];
        if (!cube_changed(f, c.atlas->seen[i])) continue;
        for (uint32_t l = 0; l < c.atlas->levels; l++) {
            const uint32_t from = l < f.levels ? l : 0;
            SDL_GPUBlitInfo blit{};
            blit.source.texture = f.tex, blit.source.mip_level = from;
            blit.source.w = std::max(f.w >> from, 1u), blit.source.h = std::max(f.h >> from, 1u);
            blit.destination.texture = c.atlas->tex, blit.destination.mip_level = l;
            blit.destination.w = std::max(c.atlas->w >> l, 1u), blit.destination.h = std::max(c.atlas->h >> l, 1u);
            blit.destination.x = uint32_t(i % 3) * blit.destination.w, blit.destination.y = uint32_t(i / 3) * blit.destination.h;
            blit.load_op = SDL_GPU_LOADOP_LOAD, blit.filter = l < f.levels ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
            SDL_BlitGPUTexture(cmd, &blit);
        }
        c.atlas->seen[i] = f.from ? f.from->version << 1 : f.stamp;
    }
}

// a shadow map's depth buffer from the map itself, when something other than shadow draws wrote it
void seed_shadow_depth(SDL_GPUCommandBuffer *cmd, Surface *map, Surface *depth) {
    SDL_GPUDepthStencilTargetInfo dt{};
    dt.texture = depth->tex;
    dt.load_op = dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    dt.store_op = dt.stencil_store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, nullptr, 0, &dt);
    SDL_BindGPUGraphicsPipeline(pass, seed_pipeline);
    SDL_GPUTextureSamplerBinding from{map->tex, nearest_clamp};
    SDL_BindGPUFragmentSamplers(pass, 0, &from, 1);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    depth->shadow_seen = map->version;
}

void copy_behind(SDL_GPUCommandBuffer *cmd, Surface *s) {
    if (!s->behind)
        s->behind = make_texture(s->tw, s->th, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                 SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureLocation from{}, to{};
    from.texture = s->tex, to.texture = s->behind;
    SDL_CopyGPUTextureToTexture(copy, &from, &to, s->tw, s->th, 1, false);
    SDL_EndGPUCopyPass(copy);
}

void update_luts(bool lighting, bool fog, bool proc) {
"""),
         ("SDL_GPUGraphicsPipeline *blit_pipeline;\n",
          "SDL_GPUGraphicsPipeline *blit_pipeline;\nSDL_GPUShader *fs_seed;\nSDL_GPUGraphicsPipeline *seed_pipeline; // seed_shadow_depth\n"),
         ("        if (s->mips) SDL_ReleaseGPUTexture(dev, s->mips);\n        return true;\n    });\n",
          """        if (s->mips) SDL_ReleaseGPUTexture(dev, s->mips);
        if (s->behind) SDL_ReleaseGPUTexture(dev, s->behind);
        return true;
    });
    std::erase_if(cubes, [&](auto &c) {
        if (use_clock - c.second.last_used <= idle) return false;
        SDL_ReleaseGPUTexture(dev, c.second.tex);
        return true;
    });
"""),
         ("    fs_pica = make_shader(SPIRV_pica_frag, sizeof SPIRV_pica_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 1);",
          "    fs_pica = make_shader(SPIRV_pica_frag, sizeof SPIRV_pica_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 1);\n"
          "    fs_seed = make_shader(SPIRV_shadow_seed_frag, sizeof SPIRV_shadow_seed_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);"),
         ("sizeof SPIRV_pica_wdepth_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 1);",
          "sizeof SPIRV_pica_wdepth_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 1);"),
         ("|| !vs_full || !fs_blit) return false;", "|| !vs_full || !fs_blit || !fs_seed) return false;"),
         ("    if (!blit_pipeline) {\n",
          """    {
        SDL_GPUGraphicsPipelineCreateInfo seed{};
        seed.vertex_shader = vs_full, seed.fragment_shader = fs_seed;
        seed.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        seed.depth_stencil_state.enable_depth_test = seed.depth_stencil_state.enable_depth_write = true;
        seed.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
        seed.target_info.has_depth_stencil_target = true;
        seed.target_info.depth_stencil_format = depth_format;
        seed_pipeline = SDL_CreateGPUGraphicsPipeline(dev, &seed);
        if (!seed_pipeline) LOG("gpu: no shadow maps: %s", SDL_GetError());
    }
    if (!blit_pipeline) {
"""),
         ("    d.depth = depth_used ? get_surface(depth_addr, w, h, dfmt, true) : nullptr;\n",
          """    d.shadow = (regs[COLOR_OP] & 3) == 3 && cfmt == FB_RGBA8 && seed_pipeline;
    if (d.shadow) d.color->shadow_map = true;
    d.depth = d.shadow ? get_surface(color_addr, w, h, 3, true) // the map's own (format 3: 24 bits)
              : depth_used ? get_surface(depth_addr, w, h, dfmt, true) : nullptr;
"""),
         ("        d.tex[unit] = texture_for(t);\n",
          """        if (t.type == 1 || t.type == 2 || t.type == 4) {
            u.effect[0] = int32_t(t.type);
            u.effect[1] = int32_t(regs[0x08B] & 0xFFFFFE), u.effect[2] = int32_t(regs[0x08B] & 1);
            if (t.type != 2) {
                d.cube = cube_for(t);
                if (!d.cube) continue;
                d.tex[0] = d.cube->atlas->tex;
                if (t.type == 1 && d.cube->atlas->levels > 1) {
                    // the shader works the level out (with the bias and the limits) and the sampler takes it as it is
                    const float further = std::log2(float(std::max(d.cube->atlas->w / t.width, 1u)));
                    const uint32_t lo = t.min_level ? uint32_t(float(t.min_level) + further + 0.5f) : 0;
                    const uint32_t hi = t.lod_enabled ? uint32_t(float(t.max_level) + further + 0.5f) : lo;
                    u.effect[1] = t.lod_enabled ? int32_t(std::lround(t.lod_bias * 256.0f)) : 0;
                    u.effect[2] = int32_t(lo | hi << 8);
                    Texture plain = t;
                    plain.wrap_s = plain.wrap_t = 0, plain.lod_bias = 0, plain.lod_enabled = true;
                    plain.min_linear = t.lod_enabled ? t.min_linear : t.mag_linear;
                    plain.levels = d.cube->atlas->levels, plain.min_level = 0, plain.max_level = plain.levels - 1;
                    d.samp[0] = sampler_for(plain);
                } else if (t.type == 1) {
                    u.effect[1] = u.effect[2] = 0;
                    d.samp[0] = sampler(t.mag_linear, 0, 0);
                }
            } else {
                d.tex[0] = texture_for(t);
            }
            sampled |= 1;
            continue;
        }
        d.tex[unit] = texture_for(t);
"""),
         ("""        if ((op & 3) == 3) note(0, "shadow rendering (GPUREG_COLOR_OPERATION mode 3)");
""", ""),
         ("""        if (!((op >> 8) & 1) && (regs[LOGIC_OP] & 0xF) != 3) note(2, "logic ops (GPUREG_LOGIC_OP)");
        if (regs[0x047] & 1) note(3, "the clip plane (GPUREG_FRAGOP_CLIP)");
        if (regs[0x058] & 1) note(4, "flat shading (GPUREG_FLAT_SHADING)");
""", ""),
         ("    d.pipeline = pipeline(k);\n",
          """    if (d.shadow) {
        PipelineKey s{};
        s.has_depth = 1, s.wdepth = wbuffer;
        s.depth_test = 1, s.depth_func = 4, s.depth_write = 1; // nearer than what is there
        s.color_mask = 7;
        k = s;
        s.depth_write = 0, s.color_mask = 8, s.blend = 1, s.blend_cfg = 3 | 3 << 8; // the smallest light
        d.penumbra = pipeline(s);
        u.effect[3] = 2;
        auto f16 = [](uint32_t v) { // sign, 5-bit exponent, 10-bit mantissa
            const int e = int((v >> 10) & 31);
            const float m = !e ? 0.0f : std::ldexp(1.0f + float(v & 1023) / 1024.0f, e - 15);
            return v & 0x8000 ? -m : m;
        };
        u.penumbra[0] = f16(regs[0x130] & 0xFFFF), u.penumbra[1] = f16(regs[0x130] >> 16);
    } else if (!k.blend && !(regs[COLOR_OP] & 3) && (regs[LOGIC_OP] & 0xF) != 3) {
        const uint32_t op = regs[LOGIC_OP] & 0xF;
        if (op == 6) k.color_mask = 0; // leaves the colours
        u.effect[3] = int32_t(1 | op << 4);
        d.reads_target = k.color_mask && op != 0 && op != 4 && op != 5;
    }
    d.pipeline = pipeline(k);
"""),
         ("void end_draw() {\n",
          """// a shadow draw whose combined green can only be 0 has no penumbra (the usual solid caster)
bool only_occludes(const DrawRec &d) {
    const FragUniforms &u = d.fu;
    bool vertex_color = false;
    for (int i = 0; i < u.misc[0]; i++) {
        if (u.tev_op[i][0] == 6 || u.tev_op[i][0] == 7 || (u.tev_src[i][2] & 0xFFF)) return false;
        for (int k = 0; k < 3; k++) {
            const int s = (u.tev_src[i][0] >> (4 * k)) & 0xF;
            if (s == 0) vertex_color = true;
            else if (s == 14 ? u.tev_const[i][1] != 0 : s == 13 ? u.buffer_init[1] != 0 : s != 15) return false;
        }
    }
    if (vertex_color)
        for (uint32_t v = d.first; v < d.first + d.count; v++)
            if (vertices[v].color[1] >= 0.5f / 255.0f) return false;
    return true;
}

void end_draw() {
"""),
         ("        batch.push_back(cur);\n",
          """        batch.push_back(cur);
        if (cur.shadow && !only_occludes(cur)) {
            DrawRec soft = cur;
            soft.pipeline = cur.penumbra, soft.fu.effect[3] = 3;
            soft.reads_target = cur.fu.penumbra[1] != 0;
            batch.push_back(soft);
        }
"""),
         ("        begin_render_pass(cmd, pass, bc, bd, d.color, d.depth);\n",
          """        {
            bool cube = false;
            if (d.cube)
                for (int i = 0; i < 6; i++) cube |= cube_changed(d.cube->face[i], d.cube->atlas->seen[i]);
            const bool seed = d.shadow && d.depth->shadow_seen != d.color->version;
            if (pass && (cube || seed || d.reads_target)) SDL_EndGPURenderPass(pass), pass = nullptr, bc = bd = nullptr;
            if (cube) compose_cube(cmd, *d.cube);
            if (seed) seed_shadow_depth(cmd, d.color, d.depth);
            if (d.reads_target) copy_behind(cmd, d.color);
        }
        begin_render_pass(cmd, pass, bc, bd, d.color, d.depth);
"""),
         ("        d.color->drawn = true, d.color->version++;\n",
          "        d.color->drawn = true, d.color->version++;\n        if (d.shadow) d.depth->shadow_seen = d.color->version;\n"),
         ("""        SDL_GPUTextureSamplerBinding tex[4] = {
            {d.tex[0], d.samp[0]}, {d.tex[1], d.samp[1]}, {d.tex[2], d.samp[2]}, {d.tables ? d.tables : lut_tex, nearest_clamp}};
        SDL_BindGPUFragmentSamplers(pass, 0, tex, 4);
""",
          """        SDL_GPUTextureSamplerBinding tex[5] = {
            {d.tex[0], d.samp[0]}, {d.tex[1], d.samp[1]}, {d.tex[2], d.samp[2]}, {d.tables ? d.tables : lut_tex, nearest_clamp},
            {d.reads_target ? d.color->behind : dummy_tex, nearest_clamp}};
        SDL_BindGPUFragmentSamplers(pass, 0, tex, 5);
"""),
         ("            if (!d.interpolated) continue;\n", "            if (!d.interpolated || d.shadow || d.reads_target) continue;\n"),
         ("""            SDL_GPUTextureSamplerBinding tex[4] = {{d.tex[0], d.samp[0]}, {d.tex[1], d.samp[1]}, {d.tex[2], d.samp[2]},
                                                   {d.tables ? d.tables : lut_tex, nearest_clamp}};
""",
          """            SDL_GPUTextureSamplerBinding tex[5] = {{d.tex[0], d.samp[0]}, {d.tex[1], d.samp[1]}, {d.tex[2], d.samp[2]},
                                                   {d.tables ? d.tables : lut_tex, nearest_clamp}, {dummy_tex, nearest_clamp}};
"""),
         ("if (auto it = twin.find(tex[i].texture); it != twin.end()) tex[i].texture = it->second;\n"
          "            SDL_BindGPUFragmentSamplers(pass, 0, tex, 4);",
          "if (auto it = twin.find(tex[i].texture); it != twin.end()) tex[i].texture = it->second;\n"
          "            SDL_BindGPUFragmentSamplers(pass, 0, tex, 5);"))
