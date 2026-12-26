"""A phone's GPU draws the PICA's pixels with a shader made for each kind of draw (home_menu/android/mobile_shaders.py and
shaders.cpp), not with the one that asks for every setting at every pixel: a Mali took 330 ms a picture with it. What
is a setting (the combiner's stages, which lights...) becomes a constant of the shader; colours and the like stay
uniforms. Cubes, shadows, gas, procedural textures and logic operations keep the general one. Only for Android.

Making one takes long (the menu stopped for up to 0.9 s the first time something moved or opened), so each one used
is written down in pipelines.bin, beside log.txt, and all those and the ones that come with the app (android/pipelines.bin,
copied from there) are made on two threads while the menu starts."""


def fast_shaders(edit):
    edit("video/gpu/gpu.cpp",
         ("struct PipelineKey {\n    uint32_t blend_cfg;\n",
          """#ifdef __ANDROID__
} // namespace
} // namespace pica::gpu
#include <condition_variable>
#include <mutex>
#include <thread>
bool home_fast_shaders(); // home_menu/android/shaders.cpp
SDL_GPUShader *home_fast_fragment(SDL_GPUDevice *device, const int32_t *constants, int count, int lights, bool wdepth);
std::string home_known_pipelines(); // those that come with the app and those written down
void home_write_pipeline(const void *data, size_t size);
namespace pica::gpu {
namespace {
#endif
struct PipelineKey {
    uint32_t blend_cfg;
#ifdef __ANDROID__
    uint32_t fast; // its own fragment shader: one more than its place in fast_made
#endif
"""),
         ("SDL_GPUGraphicsPipeline *pipeline(const PipelineKey &k) {\n",
          """#ifdef __ANDROID__
thread_local bool warming = false; // this thread is warm_pipelines's
std::vector<SDL_GPUShader *> fast_made;
std::unordered_map<std::string, uint32_t> fast_known;
constexpr uint32_t BEING_MADE = ~0u;
std::mutex making; // over both maps, fast_made and `pipelines`; not held while something is made
std::condition_variable made;
struct PipelineRecord { // as in pipelines.bin; key.fast is 0 there
    int32_t count, lights, wdepth, constants[96];
    PipelineKey key;
};
thread_local PipelineRecord fast_last; // the draw's

uint32_t fast_shader(const PipelineRecord &r) {
    std::string key(reinterpret_cast<const char *>(r.constants), size_t(r.count) * 4);
    key += char(r.wdepth);
    std::unique_lock lk(making);
    if (auto it = fast_known.find(key); it != fast_known.end()) {
        made.wait(lk, [&] { return fast_known[key] != BEING_MADE; });
        return fast_known[key];
    }
    fast_known[key] = BEING_MADE;
    lk.unlock();
    SDL_GPUShader *s = home_fast_fragment(dev, r.constants, r.count, r.lights, r.wdepth);
    if (!s) LOG("gpu: a draw's own shader: %s", SDL_GetError());
    lk.lock();
    if (s) fast_made.push_back(s);
    const uint32_t place = fast_known[key] = s ? uint32_t(fast_made.size()) : 0;
    made.notify_all();
    return place;
}

// the settings of a draw, in the order of mobile_shaders.py; what doesn't count is 0, so fewer shaders are made
uint32_t fast_fragment(const FragUniforms &u, bool wdepth, bool clip) {
    fast_last = {};
    int32_t *c = fast_last.constants;
    int n = 0;
    const int stages = u.misc[0], lights = u.flags[0] & 1 ? u.light_misc[0] : 0;
    for (int i = 0; i < 6; i++)
        for (int k = 0; k < 4; k++) c[n++] = i < stages ? u.tev_src[i][k] : 0;
    for (int i = 0; i < 6; i++)
        for (int k = 0; k < 4; k++) c[n++] = i < stages ? u.tev_op[i][k] : 0;
    c[n++] = stages, c[n++] = u.misc[1];
    c[n++] = (u.misc[2] & 8) && (u.misc[2] & 7) != 1 ? u.misc[2] : 0; // "always" is no test
    c[n++] = u.flags[0], c[n++] = u.flags[1];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 2; k++) c[n++] = u.tex_wrap[i][k];
    c[n++] = clip;
    if (lights) {
        for (int k = 0; k < 4; k++) c[n++] = u.light_misc[k];
        for (int i = 0; i < 7; i++)
            for (int k = 0; k < 3; k++) c[n++] = u.lut_use[i][k];
        for (int i = 0; i < 8; i++, n++)
            if (i < lights) {
                const auto *l = &u.light[i * 7];
                c[n] = int(l[6][2]) | int(l[6][3]) << 3 | (l[4][3] != 0) << 5 | (l[5][3] != 0) << 6;
            }
    }
    fast_last.count = n, fast_last.lights = lights, fast_last.wdepth = wdepth;
    return fast_shader(fast_last);
}
#endif

SDL_GPUGraphicsPipeline *pipeline(const PipelineKey &k) {
"""),
        ("    auto it = pipelines.find(key);\n    if (it != pipelines.end()) return it->second;\n    int64_t t0 = now_ns();\n",
         """#ifdef __ANDROID__
    std::unique_lock lk(making);
    if (pipelines.count(key)) { // null: another thread is making it
        made.wait(lk, [&] { return pipelines[key] != nullptr; });
        return pipelines[key];
    }
    pipelines[key] = nullptr;
    SDL_GPUShader *const own = k.fast ? fast_made[k.fast - 1] : nullptr;
    lk.unlock();
#else
    auto it = pipelines.find(key);
    if (it != pipelines.end()) return it->second;
#endif
    int64_t t0 = now_ns();
"""),
        ("    pipelines[key] = p;\n    costs.pipelines++, costs.pipeline_ns += now_ns() - t0;\n    return p;\n}\n",
         """#ifdef __ANDROID__
    lk.lock();
    pipelines[key] = p;
    made.notify_all();
    if (warming) return p;
    if (k.fast) {
        fast_last.key = k, fast_last.key.fast = 0;
        home_write_pipeline(&fast_last, sizeof fast_last);
    }
#else
    pipelines[key] = p;
#endif
    costs.pipelines++, costs.pipeline_ns += now_ns() - t0;
    return p;
}

#ifdef __ANDROID__
// the ones known from before, made on two threads while the menu starts
std::atomic<size_t> warm_next{0};
std::thread warm_threads[2];
constexpr size_t WARM_STOP = size_t(1) << 40;
void warm_pipelines() {
    static std::vector<PipelineRecord> known;
    static std::atomic<int> left{2};
    const std::string data = home_known_pipelines();
    known.resize(data.size() / sizeof(PipelineRecord));
    std::memcpy(known.data(), data.data(), known.size() * sizeof(PipelineRecord));
    for (int i = 0; i < 2; i++)
        warm_threads[i] = std::thread([t0 = now_ns()] {
            warming = true;
            for (size_t n; (n = warm_next++) < known.size();) {
                PipelineRecord &r = known[n];
                if (r.count < 0 || r.count > 96 || r.lights < 0 || r.lights > 8) continue;
                if ((r.key.fast = fast_shader(r))) pipeline(r.key);
            }
            if (!--left) LOG("gpu: %zu pipelines known from before ready in %.1f s", known.size(), (now_ns() - t0) / 1e9);
        });
}
} // namespace

// before the module's objects are released (module.cpp)
void stop_warming() {
    warm_next = WARM_STOP;
    for (auto &t : warm_threads)
        if (t.joinable()) t.join();
}

namespace {
#endif
"""),
        ("    std::memset(fog_done, 0xFF, sizeof fog_done);\n    ok = true;\n",
         """    std::memset(fog_done, 0xFF, sizeof fog_done);
    ok = true;
#ifdef __ANDROID__
    if (home_fast_shaders()) warm_pipelines();
#endif
"""),
         ("    info.vertex_input_state.vertex_buffer_descriptions = &vb;\n    info.vertex_input_state.num_vertex_buffers = 1;\n    info.vertex_input_state.vertex_attributes = attrs;",
          """#ifdef __ANDROID__
    if (own) info.fragment_shader = own;
#endif
    info.vertex_input_state.vertex_buffer_descriptions = &vb;
    info.vertex_input_state.num_vertex_buffers = 1;
    info.vertex_input_state.vertex_attributes = attrs;"""),
         ("    SDL_GPUGraphicsPipeline *pipeline;\n    Surface *color, *depth;",
          """    SDL_GPUGraphicsPipeline *pipeline;
#ifdef __ANDROID__
    PipelineKey key;
    bool fast = false; // the pipeline is made in end_draw, with a shader of its own
#endif
    Surface *color, *depth;"""),
         ("    d.pipeline = pipeline(k);\n    uint32_t bc = regs[BLEND_COLOR];",
          """#ifdef __ANDROID__
    static const bool own_shaders = home_fast_shaders();
    d.fast = own_shaders && !d.gas && !d.shadow && !gas && !proc && !u.effect[0] && !u.effect[3];
    d.key = k;
    if (d.fast) d.pipeline = nullptr;
    else
#endif
    d.pipeline = pipeline(k);
    uint32_t bc = regs[BLEND_COLOR];"""),
         ("    if (cur.count) {\n        cur.tris = cur_tris, cur.match = match_key(cur);",
          """    if (cur.count) {
#ifdef __ANDROID__
        if (cur.fast) {
            bool clip = false; // whether something of it is nearer or farther than what is seen
            for (uint32_t i = cur.first; i < cur.first + cur.count && !clip; i++) {
                const float *p = vertices[i].pos;
                clip = p[2] > 0 || p[2] + p[3] < 0;
            }
            cur.key.fast = fast_fragment(cur.fu, cur.key.wdepth, clip);
            cur.pipeline = pipeline(cur.key);
        }
#endif
        cur.tris = cur_tris, cur.match = match_key(cur);"""))
