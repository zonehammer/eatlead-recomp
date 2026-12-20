"""Draws Eat Lead's button prompts into assets/hd_textures/<xbox|playstation|keyboard>/.

Every button the game shows (menus, HUD, tutorials) comes from one 256x256 sheet of
glossy icons (k_8_8_8_8, 4 x 5 of them). The runtime (prompts.cpp) knows the sheet
by a hash of its pixels and gives the GPU a picture four times its size instead:
the Xbox set redrawn sharp, the PlayStation set, or for the keyboard and mouse the
key bound to each button (layout.txt says where each one goes). Only the project's
own drawings are written - no game art.

    python tools/make_prompt_icons.py [preview.png]
"""
import os, re, sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'assets', 'hd_textures')
BOLD = 'C:/Windows/Fonts/arialbd.ttf'
SHEET = 'D9562E31FDC4F565'   # the button sheet's hash (prompts.cpp LinearBlocks)
X = 4    # the pictures are this many times the game's size
SS = 4   # supersampling

# Where each icon sits in the 256x256 sheet (its solid part): x0, y0, x1, y1.
ICONS = {
    'A': (0, 0, 46, 44), 'X': (48, 1, 94, 45), 'B': (97, 1, 143, 45), 'Y': (146, 1, 192, 45),
    'BACK': (0, 50, 47, 92), 'START': (50, 50, 96, 92), 'LS': (99, 48, 147, 92), 'RS': (150, 48, 197, 92),
    'LB': (0, 107, 48, 127), 'RB': (50, 107, 96, 127), 'RT': (99, 98, 144, 138), 'LT': (148, 98, 193, 138),
    'DRIGHT': (1, 144, 45, 188), 'DLEFT': (51, 144, 95, 188), 'DDOWN': (101, 144, 145, 188), 'DUP': (150, 144, 194, 188),
    'L3': (2, 196, 50, 239), 'R3': (52, 196, 99, 239), 'DLR': (106, 196, 151, 237), 'DUD': (154, 196, 198, 238),
}

# ---- Drawing ----
WHITE, INK = (255, 255, 255, 255), (12, 12, 14, 255)
XBOX = {'A': ((112, 200, 40), (36, 112, 16)), 'B': ((230, 50, 44), (120, 14, 12)),
        'X': ((40, 110, 230), (12, 40, 130)), 'Y': ((236, 214, 40), (128, 108, 8))}
PS = {'A': (124, 178, 240), 'B': (246, 92, 100), 'X': (232, 140, 210), 'Y': (70, 214, 170)}
DARK = ((92, 92, 96), (34, 34, 38))      # a stick, the D-pad, PlayStation's face buttons
LIGHT = ((236, 236, 238), (150, 150, 156))   # the shoulder buttons, triggers, Back / Start


class Pic:
    """The whole sheet, drawn at X * SS."""
    def __init__(self, w=256, h=256):
        self.k = X * SS
        self.im = Image.new('RGBA', (int(w * self.k), int(h * self.k)), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.im)
    def p(self, *v): return [a * self.k for a in v]
    def font(self, size): return ImageFont.truetype(BOLD, max(1, int(size * self.k)))
    def text(self, s, cx, cy, size, fill=WHITE, edge=0.0, edge_fill=INK, width=None):
        f = self.font(size)
        bb = self.d.textbbox((0, 0), s, font=f)
        if width and bb[2] - bb[0] > width * self.k:
            return self.text(s, cx, cy, size * width * self.k / (bb[2] - bb[0]), fill, edge, edge_fill)
        x, y = cx * self.k - (bb[0] + bb[2]) / 2, cy * self.k - (bb[1] + bb[3]) / 2
        st = int(size * edge * self.k)
        self.d.text((x, y), s, font=f, fill=fill, stroke_width=st, stroke_fill=edge_fill)
    def mask(self): return Image.new('L', self.im.size, 0)
    def fill(self, m, top, bottom, box):
        """Paints mask m with a vertical gradient over box (sheet pixels)."""
        y0, y1 = int(box[1] * self.k), int(box[3] * self.k)
        g = Image.new('RGBA', self.im.size, (0, 0, 0, 0))
        gd = ImageDraw.Draw(g)
        for y in range(max(0, y0), min(self.im.height, y1 + 1)):
            t = (y - y0) / max(1, y1 - y0)
            c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
            gd.line([(0, y), (self.im.width, y)], fill=c)
        self.im.paste(g, (0, 0), m)
    def gloss(self, m, box, strength=150):
        """The shine on the top half of a shape."""
        x0, y0, x1, y1 = box
        h = Image.new('L', self.im.size, 0)
        ImageDraw.Draw(h).ellipse(self.p(x0 + (x1 - x0) * 0.1, y0 + (y1 - y0) * 0.04, x1 - (x1 - x0) * 0.1, y0 + (y1 - y0) * 0.55), fill=strength)
        h = h.filter(ImageFilter.GaussianBlur(self.k * 0.8))
        self.im.paste((255, 255, 255, 255), (0, 0), ImageChops.multiply(h, m))
    def shape(self, draw, box, colours, rim=True, gloss=150):
        """A glossy shape: dark outline, thin light edge, gradient face, shine."""
        top, bottom = colours
        outer = self.mask(); draw(ImageDraw.Draw(outer), 0)
        self.im.paste(INK, (0, 0), outer)
        if rim:
            ring = self.mask(); draw(ImageDraw.Draw(ring), 0.06)
            self.im.paste((210, 210, 214, 255), (0, 0), ring)
        face = self.mask(); draw(ImageDraw.Draw(face), 0.11 if rim else 0.07)
        self.fill(face, top, bottom, box)
        if gloss:
            self.gloss(face, box, gloss)
        return face
    def out(self):
        return self.im.resize((self.im.width // SS, self.im.height // SS), Image.LANCZOS)


def inset(box, t):
    x0, y0, x1, y1 = box
    s = min(x1 - x0, y1 - y0) * t
    return x0 + s, y0 + s, x1 - s, y1 - s


def disc(c, box, colours, gloss=150):
    def draw(d, t): d.ellipse(c.p(*inset(box, t)), fill=255)
    return c.shape(draw, box, colours, gloss=gloss)


def pill(c, box, colours, radius=0.5, gloss=150):
    def draw(d, t):
        b = inset(box, t)
        d.rounded_rectangle(c.p(*b), radius=(b[3] - b[1]) * radius * c.k, fill=255)
    return c.shape(draw, box, colours, gloss=gloss)


def poly(c, pts, fill=WHITE, edge=None):
    q = [(x * c.k, y * c.k) for x, y in pts]
    if edge:
        c.d.line(q + q[:2], fill=INK, width=int(edge * c.k), joint='curve')
    c.d.polygon(q, fill=fill)


def arrow(c, cx, cy, size, dx, dy, fill=WHITE):
    a = size / 2
    poly(c, [(cx + dx * a, cy + dy * a), (cx - dx * a * 0.7 - dy * a, cy - dy * a * 0.7 + dx * a),
             (cx - dx * a * 0.7 + dy * a, cy - dy * a * 0.7 - dx * a)], fill)


def ps_symbol(c, b, cx, cy, s, fill):
    k, r, w = c.k, s / 2, s * 0.17
    W = int(w * k)
    if b == 'A':
        q = r * 0.8
        for sy in (-1, 1):
            c.d.line(c.p(cx - q, cy - sy * q, cx + q, cy + sy * q), fill=fill, width=W)
    elif b == 'B':
        c.d.ellipse(c.p(cx - r * 0.9, cy - r * 0.9, cx + r * 0.9, cy + r * 0.9), outline=fill, width=W)
    elif b == 'X':
        q = r * 0.78
        c.d.rectangle(c.p(cx - q, cy - q, cx + q, cy + q), outline=fill, width=W)
    else:
        t = r * 1.05
        q = [(cx * k, (cy - t * 0.9) * k), ((cx + t) * k, (cy + t * 0.7) * k), ((cx - t) * k, (cy + t * 0.7) * k)]
        c.d.line(q + q[:2], fill=fill, width=W, joint='curve')


def face_button(c, b, box, ps):
    x0, y0, x1, y1 = box
    cx, cy, s = (x0 + x1) / 2, (y0 + y1) / 2, min(x1 - x0, y1 - y0)
    if ps:
        disc(c, box, DARK)
        ps_symbol(c, b, cx, cy + (s * 0.03 if b == 'Y' else 0), s * 0.46, PS[b] + (255,))
    else:
        top, bottom = XBOX[b]
        disc(c, box, (tuple(min(255, v + 40) for v in top), bottom))
        c.text(b, cx, cy + s * 0.02, s * 0.56, fill=tuple(int(v * 0.55) for v in bottom) + (255,),
               edge=0.05, edge_fill=tuple(min(255, v + 90) for v in top) + (255,))


def stick(c, box, label, press=False):
    x0, y0, x1, y1 = box
    if press:
        y0 += (y1 - y0) * 0.18
    b = (x0, y0, x1, y1)
    disc(c, b, DARK, gloss=90)
    cx, cy, s = (x0 + x1) / 2, (y0 + y1) / 2, min(x1 - x0, y1 - y0)
    c.text(label, cx, cy, s * (0.42 if len(label) == 1 else 0.36), fill=(200, 200, 204, 255))
    if press:   # push it in
        a = s * 0.13
        poly(c, [(cx - a * 0.5, box[1]), (cx + a * 0.5, box[1]), (cx + a * 0.5, box[1] + a * 1.4), (cx + a * 1.2, box[1] + a * 1.4),
                 (cx, box[1] + a * 2.7), (cx - a * 1.2, box[1] + a * 1.4), (cx - a * 0.5, box[1] + a * 1.4)], WHITE, s * 0.04)


def shoulder(c, box, label):
    pill(c, box, LIGHT, radius=0.32)
    x0, y0, x1, y1 = box
    c.text(label, (x0 + x1) / 2, (y0 + y1) / 2, (y1 - y0) * 0.62, fill=(60, 60, 66, 255), width=(x1 - x0) * 0.7)


def trigger(c, box, label, right):
    x0, y0, x1, y1 = box
    w, h = x1 - x0, y1 - y0
    def draw(d, t):
        s = min(w, h) * t
        a, b2, cc, dd = x0 + s, y0 + s, x1 - s, y1 - s
        # A trigger seen from behind: square on the outside, a scoop out of the inner top corner.
        if right:
            pts = [(a, b2), (cc, b2), (cc - w * 0.05, b2 + h * 0.12), (a + w * 0.58, b2 + h * 0.48), (a + w * 0.5, dd), (a, dd)]
        else:
            pts = [(a, b2), (cc, b2), (cc, dd), (cc - w * 0.5, dd), (cc - w * 0.58, b2 + h * 0.48), (a + w * 0.05, b2 + h * 0.12)]
        d.polygon([(px * c.k, py * c.k) for px, py in pts], fill=255)
    c.shape(draw, box, LIGHT, gloss=120)
    tx = x0 + w * (0.3 if right else 0.7)
    c.text(label, tx, y0 + h * 0.52, h * 0.34, fill=(60, 60, 66, 255), width=w * 0.46)


def dpad(c, box, lit, ps):
    x0, y0, x1, y1 = box
    cx, cy, s = (x0 + x1) / 2, (y0 + y1) / 2, min(x1 - x0, y1 - y0)
    disc(c, box, DARK, gloss=70)
    r = s / 2 * 0.62
    dirs = {'UP': (0, -1), 'DOWN': (0, 1), 'LEFT': (-1, 0), 'RIGHT': (1, 0)}
    if ps:   # four separate pads
        for name, (dx, dy) in dirs.items():
            q = [(cx + r * (u * dx - v * dy), cy + r * (u * dy + v * dx)) for u, v in
                 ((0.2, 0), (0.42, 0.3), (1.08, 0.3), (1.08, -0.3), (0.42, -0.3))]
            poly(c, q, WHITE if name in lit else (110, 110, 116, 255))
    else:    # the cross, the lit arms white
        a = s * 0.13
        poly(c, [(cx - a, cy - r * 1.1), (cx + a, cy - r * 1.1), (cx + a, cy - a), (cx + r * 1.1, cy - a), (cx + r * 1.1, cy + a),
                 (cx + a, cy + a), (cx + a, cy + r * 1.1), (cx - a, cy + r * 1.1), (cx - a, cy + a), (cx - r * 1.1, cy + a),
                 (cx - r * 1.1, cy - a), (cx - a, cy - a)], (70, 70, 76, 255))
        for name in lit:
            dx, dy = dirs[name]
            arrow(c, cx + dx * r * 0.72, cy + dy * r * 0.72, s * 0.2, dx, dy)


def back_start(c, b, box, ps):
    x0, y0, x1, y1 = box
    w, h = x1 - x0, y1 - y0
    word = {'START': 'OPTIONS', 'BACK': 'CREATE'}[b] if ps else b
    c.text(word, (x0 + x1) / 2, y0 + h * 0.16, h * 0.3, width=w * 0.98, edge=0.04)
    pb = (x0 + w * 0.06, y0 + h * 0.4, x1 - w * 0.06, y1)
    pill(c, pb, LIGHT, radius=0.5)
    cx, cy, g = (pb[0] + pb[2]) / 2, (pb[1] + pb[3]) / 2, (pb[3] - pb[1]) * 0.26
    grey = (90, 90, 96, 255)
    if not ps:
        arrow(c, cx, cy, g * 2, 1 if b == 'START' else -1, 0, grey)
    elif b == 'START':   # three lines
        for i in (-1, 0, 1):
            c.d.rounded_rectangle(c.p(cx - g, cy + i * g * 0.7 - g * 0.15, cx + g, cy + i * g * 0.7 + g * 0.15), radius=g * 0.15 * c.k, fill=grey)
    else:                # three rays
        for a, e in ((-1, -0.7), (0, -1), (1, -0.7)):
            c.d.line(c.p(cx + a * g * 0.4, cy + g * 0.8, cx + a * g * 1.05, cy + e * g), fill=grey, width=int(g * 0.3 * c.k))


def build_pad(ps):
    c = Pic()
    for b in 'AXBY':
        face_button(c, b, ICONS[b], ps)
    for b in ('BACK', 'START'):
        back_start(c, b, ICONS[b], ps)
    stick(c, ICONS['LS'], 'L'); stick(c, ICONS['RS'], 'R')
    shoulder(c, ICONS['LB'], 'L1' if ps else 'LB'); shoulder(c, ICONS['RB'], 'R1' if ps else 'RB')
    trigger(c, ICONS['RT'], 'R2' if ps else 'RT', True); trigger(c, ICONS['LT'], 'L2' if ps else 'LT', False)
    for n in ('RIGHT', 'LEFT', 'DOWN', 'UP'):
        dpad(c, ICONS['D' + n], [n], ps)
    stick(c, ICONS['L3'], 'L3' if ps else 'L', True); stick(c, ICONS['R3'], 'R3' if ps else 'R', True)
    dpad(c, ICONS['DLR'], ['LEFT', 'RIGHT'], ps); dpad(c, ICONS['DUD'], ['UP', 'DOWN'], ps)
    im = c.out()
    # The soft dark edge the game's icons have.
    a = im.split()[3].filter(ImageFilter.GaussianBlur(X * 0.6)).point(lambda v: min(255, int(v * 0.7)))
    base = Image.new('RGBA', im.size, (0, 0, 0, 0)); base.putalpha(a); base.alpha_composite(im)
    return base


# ---- Keyboard / mouse: a picture of each key, and where each goes (layout.txt) ----
KEY_TEXT = {'SPACE': 'Space', 'ENTER': 'Enter', 'ESC': 'Esc', 'BACKSPACE': 'Bksp', 'TAB': 'Tab', 'LSHIFT': 'Shift',
            'RSHIFT': 'Shift', 'LCTRL': 'Ctrl', 'RCTRL': 'Ctrl', 'LALT': 'Alt', 'RALT': 'Alt', 'CAPSLOCK': 'Caps',
            'UP': '\u2191', 'DOWN': '\u2193', 'LEFT': '\u2190', 'RIGHT': '\u2192', 'INSERT': 'Ins', 'DELETE': 'Del',
            'HOME': 'Home', 'END': 'End', 'PAGEUP': 'PgUp', 'PAGEDOWN': 'PgDn', 'MINUS': '-', 'EQUALS': '=', 'LBRACKET': '[',
            'RBRACKET': ']', 'SEMICOLON': ';', 'APOSTROPHE': "'", 'COMMA': ',', 'PERIOD': '.', 'SLASH': '/',
            'BACKSLASH': '\\', 'GRAVE': '`'}


def key_names():
    text = open(os.path.join(ROOT, 'runtime', 'src', 'keybinds.h'), encoding='utf-8').read()
    block = text[text.index('kKeys[] = {'):]
    return re.findall(r'\{ "([A-Z0-9]+)",', block[:block.index('};')])


class Small(Pic):
    """One picture w x h (game pixels)."""
    def __init__(self, w, h):
        super().__init__(w, h)


def draw_key(label, h=40):
    """A key cap in the sheet's glossy style."""
    arrow_key = len(label) == 1 and ord(label) > 0x2000
    w = h if len(label) == 1 else max(h, h * (0.45 + 0.25 * len(label)))
    c = Small(w + 2, h + 2)
    box = (1, 1, 1 + w, 1 + h)
    pill(c, box, LIGHT, radius=0.22, gloss=110)
    cx, cy = 1 + w / 2, 1 + h * 0.5
    if arrow_key:
        dx, dy = {'\u2191': (0, -1), '\u2193': (0, 1), '\u2190': (-1, 0), '\u2192': (1, 0)}[label]
        u = h * 0.24
        poly(c, [(cx + u * (a * dx - b * dy), cy + u * (a * dy + b * dx)) for a, b in
                 ((1, 0), (0, 0.95), (0, 0.36), (-1, 0.36), (-1, -0.36), (0, -0.36), (0, -0.95))], (60, 60, 66, 255))
    else:
        c.text(label, cx, cy, h * (0.56 if len(label) == 1 else 0.4), fill=(50, 50, 56, 255), width=w * 0.8)
    return c.out()


def draw_mouse(b, h=40):   # 0 left, 1 right, 2 middle, 3 back, 4 forward, None: moving it
    w = h * 0.7; side = h * 0.3 if b is None else 0
    c = Small(w + 2 + side * 2, h + 2)
    ox, o = 1 + side, 1
    lit = (255, 150, 40, 255)   # the menus' orange
    face = pill(c, (ox, o, ox + w, o + h), DARK, radius=0.48, gloss=80)
    split = o + h * 0.44
    if b in (0, 1):
        half = c.mask()
        ImageDraw.Draw(half).rectangle(c.p(*((ox, o) if b == 0 else (ox + w / 2, o)), *((ox + w / 2, split) if b == 0 else (ox + w, split))), fill=255)
        c.im.paste(lit, (0, 0), ImageChops.multiply(face, half))
    lw = int(h * 0.04 * c.k)
    c.d.line(c.p(ox + w * 0.08, split, ox + w * 0.92, split), fill=INK, width=lw)
    c.d.line(c.p(ox + w / 2, o + h * 0.06, ox + w / 2, split), fill=INK, width=lw)
    q = w * 0.1
    c.d.rounded_rectangle(c.p(ox + w / 2 - q, o + h * 0.13, ox + w / 2 + q, o + h * 0.34), radius=q * c.k,
                          fill=lit if b == 2 else (200, 200, 204, 255))
    if b in (3, 4):
        c.text('4' if b == 3 else '5', ox + w / 2, o + h * 0.68, h * 0.34, lit)
    if b is None:
        arrow(c, side * 0.45, o + h / 2, h * 0.22, -1, 0); arrow(c, 2 + w + side * 1.55, o + h / 2, h * 0.22, 1, 0)
    return c.out()


def save(im, *path):
    os.makedirs(os.path.dirname(os.path.join(OUT, *path)), exist_ok=True)
    im.save(os.path.join(OUT, *path), optimize=True)


def build_keyboard(xbox):
    pics = {'key_' + n: draw_key(KEY_TEXT.get(n, n)) for n in key_names()}
    pics.update({f'mouse_{b}': draw_mouse(b) for b in range(5)}); pics['mouse_move'] = draw_mouse(None)
    # Not bound to anything: the Xbox icon itself.
    for name, pid in (('A', 'A'), ('B', 'B'), ('X', 'X'), ('Y', 'Y'), ('LB', 'LB'), ('RB', 'RB'), ('LT', 'LT'), ('RT', 'RT'),
                      ('BACK', 'BACK'), ('START', 'START'), ('L3', 'LTHUMB'), ('R3', 'RTHUMB'), ('RS', 'LOOK'),
                      ('DUP', 'DPAD_UP'), ('DDOWN', 'DPAD_DOWN'), ('DLEFT', 'DPAD_LEFT'), ('DRIGHT', 'DPAD_RIGHT')):
        pics['pad_' + pid] = xbox.crop([v * X for v in ICONS[name]])
    for d in ('UP', 'DOWN', 'LEFT', 'RIGHT'):
        pics['pad_NAV_' + d] = pics['pad_MOVE_' + d] = draw_key(KEY_TEXT[d])
    for k, im in pics.items():
        save(im, 'keyboard', k + '.png')

    L = ['# icon HASH w h: the sheet, drawn at w x h (four times the game\'s).',
         '# rect BUTTON x y w h: the picture of the key or mouse button bound to it, fitted there.',
         f'icon {SHEET} {256 * X} {256 * X}']
    def rect(n, box):
        x0, y0, x1, y1 = box
        L.append('rect %s %d %d %d %d' % (n, round(x0 * X), round(y0 * X), round((x1 - x0) * X), round((y1 - y0) * X)))
    for b in ('A', 'X', 'B', 'Y', 'LB', 'RB', 'LT', 'RT', 'BACK', 'START'):
        x0, y0, x1, y1 = ICONS[b]
        if b in ('LB', 'RB'):   # room for a wider key above and below
            y0, y1 = y0 - 6, y1 + 6
        rect(b, (x0, y0, x1, y1))
    rect('LOOK', ICONS['RS'])
    x0, y0, x1, y1 = ICONS['LS']   # an inverted T, as the keys are on a keyboard
    k = min(x1 - x0, y1 - y0) / 2.1
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    rect('MOVE_UP', (cx - k / 2, cy - k, cx + k / 2, cy))
    for d, i in (('LEFT', -1), ('DOWN', 0), ('RIGHT', 1)):
        rect('MOVE_' + d, (cx + i * k - k / 2, cy, cx + i * k + k / 2, cy + k))
    for n in ('UP', 'DOWN', 'LEFT', 'RIGHT'):
        rect('DPAD_' + n, ICONS['D' + n])
    rect('LTHUMB', ICONS['L3']); rect('RTHUMB', ICONS['R3'])
    x0, y0, x1, y1 = ICONS['DLR']; m = (x0 + x1) / 2
    rect('DPAD_LEFT', (x0, y0, m, y1)); rect('DPAD_RIGHT', (m, y0, x1, y1))
    x0, y0, x1, y1 = ICONS['DUD']; m = (y0 + y1) / 2
    rect('DPAD_UP', (x0, y0, x1, m)); rect('DPAD_DOWN', (x0, m, x1, y1))
    open(os.path.join(OUT, 'keyboard', 'layout.txt'), 'w', newline='\n').write('\n'.join(L) + '\n')
    return pics


def preview(xbox, ps, path):
    bg = (58, 44, 36, 255)   # the menus' brown
    im = Image.new('RGBA', (xbox.width * 2 + 40, xbox.height + 20), bg)
    im.alpha_composite(xbox, (10, 10)); im.alpha_composite(ps, (xbox.width + 30, 10))
    im.convert('RGB').save(path)


if __name__ == '__main__':
    xbox, ps = build_pad(False), build_pad(True)
    save(xbox, 'xbox', SHEET + '.png')
    save(ps, 'playstation', SHEET + '.png')
    build_keyboard(xbox)
    if len(sys.argv) > 1:
        preview(xbox, ps, sys.argv[1])
