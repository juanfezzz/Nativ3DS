// The vertex shader for eight vertices at once (home_menu/vertex_batches.py): included in shader.cpp, whose
// interpreter does the same for one. A register's x, y, z and w are a vector each, of the eight vertices.
// Results are the same bits. Where the vertices take different branches the state is copied: some go on, the others
// wait at that branch with the copy (the HOME Menu does so in half of its groups).

inline uint32_t which(const Lanes::V &a, const Lanes::V &b, uint32_t op) { // a bit for each vertex
    uint32_t yes = 0;
    for (int i = 0; i < 8; i++) yes |= uint32_t(compare(a[i], b[i], op)) << i;
    return yes;
}

struct BatchState {
    Lanes tmp[16], out[16];
    int32_t addr[2][8]; // a0.x, a0.y
    int32_t loop;       // aL
    bool same_addr[2];
    uint32_t cond[2];   // a bit for each vertex
    uint32_t active;    // the vertices it is for; what the others hold doesn't count
    Frame stack[16];
    int sp;
    uint32_t pc;
};

bool batch_program(const ShaderSetup &s, uint32_t entry, const Lanes in[16], Lanes out[16]) {
    using V = Lanes::V;
    typedef int32_t I __attribute__((vector_size(32)));
    BatchState now, waiting[7];
    int waiters = 0;
    now = BatchState{};
    now.same_addr[0] = now.same_addr[1] = true, now.active = 0xFF, now.pc = entry;
    auto &tmp = now.tmp;
    auto &addr = now.addr;
    auto &same_addr = now.same_addr;
    auto &cond = now.cond;
    auto &stack = now.stack;
    int32_t &loop = now.loop;
    int &sp = now.sp;
    uint32_t &pc = now.pc;
    const V zero = {}, one = zero + 1.0f;

    auto uniform = [&](uint32_t reg, int32_t offset, int c) {
        if (offset < -128 || offset > 127) offset = 0;
        const int32_t index = (int32_t(reg - 0x20) + offset) & 0x7F;
        return index < 96 ? s.f[index][c] : 1.0f;
    };
    // whether the branch is taken; those that disagree wait with a copy of the state, and meet it again
    auto evaluate = [&](uint32_t ins) {
        const uint32_t kind = (ins >> 22) & 3;
        const uint32_t x = (ins >> 25) & 1 ? cond[0] : ~cond[0], y = (ins >> 24) & 1 ? cond[1] : ~cond[1];
        const uint32_t yes = (kind == 0 ? x | y : kind == 1 ? x & y : kind == 2 ? x : y) & now.active;
        if (yes && yes != now.active) {
            BatchState &others = waiting[waiters++]; // at most 7: each has a vertex of its own
            others = now, others.active &= ~yes;
            now.active = yes;
        }
        return yes != 0;
    };
    auto push = [&](Frame f) {
        if (sp < 16) stack[sp++] = f;
    };
#define TIMES(r, a, b) \
    { \
        const V product = (a) * (b); \
        const I nan = (product != product) & ((a) == (a)) & ((b) == (b)); \
        r = (V)((I)product & ~nan); \
    }

    for (int steps = 0; steps < 0x4000; steps++) {
        while (sp > 0 && pc == stack[sp - 1].final_pc) {
            Frame &f = stack[sp - 1];
            if (f.loop) {
                loop += f.increment;
                if (f.repeat-- == 0) pc = f.return_pc, sp--;
                else pc = f.loop_pc;
            } else {
                pc = f.return_pc;
                sp--;
            }
        }
        const uint32_t ins = s.code[pc & 4095], op = ins >> 26;
        if (op < 0x20 || op >= 0x2E) {
            const Decoded &dc = decode(s, pc & 4095);
            const int operands = op >= 0x30 ? 3 : 2;
            Lanes o[3], r;
            for (int k = 0; k < operands; k++) {
                const uint32_t reg = dc.s[k];
                if (reg < 0x20) {
                    const Lanes &v = reg < 0x10 ? in[reg] : tmp[reg - 0x10];
                    for (int c = 0; c < 4; c++) o[k].v[c] = v.v[dc.sw[k][c]];
                } else {
                    const bool indexed = dc.offset == k + 1;
                    if (indexed && dc.index < 3 && !same_addr[dc.index - 1]) {
                        for (int c = 0; c < 4; c++)
                            for (int i = 0; i < 8; i++) o[k].v[c][i] = uniform(reg, addr[dc.index - 1][i], dc.sw[k][c]);
                    } else {
                        const int32_t offset = !indexed ? 0 : dc.index == 3 ? loop : addr[dc.index - 1][0];
                        for (int c = 0; c < 4; c++) {
                            const float f = uniform(reg, offset, dc.sw[k][c]);
                            o[k].v[c] = V{f, f, f, f, f, f, f, f};
                        }
                    }
                }
                if (dc.neg[k])
                    for (int c = 0; c < 4; c++) o[k].v[c] = -o[k].v[c];
            }
            const Lanes &a = o[0], &b = o[1];
            uint32_t mask = dc.mask;
            r = a;
            switch (op) {
            case 0x00: // ADD
                for (int c = 0; c < 4; c++) r.v[c] = a.v[c] + b.v[c];
                break;
            case 0x01:   // DP3
            case 0x02:   // DP4
            case 0x03:   // DPH
            case 0x18: { // DPHI
                V x, y, z;
                TIMES(x, a.v[0], b.v[0])
                TIMES(y, a.v[1], b.v[1])
                TIMES(z, a.v[2], b.v[2])
                V d = x + y + z;
                if (op == 0x02) {
                    TIMES(x, a.v[3], b.v[3])
                    d = d + x;
                } else if (op != 0x01) {
                    d = d + b.v[3];
                }
                r.v[0] = r.v[1] = r.v[2] = r.v[3] = d;
                break;
            }
            case 0x04: // DST
            case 0x19: // DSTI
                r.v[0] = one;
                TIMES(r.v[1], a.v[1], b.v[1])
                r.v[2] = a.v[2], r.v[3] = b.v[3];
                break;
            case 0x05: // EX2
            case 0x06: // LG2
                for (int i = 0; i < 8; i++) r.v[0][i] = op == 0x05 ? std::exp2(a.v[0][i]) : std::log2(a.v[0][i]);
                r.v[1] = r.v[2] = r.v[3] = r.v[0];
                break;
            case 0x07: { // LITP
                for (int i = 0; i < 8; i++) {
                    r.v[0][i] = std::fmax(a.v[0][i], 0.0f);
                    r.v[1][i] = std::fmin(std::fmax(a.v[1][i], -127.9961f), 127.9961f);
                    r.v[3][i] = std::fmax(a.v[3][i], 0.0f);
                }
                r.v[2] = zero;
                cond[0] = which(a.v[0], zero, 5), cond[1] = which(a.v[3], zero, 5);
                break;
            }
            case 0x08: // MUL
                for (int c = 0; c < 4; c++) TIMES(r.v[c], a.v[c], b.v[c])
                break;
            case 0x09: // SGE
            case 0x1A: // SGEI
                for (int c = 0; c < 4; c++) r.v[c] = (V)((I)(a.v[c] >= b.v[c]) & (I)one);
                break;
            case 0x0A: // SLT
            case 0x1B: // SLTI
                for (int c = 0; c < 4; c++) r.v[c] = (V)((I)(a.v[c] < b.v[c]) & (I)one);
                break;
            case 0x0B: // FLR
                for (int c = 0; c < 4; c++)
                    for (int i = 0; i < 8; i++) r.v[c][i] = std::floor(a.v[c][i]);
                break;
            case 0x0C:   // MAX
            case 0x0D: { // MIN
                for (int c = 0; c < 4; c++) {
                    const I first = op == 0x0C ? (I)(a.v[c] > b.v[c]) : (I)(a.v[c] < b.v[c]);
                    r.v[c] = (V)(((I)a.v[c] & first) | ((I)b.v[c] & ~first));
                }
                break;
            }
            case 0x0E:   // RCP
            case 0x0F: { // RSQ
                V d = (V)((I)a.v[0] & ~(I)(a.v[0] == zero)); // -0 is 0
                if (op == 0x0F)
                    for (int i = 0; i < 8; i++) d[i] = std::sqrt(d[i]);
                r.v[0] = r.v[1] = r.v[2] = r.v[3] = one / d;
                break;
            }
            case 0x12: // MOVA
                for (int k = 0; k < 2; k++) {
                    if (!(mask & (8 >> k))) continue;
                    same_addr[k] = true;
                    for (int i = 0; i < 8; i++) {
                        const float x = a.v[k][i];
                        addr[k][i] = std::isfinite(x) ? int32_t(std::fmax(std::fmin(x, 1e6f), -1e6f)) : 1000000;
                        same_addr[k] &= addr[k][i] == addr[k][0];
                    }
                }
                mask = 0;
                break;
            case 0x13: // MOV
                break;
            case 0x2E:
            case 0x2F: // CMP
                cond[0] = which(a.v[0], b.v[0], (ins >> 24) & 7), cond[1] = which(a.v[1], b.v[1], (ins >> 21) & 7);
                mask = 0;
                break;
            default:
                if (op < 0x30) return false; // unknown: the other one says so
                for (int c = 0; c < 4; c++) { // MAD / MADI
                    V p;
                    TIMES(p, a.v[c], b.v[c])
                    r.v[c] = p + o[2].v[c];
                }
            }
            if (mask) {
                Lanes &d = dc.dest < 0x10 ? now.out[dc.dest] : tmp[dc.dest - 0x10];
                for (int c = 0; c < 4; c++)
                    if (mask & (8 >> c)) d.v[c] = r.v[c];
            }
            pc++;
            continue;
        }

        const uint32_t num = ins & 0xFF, dst = (ins >> 10) & 0xFFF;
        const bool flag = (s.b >> ((ins >> 22) & 0xF)) & 1;
        const bool taken = op == 0x23 || op == 0x25 || op == 0x28 || op == 0x2C ? evaluate(ins) : true;
        switch (op) {
        case 0x22: // END
            if (now.active == 0xFF) {
                std::memcpy(out, now.out, sizeof now.out);
                return true;
            }
            for (int i = 0; i < 8; i++)
                if (now.active >> i & 1)
                    for (int o = 0; o < 16; o++)
                        for (int c = 0; c < 4; c++) out[o].v[c][i] = now.out[o].v[c][i];
            if (!waiters) return true;
            now = waiting[--waiters];
            continue;
        case 0x20: // BREAK
        case 0x23: // BREAKC
            if (taken) {
                int k = sp - 1;
                while (k >= 0 && !stack[k].loop) k--;
                if (k >= 0) {
                    pc = stack[k].return_pc;
                    sp = k;
                    continue;
                }
            }
            break;
        case 0x24: // CALL
        case 0x25: // CALLC
        case 0x26: // CALLU
            if (op == 0x26 ? flag : taken) {
                push({dst + num, pc + 1, 0, 0, 0, false});
                pc = dst;
                continue;
            }
            break;
        case 0x27: // IFU
        case 0x28: // IFC
            if (op == 0x27 ? flag : taken) {
                push({dst, dst + num, 0, 0, 0, false});
                pc++;
            } else {
                push({dst + num, dst + num, 0, 0, 0, false});
                pc = dst;
            }
            continue;
        case 0x29: { // LOOP
            const uint8_t *iu = s.i[(ins >> 22) & 3];
            loop = iu[1];
            push({dst + 1, dst + 1, pc + 1, iu[0], iu[2], true});
            pc++;
            continue;
        }
        case 0x2C: // JMPC
            if (taken) {
                pc = dst;
                continue;
            }
            break;
        case 0x2D: // JMPU
            if (flag == !(num & 1)) {
                pc = dst;
                continue;
            }
            break;
        default: // NOP (EMIT and SETEMIT mean nothing in a vertex shader)
            break;
        }
        pc++;
    }
    return false;
#undef TIMES
}
