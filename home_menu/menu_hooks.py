"""Calls home_menu/title_dialog.cpp and panel_button.cpp from the recompiled HOME Menu (home_menu/build.ps1, after recompiling it).

    python home_menu/menu_hooks.py <generated/home-menu>
"""
import sys
from pathlib import Path

INSTEAD = {'home_dialog_start', 'home_panel_button', 'home_panel_press'}  # these say whether the function is still to run
HOOKS = {
    0x002de73c: 'home_dialog_begin',   # dialog 133 begins
    0x002de098: 'home_dialog_start',   # it is connected: the download starts. True: done here
    0x002965f0: 'home_dialog_over',    # every frame of the grid, with no dialog: (the menu's scene, ...)
    0x002dda10: 'home_dialog_frame',   # every frame of the download dialogs (132, 133): r0 = the dialogs' object
    0x002ddd08: 'home_dialog_failed',  # what the dialog says when the download couldn't be done
    0x0027f388: 'home_panel_begin',    # the settings panel is about to be built (the start of 0x27fb08)
    0x001ee3d8: 'home_panel_button',   # it makes one of its buttons
    0x00281264: 'home_panel_press',    # one is pressed
}


def insert(folder, hooks, instead):
    """`hooks`: {function: what it calls first}; those in `instead` may stand in for it."""
    wanted = dict(hooks)
    for path in sorted(Path(folder).glob('*.c')):
        text = path.read_text(encoding='utf-8')
        changed = text
        for address, name in list(wanted.items()):
            start = f'void f_{address:08x}(Ctx *RECOMP_RESTRICT ctx) {{\n'
            enter = f'    RECOMP_ENTER(ctx, 0x{address:08x}u);\n'
            if start not in changed:
                continue
            del wanted[address]
            kind = 'int' if name in instead else 'void'
            call = f'if ({name}(ctx)) return;' if name in instead else f'{name}(ctx);'
            if f'{kind} {name}(Ctx *ctx);' in changed:
                continue
            if start + enter not in changed:
                sys.exit(f'menu_hooks: f_{address:08x} does not begin as expected')
            changed = changed.replace(start + enter, f'{kind} {name}(Ctx *ctx);\n{start}{enter}    {call}\n')
        if changed != text:
            path.write_text(changed, encoding='utf-8', newline='\n')
    if wanted:
        sys.exit('menu_hooks: not found: ' + ', '.join(f'{a:08x}' for a in wanted))


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    insert(sys.argv[1], HOOKS, INSTEAD)
