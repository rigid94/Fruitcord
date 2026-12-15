# the tests' two pictures, drawn here: left half red, right half blue
import io, sys
from PIL import Image
def arr(name, data):
    out = 'static const unsigned char %s[] = {' % name
    for i, b in enumerate(data): out += ('\n    ' if i % 24 == 0 else '') + '%d,' % b
    return out + '\n};\n'
png = Image.new('RGB', (8, 4)); png.paste((230, 20, 20), (0, 0, 4, 4)); png.paste((20, 20, 230), (4, 0, 8, 4))
jpg = Image.new('RGB', (64, 32)); jpg.paste((230, 20, 20), (0, 0, 32, 32)); jpg.paste((20, 20, 230), (32, 0, 64, 32))
a = io.BytesIO(); png.save(a, 'PNG'); b = io.BytesIO(); jpg.save(b, 'JPEG', quality=92)
open(sys.argv[1], 'w').write('// pic_fixture.h - two small pictures for the tests (made by tools/mkfix.py): left half red (230, 20, 20), right half\n// blue (20, 20, 230). PIC_PNG is 8 x 4, PIC_JPG is 64 x 32.\n#pragma once\n' + arr('PIC_PNG', a.getvalue()) + arr('PIC_JPG', b.getvalue()))
