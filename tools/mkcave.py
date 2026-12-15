#!/usr/bin/env python3
"""mkcave.py <cave.c> <out.h>: compile a small C file into the raw machine code that goes into the game's process
(execute-only code space, any address): its .text as a byte array plus each function's offset. Refuses code that
needs anything besides its own instructions (data, relocations)."""
import os, re, subprocess, sys, tempfile
src, out = sys.argv[1], sys.argv[2]
with tempfile.TemporaryDirectory() as d:
    o, b = os.path.join(d, 'cave.o'), os.path.join(d, 'cave.bin')
    subprocess.check_call(['clang', '-target', 'x86_64-unknown-freebsd', '-O2', '-ffreestanding', '-fno-builtin',
                           '-fno-stack-protector', '-fno-jump-tables', '-fcf-protection=none', '-mgeneral-regs-only',
                           '-fno-asynchronous-unwind-tables', '-fno-pic', '-Wall', '-Werror', '-c', '-o', o, src])
    secs = subprocess.check_output(['llvm-readelf', '-S', '-W', o], text=True)
    for name, size in re.findall(r'\]\s+(\.\S+)\s+\S+\s+[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+)', secs):
        if (name.startswith(('.rodata', '.data', '.bss')) or name.startswith('.rela.text')) and int(size, 16):
            sys.exit('%s: the cave has a %s section (%s bytes): it must be code only' % (src, name, size))
    subprocess.check_call(['llvm-objcopy', '-O', 'binary', '--only-section=.text', o, b])
    code = open(b, 'rb').read()
    syms = [l.split() for l in subprocess.check_output(['llvm-nm', '--defined-only', o], text=True).splitlines()]
lines = ['// made by tools/mkcave.py from %s: do not edit' % src.replace('\\', '/'),
         'static const unsigned char CAVE[%d] = {' % len(code)]
lines += ['    ' + ','.join('0x%02x' % c for c in code[i:i + 20]) + ',' for i in range(0, len(code), 20)]
lines += ['};'] + ['#define %s 0x%x' % (s[2].upper(), int(s[0], 16)) for s in syms if len(s) == 3 and s[1] == 'T']
open(out, 'w', newline='\n').write('\n'.join(lines) + '\n')
print('%s: %d bytes of code' % (out, len(code)))
