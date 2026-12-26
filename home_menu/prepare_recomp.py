"""The recompiler for installed titles (home_menu/install_title.ps1): upstream's (Clockwork's
tools/recomp, as the HOME Menu's), with what games need beyond it. The HOME Menu and its applets keep
the unchanged one (build/tools/recomp-home.exe).

    - The ARM C library's longjmp never returns. Discovery took it for an ordinary function, so a
      call to it at the end of a function (Apollo Justice's task exit, 0x139fb0) ran on into the
      literal pool, and the function and every one that reaches it (the task entries) were rejected.
    - Static initializers listed as relative offsets (Nintendo 3DS Sound) become entry points.
    - A conditional branch right after one with the opposite condition ends the block.
    - The steps of libgcc's unrolled division, which it jumps into (FBI), become entry points.
    - Pointer tables may have empty slots, and a value stored twice in data is a pointer.
    - Entry points learned at run time (RECOMP_EXTRA_ENTRIES, the title's entries.txt).
    - armcc's switch helper (__ARM_common_switch8) called from Thumb: a jump table in the caller.
    - After a call that doesn't return, the C function returns; a Thumb `bl` back into its own
      function is a far jump (armcc).

    python home_menu/prepare_recomp.py <upstream tools/recomp/src> <output src>
"""
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'tools'))
from guest_sync import MONITOR_EMIT


def edit(path, *pairs):
    text = path.read_text(encoding='utf-8')
    for old, new in pairs:
        if text.count(old) != 1:
            raise SystemExit(f'{path.name}: expected once: {old!r}')
        text = text.replace(old, new)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def exclusive_monitor(output):
    """ldrex/strex as the console does them. Upstream made strex a plain store that always
    succeeds ("guest threads only switch at SVCs"), but host threads write guest memory too: GSP
    queues its interrupts in shared memory from the timer thread while the guest's GSP thread takes
    them off with ldrex/strex on the same header word. An entry queued between the two was lost,
    and a thread waiting for it (a P3D, end of a command list) waited for ever. Now ldrex remembers
    the address and the value it read (per host thread: recomp_ldrex* in recomp.h) and strex stores
    with a compare-and-swap against that value: it fails (1) if the word changed meanwhile, and the
    guest tries again. Used by the HOME Menu's recompiler too (--exclusive-only)."""
    edit(output / 'emit.rs', *MONITOR_EMIT)


def shared_bodies(output):
    """Functions that are mostly the same code share one C body with several ways in.

    A function's C has every instruction it can reach, so code entered at many places (each of them a
    function: called, or in a table) was written once for each: a routine of Nintendo's of 41 000 lines of C
    was a hundred times in WarioWare Gold's and in Tomodachi Life's, 4 million lines in one file that took
    the compiler 4 and 12 minutes by itself while the others took seconds. All of a function's state is in
    its Ctx, so f_X only has to jump to its entry in the common body."""
    edit(output / 'discover.rs', ("fn returning_functions() -> Vec<u32> {", "pub fn returning_functions() -> Vec<u32> {"),
         # the tables of pointers of .rodata/.data are looked for once, not in every round of the discovery
         ("        let mut tables = self.pointer_table_entries();\n",
          "        static TABLES: std::sync::OnceLock<HashSet<u32>> = std::sync::OnceLock::new();\n"
          "        let tables = TABLES.get_or_init(|| {\n"
          "        let mut tables = self.pointer_table_entries();\n"),
         ("        let mut added = 0;\n        for v in candidates {\n",
          "        tables\n        });\n\n        let mut added = 0;\n        for v in candidates {\n"))
    edit(output / 'emit.rs',
         ("    pub fn function(&self, f: &Function) -> String {\n",
          "    pub fn function(&self, f: &Function) -> String {\n"
          "        self.body(f, &[])\n"
          "    }\n\n"
          "    /// `ways_in`: the functions that share this body (none: it is one function's own)\n"
          "    fn body(&self, f: &Function, ways_in: &[u32]) -> String {\n"),
         ("        if insns.first().is_some_and(|i| i.addr != f.entry) {\n            labels.insert(f.entry);\n        }\n",
          "        if insns.first().is_some_and(|i| i.addr != f.entry) {\n            labels.insert(f.entry);\n        }\n"
          "        labels.extend(ways_in.iter().copied());\n"),
         ('''        writeln!(out, "void {}(Ctx *RECOMP_RESTRICT ctx) {{", fn_name(f.entry)).unwrap();
        writeln!(out, "    RECOMP_ENTER(ctx, 0x{:08x}u);", f.entry).unwrap();
''',
          '''        if ways_in.is_empty() {
            writeln!(out, "void {}(Ctx *RECOMP_RESTRICT ctx) {{", fn_name(f.entry)).unwrap();
            writeln!(out, "    RECOMP_ENTER(ctx, 0x{:08x}u);", f.entry).unwrap();
        } else {
            // home_menu/exceptions.py reads these names
            writeln!(out, "static __attribute__((noinline)) void shared_{:08x}(Ctx *RECOMP_RESTRICT ctx, uint32_t way_in) {{", f.entry).unwrap();
            writeln!(out, "    switch (way_in) {{").unwrap();
            for &a in ways_in {
                writeln!(out, "    case 0x{a:08x}u: goto {};", label(a)).unwrap();
            }
            writeln!(out, "    }}").unwrap();
        }
'''),
         ("    for f in analysis.functions.values() {\n"
          "        let chunk = chunks.entry(f.entry >> 16).or_insert_with(|| prelude.clone());\n",
          "    let (groups, grouped) = shared_groups(analysis);\n"
          "    for (f, ways_in) in &groups {\n"
          "        let chunk = chunks.entry(f.entry >> 16).or_insert_with(|| prelude.clone());\n"
          "        chunk.push_str(&emitter.body(f, ways_in));\n"
          "        for a in ways_in {\n"
          "            write!(chunk, \"\\nvoid {}(Ctx *RECOMP_RESTRICT ctx) {{\\n    RECOMP_ENTER(ctx, 0x{a:08x}u);\\n    shared_{:08x}(ctx, 0x{a:08x}u);\\n}}\\n\",\n"
          "                fn_name(*a), f.entry).unwrap();\n"
          "        }\n"
          "        chunk.push('\\n');\n"
          "    }\n"
          "    for f in analysis.functions.values().filter(|f| !grouped.contains(&f.entry)) {\n"
          "        let chunk = chunks.entry(f.entry >> 16).or_insert_with(|| prelude.clone());\n"),
         ("pub fn write_all(\n", '''/// Functions at least half of whose instructions (and 64) are in a bigger one's: that code and the
/// functions that enter it. Two copies of an instruction must have been understood the same way.
fn shared_groups(analysis: &Analysis) -> (Vec<(Function, Vec<u32>)>, HashSet<u32>) {
    const LEAST: usize = 64;
    // those with landing pads run inside a try of their own (home_menu/exceptions.py)
    let apart: HashSet<u32> = crate::discover::returning_functions().into_iter().collect();
    let mut order: Vec<&Function> = analysis.functions.values()
        .filter(|f| f.insns.len() >= LEAST && !apart.contains(&f.entry) && !apart.contains(&(f.entry | 1))
            && f.insns.contains_key(&f.entry))
        .collect();
    order.sort_by_key(|f| (std::cmp::Reverse(f.insns.len()), f.entry));
    let mut groups: Vec<(Function, Vec<u32>)> = Vec::new();
    let mut owner: std::collections::HashMap<u32, usize> = Default::default(); // an instruction's first group
    for f in order {
        let mut shared: BTreeMap<usize, usize> = BTreeMap::new();
        for a in f.insns.keys() {
            if let Some(&g) = owner.get(a) {
                *shared.entry(g).or_insert(0) += 1;
            }
        }
        let best = shared.into_iter().max_by_key(|&(g, n)| (n, std::cmp::Reverse(g)))
            .filter(|&(g, n)| n >= LEAST && n * 2 >= f.insns.len() && same_code(&groups[g].0, f));
        let g = match best {
            Some((g, _)) => {
                let all = &mut groups[g].0;
                for (&a, insn) in &f.insns {
                    if all.insns.insert(a, *insn).is_some() {
                        continue;
                    }
                    if let Some(t) = f.jump_tables.iter().find(|t| t.0 == a) {
                        all.jump_tables.push(t.clone());
                    }
                    if let Some(&r) = f.resolved.get(&a) {
                        all.resolved.insert(a, r);
                    }
                    if let Some(&m) = f.manual_calls.get(&a) {
                        all.manual_calls.insert(a, m);
                    }
                }
                g
            }
            None => {
                groups.push((Function {
                    entry: f.entry, thumb: f.thumb, insns: f.insns.clone(), jump_tables: f.jump_tables.clone(),
                    exits: f.exits, tail_calls: f.tail_calls.clone(), resolved: f.resolved.clone(),
                    manual_calls: f.manual_calls.clone(),
                }, Vec::new()));
                groups.len() - 1
            }
        };
        groups[g].1.push(f.entry);
        for &a in f.insns.keys() {
            owner.entry(a).or_insert(g);
        }
    }
    groups.retain(|g| g.1.len() > 1);
    let grouped: HashSet<u32> = groups.iter().flat_map(|g| g.1.iter().copied()).collect();
    if !groups.is_empty() {
        let copies: usize = grouped.iter().map(|a| analysis.functions[a].insns.len()).sum();
        println!("shared bodies: {} functions in {} ({copies} instructions, {} once each)", grouped.len(), groups.len(),
            groups.iter().map(|g| g.0.insns.len()).sum::<usize>());
    }
    (groups, grouped)
}

/// Whether what is known of the instructions in both is the same in both.
fn same_code(all: &Function, f: &Function) -> bool {
    let table = |x: &Function, a: u32| x.jump_tables.iter().find(|t| t.0 == a).map(|t| t.1.clone());
    all.thumb == f.thumb
        && f.insns.iter().filter(|(a, _)| all.insns.contains_key(a)).all(|(a, insn)| all.insns[a] == *insn)
        && all.jump_tables.iter().chain(&f.jump_tables).map(|t| t.0)
            .filter(|a| all.insns.contains_key(a) && f.insns.contains_key(a)).all(|a| table(all, a) == table(f, a))
        && all.resolved.keys().chain(f.resolved.keys())
            .filter(|a| all.insns.contains_key(a) && f.insns.contains_key(a))
            .all(|a| format!("{:?}", all.resolved.get(a)) == format!("{:?}", f.resolved.get(a)))
        && all.manual_calls.keys().chain(f.manual_calls.keys())
            .filter(|a| all.insns.contains_key(a) && f.insns.contains_key(a))
            .all(|a| all.manual_calls.get(a) == f.manual_calls.get(a))
}

pub fn write_all(
'''))


def main():
    upstream, output = Path(sys.argv[1]), Path(sys.argv[2])
    if output.exists():
        shutil.rmtree(output)
    shutil.copytree(upstream, output)
    exclusive_monitor(output)
    if '--exclusive-only' in sys.argv[3:]:
        print(f'recomp with the exclusive monitor only: {output}')
        return
    # a jump back inside a function (a loop) checks preemption and stopping like a call does
    # (RECOMP_LOOP, home_menu/prepare_runtime.py loop_preemption): a loop without calls held the CPU
    edit(output / 'emit.rs',
         ('            Exit::Goto(t) if f.insns.contains_key(&t) => format!("goto {};", label(t)),',
          '            Exit::Goto(t) if f.insns.contains_key(&t) && t <= site => {\n'
          '                format!("RECOMP_LOOP(ctx, 0x{t:08x}u); goto {};", label(t))\n'
          '            }\n'
          '            Exit::Goto(t) if f.insns.contains_key(&t) => format!("goto {};", label(t)),'))
    edit(output / 'discover.rs',
         ("pub fn discover(image: &Image) -> Discovery {\n    let mut noreturn = HashSet::new();\n",
          "pub fn discover(image: &Image) -> Discovery {\n"
          "    let longjmps = longjmp_functions(image);\n"
          "    let mut noreturn: HashSet<u32> = longjmps.clone();\n"),
         ("        let found = noreturn_functions(&analysis.functions);\n",
          "        let mut found = noreturn_functions(&analysis.functions);\n"
          "        found.extend(longjmps.iter().copied());\n"
          "        // functions with landing pads return through them, even when all their paths throw\n"
          "        for f in returning_functions() {\n"
          "            found.remove(&f);\n"
          "        }\n"),
         # a jump to a constant outside the code (`ldr pc, =x`: an import veneer of a program with CRO
         # modules, x = 0 until ldr:ro links it) is a tail call to code elsewhere, which returns:
         # before, the function never exited, and the callers of 0x11b80c (the Internet Browser)
         # stopped after the call
         ("                    Some(Value::Const(t)) if !is_call => {\n"
          "                        issue(&mut e, IssueKind::TargetOutsideText, t);\n"
          "                    }\n",
          "                    Some(Value::Const(t)) if !is_call => {\n"
          "                        issue(&mut e, IssueKind::TargetOutsideText, t);\n"
          "                        e.f.exits = true;\n"
          "                    }\n"),
         # ...and so do those that only jump to one of them: a function ending in `b <import veneer>`
         # (WebKit's 0x9f9f7c) was taken for one that never returns, and with it its callers
         ("    let mut returns: HashSet<u32> = functions.values().filter(|f| f.exits).map(|f| f.entry).collect();\n",
          "    let mut returns: HashSet<u32> = functions.values().filter(|f| f.exits).map(|f| f.entry).collect();\n"
          "    returns.extend(returning_functions());\n"),
         ("/// A function returns if it reaches a return",
          "/// The ARM C library's longjmp (`add r8, r0, #44; mov r4, r1; vldmia r8!, {d8-d10}`): it never\n"
          "/// returns to its caller, which may end with the call and a literal pool after it.\n"
          "fn longjmp_functions(image: &Image) -> HashSet<u32> {\n"
          "    let mut found = HashSet::new();\n"
          "    let end = image.text.addr + image.text.size;\n"
          "    let mut addr = image.text.addr;\n"
          "    while addr + 12 <= end {\n"
          "        if image.u32(addr) == Some(0xE280802C) && image.u32(addr + 4) == Some(0xE1A04001)\n"
          "            && image.u32(addr + 8) == Some(0xECB88B06)\n"
          "        {\n"
          "            found.insert(addr);\n"
          "        }\n"
          "        addr += 4;\n"
          "    }\n"
          "    // and what ends in a call to one of them: a `bl` followed by a word that is no instruction,\n"
          "    // to a function that reaches such a call before any return (Apollo Justice's task exit,\n"
          "    // 0x139fb0, which only functions rejected for it call)\n"
          "    let bl_target = |at: u32, w: u32| at.wrapping_add(8).wrapping_add(((w << 8) as i32 >> 6) as u32);\n"
          "    let ends_in = |start: u32, set: &HashSet<u32>| {\n"
          "        let mut at = start;\n"
          "        for _ in 0..256 {\n"
          "            let Some(w) = image.u32(at) else { return false };\n"
          "            if w & 0x0FFFFFFF == 0x012FFF1E || w & 0x0FFF8000 == 0x08BD8000 || w & 0x0FFFFFFF == 0x049DF004 {\n"
          "                return false; // bx lr, pop {.., pc}, ldr pc, [sp], #4\n"
          "            }\n"
          "            if w >> 24 == 0xEB && set.contains(&bl_target(at, w)) {\n"
          "                return image.u32(at + 4).map_or(true, |n| arm::decode(at + 4, n).is_none());\n"
          "            }\n"
          "            at += 4;\n"
          "        }\n"
          "        false\n"
          "    };\n"
          "    loop {\n"
          "        let mut added = Vec::new();\n"
          "        let mut at = image.text.addr;\n"
          "        while at + 8 <= end {\n"
          "            let w = image.u32(at).unwrap_or(0);\n"
          "            if w >> 24 == 0xEB && image.u32(at + 4).map_or(false, |n| arm::decode(at + 4, n).is_none()) {\n"
          "                let target = bl_target(at, w);\n"
          "                if !found.contains(&target) && ends_in(target, &found) {\n"
          "                    added.push(target);\n"
          "                }\n"
          "            }\n"
          "            at += 4;\n"
          "        }\n"
          "        if added.is_empty() {\n"
          "            break;\n"
          "        }\n"
          "        found.extend(added);\n"
          "    }\n"
          "    found\n"
          "}\n\n"
          "/// A function returns if it reaches a return"))
    # The C++ static initializers listed with relative offsets (each entry: its own address plus the
    # word there), run by a loop that discovery can't follow: Nintendo 3DS Sound jumped to 0x29a864,
    # never recompiled. Its loop: ldr r4, =x; add r4, pc, r4; ldr r5, =y; add r5, pc, r5
    edit(output / 'discover.rs',
         ("        d.add_entry(image.text.addr, false);\n        d.run();\n",
          "        d.add_entry(image.text.addr, false);\n"
          "        for (addr, thumb) in relative_initializers(image).into_iter().chain(unrolled_division_entries(image))\n"
          "            .chain(byte_jump_tables(image)) {\n"
          "            d.add_entry(addr, thumb);\n"
          "        }\n"
          "        d.run();\n"),
         ("/// A function returns if it reaches a return",
          "/// libgcc's division (__udivsi3, __divsi3) jumps into its unrolled loop: `add rX, rX, rX, lsl #1;\n"
          "/// add<c> pc, pc, rX, lsl #2`, three instructions a step, each one straight code to its return.\n"
          "fn byte_jump_tables(image: &Image) -> Vec<(u32, bool)> {\n"
          "    // a switch through a table of offsets (GCC, 3DS Link): `ldr rB, =table` ... `cmp rI, #n; bhi default`\n"
          "    // ... `ldrb rT, [rB, rI]` (bytes) or `add rB, rB, rI; ldrsh/ldrh rT, [rB, rI]` (halfwords), then\n"
          "    // `add pc, pc, rT, lsl #2`: case k at pc + 8 + 4 * table[k]\n"
          "    let mut out = Vec::new();\n"
          "    let end = image.text.addr + image.text.size;\n"
          "    let mut at = image.text.addr + 8;\n"
          "    while at + 4 <= end {\n"
          "        let (Some(w), Some(l)) = (image.u32(at), image.u32(at - 4)) else { break };\n"
          "        let rt = w & 0xF;\n"
          "        // (bytes per entry, signed)\n"
          "        let kind = if l & 0xFFF00FF0 == 0xE7D00000 { Some((1u32, false)) }\n"
          "            else if l & 0xFFF00FF0 == 0xE19000F0 { Some((2, true)) }\n"
          "            else if l & 0xFFF00FF0 == 0xE19000B0 { Some((2, false)) } else { None };\n"
          "        if let (true, Some((size, signed))) = (w & 0xFFFFFFF0 == 0xE08FF100 && (l >> 12) & 0xF == rt, kind) {\n"
          "            let (rb, ri) = ((l >> 16) & 0xF, l & 0xF);\n"
          "            let back = |k: u32| if at >= image.text.addr + 4 * k { image.u32(at - 4 * k) } else { None };\n"
          "            let count = (2..12).find_map(|k| back(k).filter(|c| c & 0xFFFFF000 == 0xE3500000 | ri << 16)\n"
          "                .map(|c| (c & 0xFF).rotate_right(2 * ((c >> 8) & 0xF)) + 1));\n"
          "            let table = (2..256).find_map(|k| {\n"
          "                let i = back(k)?;\n"
          "                if i & 0xFF7FF000 != 0xE51F0000 | rb << 12 { return None; }\n"
          "                let lit = at - 4 * k + 8;\n"
          "                image.u32(if i & 0x00800000 != 0 { lit + (i & 0xFFF) } else { lit - (i & 0xFFF) })\n"
          "            });\n"
          "            if let (Some(n), Some(table)) = (count, table) {\n"
          "                if n <= 256 {\n"
          "                    for k in 0..n {\n"
          "                        if let Some(h) = image.u16(table + size * k) {\n"
          "                            let off = if size == 1 { (h & 0xFF) as i32 } else if signed { h as i16 as i32 } else { h as i32 };\n"
          "                            let target = (at + 8).wrapping_add((4 * off) as u32);\n"
          "                            if target >= image.text.addr && target < end { out.push((target, false)); }\n"
          "                        }\n"
          "                    }\n"
          "                }\n"
          "            }\n"
          "        }\n"
          "        at += 4;\n"
          "    }\n"
          "    out\n"
          "}\n\n"
          "fn unrolled_division_entries(image: &Image) -> Vec<(u32, bool)> {\n"
          "    let mut out = Vec::new();\n"
          "    let end = image.text.addr + image.text.size;\n"
          "    let mut at = image.text.addr + 4;\n"
          "    while at + 4 <= end {\n"
          "        if let Some(w) = image.u32(at) {\n"
          "            let r = w & 0xF;\n"
          "            let times3 = |p: Option<u32>| p.is_some_and(|p| p & 0x0FFFFFFF == 0x00800080 | r << 16 | r << 12 | r);\n"
          "            if w & 0x0FFFFFF0 == 0x008FF100 && w >> 28 != 0xF && at >= image.text.addr + 12\n"
          "                && (1..=3).any(|k| times3(image.u32(at - 4 * k))) {\n"
          "                for k in 0..32 {\n"
          "                    let target = at + 8 + 12 * k;\n"
          "                    if target < end {\n"
          "                        out.push((target, false));\n"
          "                    }\n"
          "                }\n"
          "            }\n"
          "        }\n"
          "        at += 4;\n"
          "    }\n"
          "    out\n"
          "}\n\n"
          "/// The entries of the tables of relative pointers to static initializers (see prepare_recomp.py).\n"
          "fn relative_initializers(image: &Image) -> Vec<(u32, bool)> {\n"
          "    let mut out = Vec::new();\n"
          "    let text_end = image.text.addr + image.text.size;\n"
          "    let literal = |at: u32, w: u32| image.u32(at.wrapping_add(8).wrapping_add(w & 0xFFF));\n"
          "    let mut at = image.text.addr;\n"
          "    while at + 16 <= text_end {\n"
          "        let (Some(a), Some(b), Some(c), Some(d)) =\n"
          "            (image.u32(at), image.u32(at + 4), image.u32(at + 8), image.u32(at + 12)) else { break };\n"
          "        if a & 0xFFFFF000 == 0xE59F4000 && b == 0xE08F4004 && c & 0xFFFFF000 == 0xE59F5000 && d == 0xE08F5005 {\n"
          "            if let (Some(x), Some(y)) = (literal(at, a), literal(at + 8, c)) {\n"
          "                let start = (at + 12).wrapping_add(x);\n"
          "                let end = (at + 20).wrapping_add(y);\n"
          "                if start < end && end - start <= 0x4000 {\n"
          "                    let mut e = start;\n"
          "                    while e + 4 <= end {\n"
          "                        if let Some(off) = image.u32(e) {\n"
          "                            let target = e.wrapping_add(off);\n"
          "                            if target & !1 >= image.text.addr && target & !1 < text_end {\n"
          "                                out.push((target & !1, target & 1 != 0));\n"
          "                            }\n"
          "                        }\n"
          "                        e += 4;\n"
          "                    }\n"
          "                }\n"
          "            }\n"
          "        }\n"
          "        at += 4;\n"
          "    }\n"
          "    out\n"
          "}\n\n"
          "/// A function returns if it reaches a return"))
    # `ble x; bgt y`: a conditional branch right after one with the opposite condition is always
    # taken (the flags didn't change), so nothing follows it. Discovery read on into the literal pool
    # and rejected such functions (Nintendo 3DS Sound's table at 0x2bac5c)
    edit(output / 'discover.rs',
         ("        } else {\n            arm::decode(addr, self.image.u32(addr)?)\n        }\n    }\n",
          "        } else {\n"
          "            let mut insn = arm::decode(addr, self.image.u32(addr)?)?;\n"
          "            // only when no instruction follows (a literal pool): otherwise another jump may reach\n"
          "            // the second branch with other flags\n"
          "            let pool_next = self.image.u32(addr + 4).map_or(true, |n| arm::decode(addr + 4, n).is_none());\n"
          "            if let (true, Op::Branch { link: false, .. }) = (pool_next, insn.op) {\n"
          "                // between them, only instructions of this branch's condition that leave the flags\n"
          "                // (`bhi x; movls r1, #1; bls y`)\n"
          "                let mut at = addr;\n"
          "                for _ in 0..3 {\n"
          "                    if insn.cond == Cond::Al || at < 4 {\n"
          "                        break;\n"
          "                    }\n"
          "                    at -= 4;\n"
          "                    let Some(prev) = self.image.u32(at).and_then(|w| arm::decode(at, w)) else { break };\n"
          "                    if matches!(prev.op, Op::Branch { link: false, .. }) && opposite(prev.cond) == Some(insn.cond) {\n"
          "                        insn.cond = Cond::Al;\n"
          "                    } else if !(prev.cond == insn.cond && matches!(prev.op, Op::DataProc { s: false, rd, .. } if rd != PC)) {\n"
          "                        break;\n"
          "                    }\n"
          "                }\n"
          "            }\n"
          "            Some(insn)\n"
          "        }\n    }\n"),
         ("/// A function returns if it reaches a return",
          "fn opposite(c: Cond) -> Option<Cond> {\n"
          "    use Cond::*;\n"
          "    Some(match c {\n"
          "        Eq => Ne, Ne => Eq, Cs => Cc, Cc => Cs, Mi => Pl, Pl => Mi, Vs => Vc, Vc => Vs,\n"
          "        Hi => Ls, Ls => Hi, Ge => Lt, Lt => Ge, Gt => Le, Le => Gt, Al => return None,\n"
          "    })\n"
          "}\n\n"
          "/// A function returns if it reaches a return"))
    # A call keeps the caller's flags live: libgcc's __divsi3 starts with `rsbmi r1, r1, #0` on the N
    # flag of the caller's `cmp r1, #0` (__aeabi_idivmod). Calls only wrote the flags, so that `cmp`
    # computed Z alone and the division read a stale N: 51 / 5 gave 0 whenever it was set, and 3DS
    # Link (libctru's fontCalcGlyphPos) drew every glyph from the first font sheet.
    edit(output / 'emit.rs',
         ("        Op::Branch { link: true, .. } | Op::BranchReg { link: true, .. } => (0, NZCV),",
          "        Op::Branch { link: true, .. } | Op::BranchReg { link: true, .. } => (NZCV, NZCV),"))
    # Virtual tables with empty slots (zeros) are still tables: MARIO KART 7's are, and a short
    # predicated method only in them (0x30a6a0: four of ten instructions unconditional) was never
    # recompiled. Up to three zeros in a row don't end a run.
    edit(output / 'discover.rs',
         ("            let mut run = Vec::new();\n"
          "            for a in (seg.addr..seg.addr + seg.size + 4).step_by(4) {\n"
          "                match img.u32(a).filter(|&w| a < seg.addr + seg.size && img.in_text(w & !1)) {",
          "            let mut run = Vec::new();\n"
          "            let mut zeros = 0;\n"
          "            for a in (seg.addr..seg.addr + seg.size + 4).step_by(4) {\n"
          "                if !run.is_empty() && a < seg.addr + seg.size && img.u32(a) == Some(0) && zeros < 3 {\n"
          "                    zeros += 1;\n"
          "                    continue;\n"
          "                }\n"
          "                zeros = 0;\n"
          "                match img.u32(a).filter(|&w| a < seg.addr + seg.size && img.in_text(w & !1)) {"),
         # the same address stored in two or more places of .rodata/.data (one method in several
         # vtables, a callback in several tables) is a pointer, as a table entry is
         ("        let tables = self.pointer_table_entries();\n",
          "        let mut tables = self.pointer_table_entries();\n"
          "        let mut stored: HashMap<u32, u32> = HashMap::new();\n"
          "        for seg in [&img.rodata, &img.data] {\n"
          "            for a in (seg.addr..seg.addr + seg.size).step_by(4) {\n"
          "                if let Some(w) = img.u32(a).filter(|&w| img.in_text(w & !1)) {\n"
          "                    *stored.entry(w).or_insert(0) += 1;\n"
          "                }\n"
          "            }\n"
          "        }\n"
          "        tables.extend(stored.into_iter().filter(|&(_, n)| n >= 2).map(|(w, _)| w));\n"
          # tables of records with a function in each ({name, types, function, name}: WarioWare Gold's
          # commands): the same place of four or more records in a row points into .text
          "        for seg in [&img.rodata, &img.data] {\n"
          "            let code = |a: u32| img.u32(a).filter(|&w| a < seg.addr + seg.size && img.in_text(w & !1));\n"
          "            for step in (8..=32).step_by(4) {\n"
          "                for first in (seg.addr..seg.addr + seg.size).step_by(4) {\n"
          "                    if code(first).is_none() || (first >= seg.addr + step && code(first - step).is_some()) {\n"
          "                        continue;\n"
          "                    }\n"
          "                    let run: Vec<u32> = (0..).map_while(|i| code(first + i * step)).collect();\n"
          "                    if run.len() >= 4 {\n"
          "                        tables.extend(run);\n"
          "                    }\n"
          "                }\n"
          "            }\n"
          "        }\n"),
         # entry points learned at run time: a jump to code that wasn't recompiled is written to the
         # title's entries.txt (home_menu/module.cpp) and the title is rebuilt with it
         # (RECOMP_EXTRA_ENTRIES, install_title.ps1): one address a line, in hex, Thumb with bit 0 set
         ("            .chain(byte_jump_tables(image)) {\n",
          "            .chain(byte_jump_tables(image)).chain(extra_entries(image)) {\n"),
         ("/// A function returns if it reaches a return",
          "/// Entry points learned at run time, and landing pads (RECOMP_EXTRA_ENTRIES: files separated\n"
          "/// by `;`, one hex address a line; home_menu/exceptions.py writes the pads).\n"
          "/// Functions that return though they seem not to (RECOMP_RETURNING, home_menu/exceptions.py:\n"
          "/// those with landing pads, which return through them even when every path of theirs throws).\n"
          "fn returning_functions() -> Vec<u32> {\n"
          "    let Ok(path) = std::env::var(\"RECOMP_RETURNING\") else { return Vec::new() };\n"
          "    let text = std::fs::read_to_string(&path).unwrap_or_default();\n"
          "    text.lines().filter_map(|l| u32::from_str_radix(l.trim(), 16).ok()).collect()\n"
          "}\n\n"
          "fn extra_entries(image: &Image) -> Vec<(u32, bool)> {\n"
          "    let Ok(path) = std::env::var(\"RECOMP_EXTRA_ENTRIES\") else { return Vec::new() };\n"
          "    let text: String = path.split(';').filter_map(|p| std::fs::read_to_string(p).ok())\n"
          "        .collect::<Vec<_>>().join(\"\\n\");\n"
          "    let out: Vec<(u32, bool)> = text\n"
          "        .lines()\n"
          "        .filter_map(|l| u32::from_str_radix(l.trim().trim_start_matches(\"0x\"), 16).ok())\n"
          "        .filter(|&v| image.in_text(v & !1))\n"
          "        .map(|v| (v & !1, v & 1 != 0))\n"
          "        .collect();\n"
          "    println!(\"entry points learned at run time: {} ({path})\", out.len());\n"
          "    out\n"
          "}\n\n"
          "/// A function returns if it reaches a return"))
    # ARM's compiler (armcc) switch helper __ARM_common_switch8, called from Thumb code with `blx`
    # (the Camera applet, 0x17e290): `ldrb r12, [lr, #-1]; cmp r3, r12; ldrbhs r3, [lr, r12];
    # ldrblo r3, [lr, r3]; add r12, lr, r3, lsl #1; bx r12`. The bytes after the call are its table
    # (count N, N cases, the default), not code. The call is a jump table of the function that makes
    # it: its cases are part of that function (they go back into its body), emitted as a switch on
    # r3. Before, the table ran as instructions after the case returned (`asrs r4, r1, #32` broke the
    # caller's r4: a write fault at 0x31000000).
    edit(output / 'discover.rs',
         ("    let mut noreturn: HashSet<u32> = longjmps.clone();\n",
          "    let mut noreturn: HashSet<u32> = longjmps.clone();\n"
          "    noreturn.extend(switch8_helpers(image).iter().copied());\n"),
         ("        found.extend(longjmps.iter().copied());\n",
          "        found.extend(longjmps.iter().copied());\n"
          "        found.extend(switch8_helpers(image).iter().copied());\n"),
         ("                    Flow::Call {\n"
          "                        target,\n"
          "                        thumb: callee_thumb,\n"
          "                    } => {\n"
          "                        call(&mut e, target, callee_thumb);\n",
          "                    Flow::Call { target, .. } if thumb && switch8_helpers(self.image).contains(&target)\n"
          "                        && switch8_cases(self.image, addr).is_some() =>\n"
          "                    {\n"
          "                        let cases = switch8_cases(self.image, addr).unwrap();\n"
          "                        pending.extend(cases.iter().copied());\n"
          "                        e.f.jump_tables.push((addr, cases));\n"
          "                    }\n"
          "                    Flow::Call {\n"
          "                        target,\n"
          "                        thumb: callee_thumb,\n"
          "                    } => {\n"
          "                        call(&mut e, target, callee_thumb);\n"),
         ("/// A function returns if it reaches a return",
          r'''/// armcc's __ARM_common_switch8 (ARM code, the table after the Thumb `blx` that calls it).
fn switch8_helpers(image: &Image) -> &'static HashSet<u32> {
    static FOUND: std::sync::OnceLock<HashSet<u32>> = std::sync::OnceLock::new();
    FOUND.get_or_init(|| {
        const BODY: [u32; 6] = [0xE55EC001, 0xE153000C, 0x27DE300C, 0x37DE3003, 0xE08EC083, 0xE12FFF1C];
        let mut found = HashSet::new();
        let end = image.text.addr + image.text.size;
        let mut addr = image.text.addr;
        while addr + 24 <= end {
            if (0..6).all(|k| image.u32(addr + 4 * k as u32) == Some(BODY[k])) {
                found.insert(addr);
            }
            addr += 4;
        }
        if !found.is_empty() {
            println!("armcc switch8 helpers: {}", found.len());
        }
        found
    })
}

/// The cases of the switch8 call at `site` (Thumb): at the return address r, the count N, then N
/// case bytes and the default one; index k jumps to r + 2 * byte. N + 1 targets, the default last.
fn switch8_cases(image: &Image, site: u32) -> Option<Vec<u32>> {
    let byte = |a: u32| image.u16(a & !1).map(|h| if a & 1 != 0 { (h >> 8) as u32 } else { (h & 0xFF) as u32 });
    let ret = site + 4;
    let n = byte(ret)?;
    (0..=n).map(|i| byte(ret + 1 + i).map(|b| ret + 2 * b).filter(|&c| image.in_text(c))).collect()
}

/// A function returns if it reaches a return'''))
    edit(output / 'emit.rs',
         ("                Flow::Next | Flow::Call { .. } | Flow::IndirectCall => to(next, &mut succ[i], &mut exits[i]),\n",
          "                Flow::Call { .. } if tables.contains_key(&insn.addr) => {\n"
          "                    for &t in tables[&insn.addr] {\n"
          "                        to(t, &mut succ[i], &mut exits[i]);\n"
          "                        labels.insert(t);\n"
          "                    }\n"
          "                }\n"
          "                Flow::Next | Flow::Call { .. } | Flow::IndirectCall => to(next, &mut succ[i], &mut exits[i]),\n"),
         ("        if let Some(targets) = table {\n",
          "        // armcc's switch8 call (discover.rs): what the helper does, with the table known\n"
          "        if let (Some(targets), Op::Branch { link: true, .. }) = (table, &insn.op) {\n"
          "            let ret = insn.addr + 4;\n"
          "            let last = targets.len() - 1;\n"
          "            writeln!(o, \"ctx->r[14] = 0x{:08x}u;\", ret | 1).unwrap();\n"
          "            writeln!(o, \"switch (ctx->r[3]) {{\").unwrap();\n"
          "            for (i, &t) in targets.iter().enumerate() {\n"
          "                let label = if i == last { \"default\".to_string() } else { format!(\"case {i}\") };\n"
          "                writeln!(o, \"{label}: ctx->r[3] = {}u; ctx->r[12] = 0x{:08x}u; {}\", (t - ret) / 2, t | 1,\n"
          "                    self.exit(f, insn.addr, Exit::Goto(t))).unwrap();\n"
          "            }\n"
          "            writeln!(o, \"}}\").unwrap();\n"
          "            return o;\n"
          "        }\n"
          "        if let Some(targets) = table {\n"))
    # after a call that doesn't come back (longjmp, abort), the C function returns: it used to run on
    # into whatever was emitted next
    edit(output / 'emit.rs',
         ("            if self.falls_through(insn) && next_emitted != Some(next) {\n"
          "                writeln!(out, \"    {}\", self.exit(f, insn.addr, Exit::Goto(next))).unwrap();\n"
          "            }\n",
          "            if self.falls_through(insn) && next_emitted != Some(next) {\n"
          "                writeln!(out, \"    {}\", self.exit(f, insn.addr, Exit::Goto(next))).unwrap();\n"
          "            }\n"
          "            if let Flow::Call { target, .. } = flow(insn)\n"
          "                && insn.cond == Cond::Al\n"
          "                && self.noreturn.contains(&target)\n"
          "                && !self.analysis.pops_caller.contains(&target)\n"
          "                && next_emitted.is_some()\n"
          "            {\n"
          "                writeln!(out, \"    return;\").unwrap();\n"
          "            }\n"))
    # armcc's Thumb code jumps far with `bl` (no `b` reaches): `bge 0x11942e; bl 0x118a5a` goes back
    # to a loop's head (the Camera applet), lr unused. As a call, the loop's head became a function
    # that ran the rest of the body and its epilogue, then came back with the caller's registers
    # popped. Such a `bl` goes backwards further than a `b` reaches (2 KiB), to an address only it
    # refers to, in the middle of a body: no push {.., lr} there, and the instruction before falls
    # into it (plainly code: no return, branch, padding or literal).
    edit(output / 'discover.rs',
         ("                let Some(insn) = self.decode(addr, thumb) else {\n"
          "                    issue(&mut e, IssueKind::Undecodable, addr);\n"
          "                    continue;\n"
          "                };\n"
          "                e.f.insns.insert(addr, insn);\n",
          "                let Some(mut insn) = self.decode(addr, thumb) else {\n"
          "                    issue(&mut e, IssueKind::Undecodable, addr);\n"
          "                    continue;\n"
          "                };\n"
          "                if let Op::Branch { link, exchange, .. } = &mut insn.op\n"
          "                    && thumb && *link && !*exchange && thumb_far_jumps(self.image).contains(&addr)\n"
          "                {\n"
          "                    *link = false;\n"
          "                }\n"
          "                e.f.insns.insert(addr, insn);\n"),
         ("/// A function returns if it reaches a return",
          r'''/// Thumb `bl` sites that are far jumps (see prepare_recomp.py), worked out once.
fn thumb_far_jumps(image: &Image) -> &'static HashSet<u32> {
    static FOUND: std::sync::OnceLock<HashSet<u32>> = std::sync::OnceLock::new();
    FOUND.get_or_init(|| {
        let end = image.text.addr + image.text.size;
        let bl = |at: u32| -> Option<u32> {
            let (h1, h2) = (image.u16(at)?, image.u16(at + 2)?);
            if h1 & 0xF800 != 0xF000 || h2 & 0xF800 != 0xF800 {
                return None;
            }
            let off = (((h1 & 0x7FF) as u32) << 12) | (((h2 & 0x7FF) as u32) << 1);
            Some((at + 4).wrapping_add(((off << 9) as i32 >> 9) as u32))
        };
        let mut refs: HashMap<u32, u32> = HashMap::new();
        let mut at = image.text.addr;
        while at + 4 <= end {
            if let Some(t) = bl(at) {
                *refs.entry(t).or_insert(0) += 1;
            }
            at += 2;
        }
        let mut words: HashSet<u32> = HashSet::new();
        for seg in [&image.text, &image.rodata, &image.data] {
            for a in (seg.addr..seg.addr + seg.size).step_by(4) {
                if let Some(w) = image.u32(a) {
                    words.insert(w & !1);
                }
            }
        }
        // the instruction before t carries on into it, and is plainly code, not the end of a
        // literal pool: a call, or an immediate move/compare/add, a high-register move, a load or store
        let falls_into = |t: u32| -> bool {
            if let (Some(a), Some(b)) = (image.u16(t - 4), image.u16(t - 2))
                && a & 0xF800 == 0xF000 && b & 0xE800 == 0xE800
            {
                return true; // a call returns here
            }
            if t % 4 == 0
                && let Some(w) = image.u32(t - 4)
                && ((0x100000..0x10000000).contains(&w) || w < 0x10000 || w >= 0xFFFF0000)
            {
                return false; // an address or a small constant
            }
            let Some(h) = image.u16(t - 2) else { return false };
            (0x2000..0x4000).contains(&h) || (h & 0xFF00 == 0x4600 && h != 0x46C0) || (0x6000..0xA000).contains(&h)
        };
        // a leaf function: straight on from t, `bx lr` comes before any `pop {.., pc}` or `b`
        // (a far jump goes to the middle of a function, which ends like its function does)
        let leaf = |t: u32| -> bool {
            let mut a = t;
            for _ in 0..96 {
                let Some(h) = image.u16(a) else { return false };
                if h == 0x4770 {
                    return true;
                }
                if h & 0xFF00 == 0xBD00 || h & 0xF800 == 0xE000 {
                    return false;
                }
                a += if h & 0xF800 == 0xF000 { 4 } else { 2 };
            }
            false
        };
        let mut found = HashSet::new();
        let mut at = image.text.addr;
        while at + 4 <= end {
            if let Some(t) = bl(at)
                // a `b` reaches 2 KiB: armcc only uses `bl` further away; a function starts with push {.., lr}
                && t < at && at - t > 2048 && t > image.text.addr + 4 && t & 1 == 0
                && image.u16(t).map_or(false, |h| h & 0xFF00 != 0xB500)
                && refs.get(&t) == Some(&1) && !words.contains(&t) && falls_into(t) && !leaf(t)
            {
                found.insert(at);
            }
            at += 2;
        }
        if !found.is_empty() {
            println!("Thumb far jumps made with bl: {}", found.len());
        }
        found
    })
}

/// A function returns if it reaches a return'''))
    # `movne lr, pc; movne pc, r1` (armcc's call through a pointer, conditional): a call that comes
    # back after the jump. lr wasn't resolved through the conditional `mov`, so it was taken for a
    # jump out of the function, and the rest of it was lost: the exception object's cleanup
    # (Miiverse 0x24d7c4) came back without popping its frame.
    edit(output / 'discover.rs',
         ("                            let ret = match self.resolve(&e.f, site, LR, 0) {\n"
          "                                Some(Value::Const(r)) if self.image.in_text(r & !1) && (r & 1 != 0) == insn.thumb => {\n"
          "                                    Some(r & !1)\n"
          "                                }\n"
          "                                _ => None,\n"
          "                            };\n",
          "                            let ret = match self.resolve(&e.f, site, LR, 0) {\n"
          "                                Some(Value::Const(r)) if self.image.in_text(r & !1) && (r & 1 != 0) == insn.thumb => {\n"
          "                                    Some(r & !1)\n"
          "                                }\n"
          "                                _ => None,\n"
          "                            }\n"
          "                            .or_else(|| {\n"
          "                                // `mov<c> lr, pc` just before, with the same condition (ARM)\n"
          "                                let prev = e.f.insns.get(&site.wrapping_sub(4))?;\n"
          "                                let set_lr = !insn.thumb && !prev.thumb && prev.cond == insn.cond && matches!(\n"
          "                                    &prev.op,\n"
          "                                    Op::DataProc { op: DpOp::Mov, rd: LR, op2: Operand2::Reg(s), .. }\n"
          "                                        if s.rm == PC && s.kind == ShiftKind::Lsl && s.amount == ShiftAmount::Imm(0)\n"
          "                                );\n"
          "                                set_lr.then_some(site + 4)\n"
          "                            });\n"))
    # `ldr r3, =main; ldr lr, =exit; bx r3` (libctru's start-up): main comes back to exit, not to
    # whoever called the start-up. It was a plain jump to main, and no homebrew ran its closing code:
    # a launcher never said what to open next
    edit(output / 'discover.rs',
         ("                        e.f.resolved.insert(site, Resolved::Target(t));\n"
          "                        if !is_call {\n"
          "                            e.f.tail_calls.push(t & !1);\n"
          "                        }\n",
          "                        e.f.resolved.insert(site, Resolved::Target(t));\n"
          "                        let back = e.f.insns.get(&site.wrapping_sub(4)).and_then(|p| match p.op {\n"
          "                            Op::Mem { load: true, size: MemSize::Word, rt: LR, addr: MemAddr::Abs(lit), .. }\n"
          "                                if !insn.thumb && !p.thumb && !is_call => self.image.u32(lit),\n"
          "                            _ => None,\n"
          "                        });\n"
          "                        match back {\n"
          "                            Some(r) if r & 1 == 0 && self.image.in_text(r) => {\n"
          "                                e.f.manual_calls.insert(site, r);\n"
          "                                e.callees.push((r, false));\n"
          "                                e.f.tail_calls.push(r);\n"
          "                            }\n"
          "                            _ if !is_call => e.f.tail_calls.push(t & !1),\n"
          "                            _ => {}\n"
          "                        }\n"))
    edit(output / 'emit.rs',
         ("            Exit::Goto(t) if f.insns.contains_key(&t) && t <= site => {\n",
          "            Exit::TailCall(t) if f.manual_calls.contains_key(&site) => {\n"
          "                let resume = self.exit(f, site, Exit::Goto(f.manual_calls[&site]));\n"
          "                if self.is_function(t) { format!(\"{}(ctx); {resume}\", fn_name(t)) }\n"
          "                else { format!(\"recomp_call_indirect(ctx, 0x{t:08x}u); {resume}\") }\n"
          "            }\n"
          "            Exit::Goto(t) if f.insns.contains_key(&t) && t <= site => {\n"))
    # A pointer to an ARM function that starts with `push {.., lr}` is a function even when most of its
    # first instructions are conditional: the ratio of unconditional ones (meant to reject data that
    # decodes as ARM) threw away small predicated functions reached only through a pointer, as the
    # managers of std::function (Minecraft 0x118458: cmp/ldreq/streq/beq.., in a literal pool, called
    # with `blx r3`). Data almost never starts with that prologue
    edit(output / 'discover.rs',
         ("    fn plausible_entry(&self, start: u32, thumb: bool, in_table: bool) -> bool {\n"
          "        let mut addr = start;\n",
          "    fn plausible_entry(&self, start: u32, thumb: bool, in_table: bool) -> bool {\n"
          "        let in_table = in_table || (!thumb && is_push_lr(self.decode(start, false)));\n"
          "        let mut addr = start;\n"))
    shared_bodies(output)
    print(f'recomp for titles: {output}')


if __name__ == '__main__':
    main()
