"""PICA200 gas (smoke, clouds, fire) in the runtime of the menu, its applets and installed titles; called by
pica_effects.py. Formulas and layout: wwylele's diagram of the hardware (github.com/wwylele/misc-3ds-diagram,
gas.svg), made from the patent and tests on a console.

First pass (GPUREG_COLOR_OPERATION mode 1): the colour buffer holds two half floats per pixel, R G = d1 and
B A = d2, and each fragment adds its red to d1, and to d2 the part of it the depth buffer lets through. The
GPU can't blend that, so such a buffer has a texture of half floats beside it: filled from the buffer when
something else wrote it, drawn into with additive blending, and packed back after the last gas draw in a row.

Second pass (fog mode 7): the last combiner stage's sources are the light across the screen (source 1, red)
and the density (source 3); its output is replaced by the gas's colour (from its table) and opacity (from
the fog table).

The greatest d1 goes to 0x125, and its inverse to 0xE5 when a command list asks for it (bit 0 of its flags).
"""

HALVES = """#version 450
// a gas buffer's two half floats, from its bytes or (PACK) to them (see pica_gas.py)
layout(set = 2, binding = 0) uniform sampler2D from;
layout(location = 0) out vec4 to;
void main() {
    vec4 c = texelFetch(from, ivec2(gl_FragCoord.xy), 0);
#ifdef PACK
    uint v = packHalf2x16(c.rg);
    to = vec4(v >> 8 & 255u, v & 255u, v >> 24, v >> 16 & 255u) / 255.0;
#else
    uvec4 b = uvec4(c * 255.0 + 0.5);
    to = vec4(unpackHalf2x16(b.r << 8 | b.g | b.b << 24 | b.a << 16), 0.0, 0.0);
#endif
}
"""


def gas(edit):
    (edit.src / "video" / "gpu" / "shaders" / "gas_halves.frag").write_text(HALVES, encoding="utf-8")
    registers(edit)
    shader(edit)
    renderer(edit)


def registers(edit):
    edit("video/internal.h",
         ("extern uint32_t fog_lut[128];\n",
          "extern uint32_t fog_lut[128];\nextern uint32_t gas_lut[16]; // 8 differences, 8 colours\n"))
    edit("video/pica.h",
         ("void run_command_list(uint32_t addr, uint32_t size);",
          "void run_command_list(uint32_t addr, uint32_t size, uint32_t flags = 0); // flags: bit 0, gas's greatest density"))
    edit("video/gpu/gpu.h",
         ("void before_cpu_read(uint32_t addr, uint32_t size);",
          "void before_cpu_read(uint32_t addr, uint32_t size);\n"
          "void update_gas(); // the greatest density drawn since the last time, into its registers"))
    edit("video/pica.cpp",
         ("uint32_t fog_lut[128];\n", "uint32_t fog_lut[128];\nuint32_t gas_lut[16];\n"),
         ("        } else if (id >= FOG_LUT_DATA && id < FOG_LUT_DATA + 8) {\n",
          """        } else if (id == 0x124) { // gas colours
            uint32_t &at = regs[0x123];
            gas_lut[at & 15] = value;
            at = (at & ~0xFu) | ((at + 1) & 0xF);
        } else if (id >= FOG_LUT_DATA && id < FOG_LUT_DATA + 8) {
"""),
         ("void run_command_list(uint32_t addr, uint32_t size) {\n",
          "void run_command_list(uint32_t addr, uint32_t size, uint32_t flags) {\n"),
         ("    process_command_list(addr, size);\n    auto t1",
          """    // the density may come from the list before (a game that asks for it with the second pass) or from this one
    if (flags & 1 && gpu::active()) gpu::update_gas();
    process_command_list(addr, size);
    if (flags & 1 && gpu::active()) gpu::update_gas();
    auto t1"""))
    text = edit.read("hle/gsp.cpp")
    call = "pica::run_command_list(c[1], c[2]);"
    at = [line for line in text.splitlines(True) if call in line]
    assert len(at) == 2 and at[0] == at[1], "gsp: command lists"
    block = text[text.index(at[0]):text.rindex(at[0]) + len(at[0])]
    edit("hle/gsp.cpp", (block, block.replace(call, "pica::run_command_list(c[1], c[2], c[3]);")))


def shader(edit):
    edit("video/gpu/shaders/pica.frag",
         ("    vec4 penumbra;       // x: constant, y: factor of the depth ratio\n",
          """    vec4 penumbra;       // x: constant, y: factor of the depth ratio
                         // gas, first pass (effect.w 4): x: how fast depth takes it in, y: 1 with a depth buffer
    ivec4 gas_use;       // x: 1 second pass, 2 its density is the cut one, 4 its colour by light, z: first pass's depth function
    vec4 gas_xy;         // light across the screen: least, most, taken by the gas; w: opacity's factor
    vec4 gas_z;          // light from the viewer: least, most, taken by the gas, how much
    vec4 gas_max;        // x: 1 / greatest density
"""),
         ("// lights' primary (diffuse) and secondary (specular) colors\n",
          """// ---- gas ----

// the second pass: `across` is the light across the screen, `d` the two densities in their bytes
ivec4 gas_shade(float across, ivec4 d) {
    vec2 density = unpackHalf2x16(uint(d.r << 8 | d.g | d.b << 24 | d.a << 16));
    if (!(density.x > 0.0)) density.x = 0.0; // neither less than nothing nor NaN
    if (!(density.y > 0.0)) density.y = 0.0;
    density = min(density, vec2(65504.0));
    float thick = min(((gas_use.x & 2) != 0 ? density.y : density.x) * gas_max.x, 1.0);
    float light = mix(gas_xy.x, gas_xy.y, across * (1.0 - gas_xy.z * thick)) +
                  mix(gas_z.x, gas_z.y, gas_z.w * (1.0 - gas_z.z * thick));
    float at = clamp((gas_use.x & 4) != 0 ? light : thick, 0.0, 1.0) * 8.0;
    float i = min(floor(at), 7.0);
    vec3 color;
    for (int c = 0; c < 3; c++) color[c] = lut_value(24, 128 + 8 * c + int(i), at - i);
    at = clamp(density.y * gas_xy.w, 0.0, 1.0) * 128.0;
    i = min(floor(at), 127.0);
    return ivec4(clamp(vec4(color, lut_value(24, int(i), at - i)), 0.0, 1.0) * 255.0 + 0.5);
}

// lights' primary (diffuse) and secondary (specular) colors
"""),
         ("    for (int i = 0; i < misc.x; i++) {\n        konst",
          "    ivec4 gas_density = ivec4(0);\n    float gas_across = 0.0;\n    for (int i = 0; i < misc.x; i++) {\n        konst"),
         ("            c[k] = color_operand(cv, field(tev_src[i].z, k));\n",
          """            if (i == 5 && k == 0) gas_across = float(cv.r) / 255.0;
            if (i == 5 && k == 2) gas_density = ivec4(cv.rgb, av.a);
            c[k] = color_operand(cv, field(tev_src[i].z, k));
"""),
         ("    ivec4 color = previous;\n",
          "    ivec4 color = (gas_use.x & 1) != 0 ? gas_shade(gas_across, gas_density) : previous;\n"),
         ("    int kind = effect.w & 15;\n",
          """    int kind = effect.w & 15;
    if (kind == 4) { // gas, first pass: `behind` is the depth buffer
        float d = float(color.r) / 255.0, before = 1.0;
        if (penumbra.y != 0.0)
            before = clamp((texelFetch(behind, ivec2(gl_FragCoord.xy), 0).r - depth) * penumbra.x, 0.0, 1.0);
        int f = gas_use.z;
        out_color = vec4(d, d * (f == 0 ? 0.0 : f == 1 ? 1.0 : f == 2 ? 1.0 - before : before), 0.0, 0.0);
        return;
    }
"""))


def renderer(edit):
    edit("video/gpu/gpu.cpp",
         ("    float penumbra[4];\n};\nstatic_assert(sizeof(FragUniforms) == 1664,",
          "    float penumbra[4];\n    int32_t gas_use[4]; // see pica.frag\n    float gas_xy[4], gas_z[4], gas_max[4];\n"
          "};\nstatic_assert(sizeof(FragUniforms) == 1728,"),
         ("    uint64_t shadow_seen = 0;\n",
          "    uint64_t shadow_seen = 0;\n    SDL_GPUTexture *gas = nullptr; // its two densities as floats, and the version they agree with\n"
          "    uint64_t gas_seen = 0;\n"),
         ("stencil_read, stencil_write, has_depth, wdepth, pad[2];", "stencil_read, stencil_write, has_depth, wdepth, gas, pad[1];"),
         ("    color.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;\n    auto &b = color.blend_state;",
          "    color.format = k.gas ? SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;\n"
          "    auto &b = color.blend_state;"),
         ("    bool reads_target = false, shadow = false;\n", "    bool reads_target = false, shadow = false, gas = false;\n"),
         ("void copy_behind(SDL_GPUCommandBuffer *cmd, Surface *s) {\n",
          """// a gas buffer's floats from its bytes (`pack` false) or back
void gas_halves(SDL_GPUCommandBuffer *cmd, Surface *s, bool pack) {
    if (!s->gas)
        s->gas = make_texture(s->tw, s->th, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT,
                              SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    SDL_GPUColorTargetInfo ct{};
    ct.texture = pack ? s->tex : s->gas;
    ct.load_op = SDL_GPU_LOADOP_DONT_CARE, ct.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
    SDL_BindGPUGraphicsPipeline(pass, pack ? gas_pack_pipeline : gas_unpack_pipeline);
    SDL_GPUTextureSamplerBinding from{pack ? s->gas : s->tex, nearest_clamp};
    SDL_BindGPUFragmentSamplers(pass, 0, &from, 1);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    s->gas_seen = s->version;
}

// a gas draw's pass: into the floats, with a copy of the depth buffer to read
SDL_GPURenderPass *begin_gas_pass(SDL_GPUCommandBuffer *cmd, Surface *s, Surface *depth) {
    if (!s->gas || s->gas_seen != s->version) gas_halves(cmd, s, false);
    if (depth) {
        if (!depth->behind)
            depth->behind = make_texture(depth->tw, depth->th, depth_format,
                                         SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureLocation from{}, to{};
        from.texture = depth->tex, to.texture = depth->behind;
        SDL_CopyGPUTextureToTexture(copy, &from, &to, depth->tw, depth->th, 1, false);
        SDL_EndGPUCopyPass(copy);
    }
    SDL_GPUColorTargetInfo ct{};
    ct.texture = s->gas;
    ct.load_op = SDL_GPU_LOADOP_LOAD, ct.store_op = SDL_GPU_STOREOP_STORE;
    return SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
}

void copy_behind(SDL_GPUCommandBuffer *cmd, Surface *s) {
"""),
         ("SDL_GPUGraphicsPipeline *seed_pipeline; // seed_shadow_depth\n",
          "SDL_GPUGraphicsPipeline *seed_pipeline; // seed_shadow_depth\n"
          "SDL_GPUGraphicsPipeline *gas_pack_pipeline, *gas_unpack_pipeline; // gas_halves\n"
          "uint32_t gas_drawn[3]; // the last gas buffer drawn into whose greatest density is not known: address, size\n"),
         ("    bool fog_changed = fog && std::memcmp(fog_done, fog_lut, sizeof fog_done) != 0;\n",
          "    static uint32_t gas_done[16];\n"
          "    bool fog_changed = fog && (std::memcmp(fog_done, fog_lut, sizeof fog_done) != 0 || std::memcmp(gas_done, gas_lut, sizeof gas_done) != 0);\n"),
         ("    if (proc_changed || !made) for (int t = 0; t < 3; t++) // RGB map, alpha map, noise\n",
          """    if (fog_changed || !made) for (int i = 0; i < 24; i++) { // after the fog: gas's red, green, blue
        const uint32_t d = gas_lut[i % 8] >> (i / 8 * 8), c = gas_lut[8 + i % 8] >> (i / 8 * 8);
        lut_pixels[(24 * 256 + 128 + i) * 2] = float(c & 0xFF) / 255.0f;
        lut_pixels[(24 * 256 + 128 + i) * 2 + 1] = float(d & 0x7F) / (d & 0x80 ? -127.0f : 127.0f);
    }
    if (proc_changed || !made) for (int t = 0; t < 3; t++) // RGB map, alpha map, noise
"""),
         ("    if (fog_changed || !made) std::memcpy(fog_done, fog_lut, sizeof fog_done);\n",
          "    if (fog_changed || !made) std::memcpy(fog_done, fog_lut, sizeof fog_done), std::memcpy(gas_done, gas_lut, sizeof gas_done);\n"),
         ("        if (s->behind) SDL_ReleaseGPUTexture(dev, s->behind);\n",
          "        if (s->behind) SDL_ReleaseGPUTexture(dev, s->behind);\n        if (s->gas) SDL_ReleaseGPUTexture(dev, s->gas);\n"),
         ("    if (!blit_pipeline) {\n",
          """    {
        SDL_GPUGraphicsPipelineCreateInfo halves{};
        SDL_GPUColorTargetDescription to{};
        halves.vertex_shader = vs_full, halves.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        halves.target_info.color_target_descriptions = &to, halves.target_info.num_color_targets = 1;
        halves.fragment_shader = make_shader(SPIRV_gas_pack_frag, sizeof SPIRV_gas_pack_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
        to.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        gas_pack_pipeline = SDL_CreateGPUGraphicsPipeline(dev, &halves);
        halves.fragment_shader = make_shader(SPIRV_gas_unpack_frag, sizeof SPIRV_gas_unpack_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
        to.format = SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT;
        gas_unpack_pipeline = SDL_CreateGPUGraphicsPipeline(dev, &halves);
        if (!gas_pack_pipeline || !gas_unpack_pipeline) LOG("gpu: no gas: %s", SDL_GetError());
    }
    if (!blit_pipeline) {
"""),
         ("    d.shadow = (regs[COLOR_OP] & 3) == 3 && cfmt == FB_RGBA8 && seed_pipeline;\n",
          """    if ((regs[COLOR_OP] & 3) == 1) { // gas: densities added up, no colours
        if (cfmt != FB_RGBA8 || !gas_pack_pipeline || !gas_unpack_pipeline) return;
        d.gas = d.color->shadow_map = true;
        gas_drawn[0] = color_addr, gas_drawn[1] = w, gas_drawn[2] = h;
    }
    d.shadow = (regs[COLOR_OP] & 3) == 3 && cfmt == FB_RGBA8 && seed_pipeline;
"""),
         ("    bool fog = (fogreg & 7) == 5;\n",
          "    bool fog = (fogreg & 7) == 5;\n    const bool gas = (fogreg & 7) == 7 && !d.gas; // the first pass's combiner output is the density as it is\n"),
         ("    while (stages > 0 && passthrough(", "    while (!gas && stages > 0 && passthrough("),
         ("        d.samp[unit] = sampler_for(t, sampled_mips ? sampled_mips->scale : 1);\n",
          """        d.samp[unit] = sampler_for(t, sampled_mips ? sampled_mips->scale : 1);
        if (gas && ((regs[0x0F8] >> 8) & 0xF) == uint32_t(3 + unit)) d.samp[unit] = nearest_clamp; // floats in bytes don't mix
"""),
         ("""        if ((op & 3) == 1) note(1, "gas rendering (GPUREG_COLOR_OPERATION mode 1)");
""", ""),
         ("        const uint32_t op = regs[COLOR_OP], fog_mode =", "        const uint32_t fog_mode ="),
         ("""        if (fog_mode == 7) note(7, "gas (fog mode 7)");
""", ""),
         ("    update_luts(lighting, fog, proc);\n    d.tables",
          """    if (gas) {
        u.gas_use[0] = 1 | int32_t((fogreg >> 3) & 1) << 1 | int32_t((regs[0x122] >> 8) & 1) << 2;
        for (int c = 0; c < 3; c++) {
            u.gas_xy[c] = float((regs[0x120] >> (8 * c)) & 0xFF) / 255.0f;
            u.gas_z[c] = float((regs[0x121] >> (8 * c)) & 0xFF) / 255.0f;
        }
        u.gas_xy[3] = f16(regs[0x0E4] & 0xFFFF), u.gas_z[3] = float(regs[0x122] & 0xFF) / 255.0f;
        u.gas_max[0] = f16(regs[0x0E5] & 0xFFFF);
    } else if (d.gas) {
        u.effect[3] = 4;
        u.penumbra[0] = float(regs[0x126] & 0xFFFFFF) / 256.0f, u.penumbra[1] = d.depth ? 1.0f : 0.0f;
        u.gas_use[2] = int32_t((regs[0x126] >> 24) & 3);
    }
    update_luts(lighting, fog || gas, proc);
    d.tables"""),
         ("    if (d.shadow) {\n        PipelineKey s{};\n",
          """    if (d.gas) {
        k = PipelineKey{};
        k.gas = 1, k.color_mask = 3, k.blend = 1, k.blend_cfg = 0x11110000; // added to what is there
    } else if (d.shadow) {
        PipelineKey s{};
"""),
         ("    for (const DrawRec &d : batch) {\n        for (Surface *s : d.mips)\n",
          """    Surface *gas = nullptr; // whose floats the draws go into
    auto end_gas = [&] {
        if (pass) SDL_EndGPURenderPass(pass);
        pass = nullptr, bc = bd = nullptr;
        gas_halves(cmd, gas, true);
        gas = nullptr;
    };
    for (const DrawRec &d : batch) {
        if (gas && (!d.gas || d.color != gas)) end_gas();
        for (Surface *s : d.mips)
"""),
         ("        begin_render_pass(cmd, pass, bc, bd, d.color, d.depth);\n",
          """        if (d.gas) {
            if (!gas && pass) SDL_EndGPURenderPass(pass), pass = nullptr;
            if (!pass) pass = begin_gas_pass(cmd, d.color, d.depth), pass_count++;
            gas = d.color, bc = bd = nullptr;
        } else {
            begin_render_pass(cmd, pass, bc, bd, d.color, d.depth);
        }
"""),
         ("        if (d.shadow) d.depth->shadow_seen = d.color->version;\n",
          "        if (d.shadow) d.depth->shadow_seen = d.color->version;\n        if (d.gas) d.color->gas_seen = d.color->version;\n"),
         ("            {d.reads_target ? d.color->behind : dummy_tex, nearest_clamp}};\n",
          "            {d.gas && d.depth ? d.depth->behind : d.reads_target ? d.color->behind : dummy_tex, nearest_clamp}};\n"),
         ("    if (pass) SDL_EndGPURenderPass(pass), pass = nullptr;\n    // the in-between",
          "    if (gas) end_gas();\n    if (pass) SDL_EndGPURenderPass(pass), pass = nullptr;\n    // the in-between"),
         ("|| d.shadow || d.reads_target) continue;\n", "|| d.shadow || d.gas || d.reads_target) continue;\n"),
         ("void invalidate(uint32_t addr, uint32_t size) {\n",
          """void update_gas() {
    const uint32_t addr = gas_drawn[0], n = gas_drawn[1] * gas_drawn[2];
    const auto *p = addr ? phys(addr, n * 4) : nullptr;
    gas_drawn[0] = 0;
    if (!p) return;
    before_cpu_read(addr, n * 4);
    uint32_t most = regs[0x125] & 0xFFFF; // positive half floats are in the order of their bits
    if (most > 0x7BFF) most = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t d;
        std::memcpy(&d, p + i * 4 + 2, 2);
        if (d <= 0x7BFF && d > most) most = d;
    }
    regs[0x125] = (regs[0x125] & ~0xFFFFu) | most;
    const float f = f16(most);
    if (f <= 0) return;
    int e;
    const float m = std::frexp(1.0f / f, &e); // m in [0.5, 1)
    uint32_t inverse = 0x7BFF;
    if (e + 14 < 1) inverse = 0;
    else if (e + 14 < 31) inverse = std::min((uint32_t(e + 14) << 10) + uint32_t((2.0f * m - 1.0f) * 1024.0f + 0.5f), 0x7BFFu);
    regs[0x0E5] = inverse;
}

void invalidate(uint32_t addr, uint32_t size) {
"""))
