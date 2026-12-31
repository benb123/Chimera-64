#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
rom-library.py - manage the ROM library (roms.toml) that the C64 boot menu chooses from.

Shows the KERNAL, BASIC and cartridge lists as the boot menu lists them (the built-in/NONE entry first, then by name).
Remove takes an entry out of roms.toml only: its image file stays on disk. Build runs tools/romcfg.py (rom_library.uf2
and roms.manifest.json); Upload sends rom_library.uf2 to the board over the debug probe (SWD, OpenOCD) or USB (BOOTSEL).

An EasyFlash cartridge has 256 bytes of RAM at $DF00, where the REU would be. "REU at $DF00" (df00 = "reu" in roms.toml)
gives it the REU instead, as Chimera-C needs; "RAM at $DF00" goes back. Then Build and Upload. It is what the cartridge
starts with: one changed on the board (F1 in its boot menu) keeps that.

Refresh from PC: an entry's source (source = "/path/on/the/PC" in roms.toml; Set source... picks it) read again as
romscan.py would, into its image in images/ (the old one kept as .prev), then built. Entries whose source is newer
than their image are blue. The build is always done, so an image copied into images/ by hand gets in too, and the
result says whether the library changed. (Copying by hand isn't needed: Refresh does it.) Without the window, e.g. after rebuilding a cartridge:

  ./rom-library.py [path/to/roms.toml]                         (default ~/Downloads/C64-romsets/roms.toml)
  ./rom-library.py [path/to/roms.toml] --refresh [ID ...] [--upload probe|usb]
                   (no IDs: every entry whose source is newer than its image; uploads only if the library changed)

Needs only the standard library and Tk (the system python3 has it). Building needs a Python 3.11+ for romcfg.py.
"""

import datetime
import json
import os
import queue
import re
import shutil
import sys
import threading


def modern_tk():
    """Apple's python3 has Tk 8.5, which draws empty windows on current macOS. Run under a Python with Tk 8.6+
    (brew install python-tk@3.13) when there is one."""
    try:
        import tkinter
        if tkinter.TkVersion >= 8.6:
            return
    except ImportError:
        pass
    if os.environ.get('ROMLIB_REEXEC'):
        return
    import subprocess
    for exe in ('python3.14', 'python3.13', 'python3.12', 'python3.11'):
        path = shutil.which(exe)
        if path and subprocess.run([path, '-c', 'import tkinter,sys; sys.exit(tkinter.TkVersion < 8.6)'],
                                   capture_output=True).returncode == 0:
            os.environ['ROMLIB_REEXEC'] = '1'
            os.execv(path, [path, os.path.abspath(__file__)] + sys.argv[1:])
    sys.stderr.write('No Python with Tk 8.6+: the window may stay empty. brew install python-tk@3.13\n')


modern_tk()
import tkinter as tk  # noqa: E402
from tkinter import filedialog, messagebox, ttk  # noqa: E402

ROOT = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import romupload  # noqa: E402

DEFAULT_TOML = os.path.expanduser('~/Downloads/C64-romsets/roms.toml')

LISTS = (  # title, types, the menu's first entry
    ('KERNAL', ('KERNAL',), 'C64 (BUILT IN)'),
    ('BASIC', ('BASIC',), 'C64 (BUILT IN)'),
    ('CARTS', ('CART8K', 'CART16K', 'ULTIMAX', 'CRT'), 'NONE'),
)

ENTRY_RE = re.compile(r'^\s*("[^"]*"|[A-Za-z0-9_-]+)\s*=\s*\{(.*)\}')
FIELD_RE = re.compile(r'([A-Za-z0-9_]+)\s*=\s*("(?:[^"\\]|\\.)*"|-?\d+)')


def toml_str(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'


def menu_name(text):
    """The name as the C64 shows it: upper case, ASCII, at most 31 characters (romcfg.py's fixed_str)."""
    return text.upper().encode('ascii', 'replace')[:31].decode('ascii')


def is_easyflash(path):
    """Is PATH a .crt file of an EasyFlash cartridge (hardware type 32)?"""
    try:
        with open(path, 'rb') as f:
            d = f.read(24)
    except OSError:
        return False
    return d[:16] == b'C64 CARTRIDGE   ' and d[22:24] == b'\x00\x20'


class Library:
    """roms.toml read line by line (one entry per line, as romscan.py writes it), so removing an entry keeps the rest
    of the file as it was."""

    def __init__(self, path):
        self.path = path
        self.dir = os.path.dirname(os.path.abspath(path))
        self.manifest_path = os.path.join(self.dir, 'roms.manifest.json')
        self.lines = open(path).read().splitlines(True)
        self.entries = []       # dicts: id, type, file, name, slot, line (index in self.lines)
        section = None
        for i, line in enumerate(self.lines):
            s = line.strip()
            if s.startswith('['):
                section = s.strip('[]').strip()
                continue
            m = ENTRY_RE.match(line)
            if section != 'library' or not m:
                continue
            fields = {}
            for k, v in FIELD_RE.findall(m.group(2)):
                fields[k] = int(v) if not v.startswith('"') else v[1:-1].replace('\\"', '"').replace('\\\\', '\\')
            eid = m.group(1).strip('"')
            self.entries.append({'id': eid, 'type': str(fields.get('type', '?')).upper(),
                                 'file': fields.get('file', ''), 'name': menu_name(str(fields.get('name', eid))),
                                 'slot': fields.get('slot'), 'line': i, 'source': fields.get('source'),
                                 'df00': str(fields.get('df00', 'ram')).lower()})
        try:
            slots = json.load(open(self.manifest_path)).get('slots', {})
        except (OSError, ValueError):
            slots = {}
        for e in self.entries:
            if e['slot'] is None:
                e['slot'] = slots.get(e['id'])
            e['missing'] = not os.path.exists(self.image_path(e))
            e['newer'] = self.source_newer(e)
            e['easyflash'] = e['type'] == 'CRT' and is_easyflash(self.image_path(e))

    def menu(self, types):
        """The entries of these types in the boot menu's order: by name (byte order), equal names by slot."""
        es = [e for e in self.entries if e['type'] in types]
        es.sort(key=lambda e: (e['slot'] if e['slot'] is not None else 999))
        es.sort(key=lambda e: e['name'].encode('ascii', 'replace'))
        return es

    def image_path(self, e):
        return os.path.join(self.dir, e['file'])

    def source_newer(self, e):
        """Is E's source on the PC newer than its image (rebuilt since the last refresh)?"""
        src, img = e.get('source'), self.image_path(e)
        if not src or not os.path.exists(src):
            return False
        return not os.path.exists(img) or os.path.getmtime(src) > os.path.getmtime(img)

    def backup(self):
        stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
        backup = '%s.%s.bak' % (self.path, stamp)
        shutil.copy2(self.path, backup)
        return backup

    def set_source(self, eid, src):
        """roms.toml's entry EID with source = SRC."""
        e = self.set_field(eid, 'source', src)
        e['source'] = src
        e['newer'] = self.source_newer(e)

    def set_field(self, eid, field, value):
        """roms.toml's entry EID with FIELD = VALUE, a string (added, or the old one replaced); backed up first."""
        e = next(e for e in self.entries if e['id'] == eid)
        line = self.lines[e['line']]
        m = ENTRY_RE.match(line)
        body = m.group(2)
        val = toml_str(value)
        old = next((m for m in FIELD_RE.finditer(body) if m.group(1) == field), None)
        if old:
            body = body[:old.start()] + field + ' = ' + val + body[old.end():]
        else:
            body = body.rstrip().rstrip(',') + ', ' + field + ' = ' + val + ' '
        self.backup()
        self.lines[e['line']] = line[:m.start(2)] + body + line[m.end(2):]
        with open(self.path, 'w') as f:
            f.writelines(self.lines)
        return e

    def refresh(self, e):
        """E's image again from its source (romscan.py's reading of it). Returns what happened; raises
        romupload.UploadError (no source, a different type now, not readable)."""
        src = e.get('source')
        if not src:
            raise romupload.UploadError('%s: no source on the PC (Set source... first)' % e['name'])
        if not os.path.exists(src):
            raise romupload.UploadError('%s: its source %s is not there' % (e['name'], src))
        kind, data = romupload.convert(src)
        if kind != e['type']:
            raise romupload.UploadError('%s: %s reads as a %s, the entry is a %s' % (e['name'], src, kind, e['type']))
        img = self.image_path(e)
        old = open(img, 'rb').read() if os.path.exists(img) else None
        if old == data:
            os.utime(img)       # (not newer any more)
            e['newer'] = False
            return 'unchanged'
        if old is not None:
            shutil.copy2(img, img + '.prev')
        os.makedirs(os.path.dirname(img), exist_ok=True)
        with open(img, 'wb') as f:
            f.write(data)
        e['newer'] = False
        return 'updated (%d bytes%s)' % (len(data), ', the old image kept as .prev' if old is not None else '')

    def uf2_bytes(self):
        """rom_library.uf2 as it is now (None: not built yet): a build with nothing new gives the same bytes."""
        try:
            with open(os.path.join(self.dir, 'rom_library.uf2'), 'rb') as f:
                return f.read()
        except OSError:
            return None

    def save_without(self, ids):
        """Rewrite roms.toml without the entries IDS (backed up first); returns the backup's path."""
        backup = self.backup()
        drop = {e['line'] for e in self.entries if e['id'] in ids}
        with open(self.path, 'w') as f:
            f.writelines(l for i, l in enumerate(self.lines) if i not in drop)
        return backup


# The lists' entries by tag (App.set_colours()).
LIGHT_COLOURS = {'builtin': '#6b6b6b', 'removed': '#b00020', 'missing': '#a34700', 'newer': '#0050c8'}
DARK_COLOURS = {'builtin': '#a6a6a6', 'removed': '#ff8a80', 'missing': '#ffb74d', 'newer': '#82c4ff'}


class App:
    def __init__(self, root, path):
        self.root = root
        self.lib = None
        self.removed = set()        # ids taken out, not saved yet
        self.busy = False
        self.events = queue.Queue()
        root.title('Chimera-64 ROM library')
        root.geometry('1260x640')

        top = ttk.Frame(root, padding=(8, 8, 8, 0))
        top.pack(fill='x')
        ttk.Label(top, text='Library:').pack(side='left')
        self.path_var = tk.StringVar(value=path)
        ttk.Entry(top, textvariable=self.path_var).pack(side='left', fill='x', expand=True, padx=4)
        ttk.Button(top, text='Open...', command=self.choose).pack(side='left')
        ttk.Button(top, text='Reload', command=self.reload).pack(side='left', padx=(4, 0))

        lists = ttk.Frame(root, padding=8)
        lists.pack(fill='both', expand=True)
        self.trees = {}
        self.counts = {}
        for col, (title, types, first) in enumerate(LISTS):
            frame = ttk.Frame(lists)
            frame.grid(row=0, column=col, sticky='nsew', padx=4)
            lists.columnconfigure(col, weight=3 if title == 'CARTS' else 2)
            self.counts[title] = ttk.Label(frame, text=title, font=('TkDefaultFont', 13, 'bold'))
            self.counts[title].pack(anchor='w')
            cols = ('slot', 'type', 'df00') if title == 'CARTS' else ('slot',)
            tree = ttk.Treeview(frame, columns=cols, selectmode='extended')
            tree.heading('#0', text='Name in the boot menu', anchor='w')
            tree.column('#0', width=260, minwidth=150)
            tree.heading('slot', text='Slot')
            tree.column('slot', width=60, anchor='center', stretch=False)
            if title == 'CARTS':
                tree.heading('type', text='Type')
                tree.column('type', width=75, anchor='center', stretch=False)
                tree.heading('df00', text='$DF00')
                tree.column('df00', width=60, anchor='center', stretch=False)
            sb = ttk.Scrollbar(frame, orient='vertical', command=tree.yview)
            tree.configure(yscrollcommand=sb.set)
            sb.pack(side='right', fill='y')
            tree.pack(fill='both', expand=True)
            tree.bind('<<TreeviewSelect>>', self.show_selection)
            tree.bind('<Delete>', lambda _e: self.remove())
            tree.bind('<BackSpace>', lambda _e: self.remove())
            self.trees[title] = (tree, types, first)
        lists.rowconfigure(0, weight=1)

        self.info = ttk.Label(root, text='', padding=(12, 0))
        self.info.pack(fill='x')

        bar = ttk.Frame(root, padding=8)
        bar.pack(fill='x')
        self.btn_remove = ttk.Button(bar, text='Remove from list', command=self.remove)
        self.btn_remove.pack(side='left')
        self.btn_restore = ttk.Button(bar, text='Put back', command=self.restore)
        self.btn_restore.pack(side='left', padx=4)
        self.btn_refresh = ttk.Button(bar, text='Refresh from PC', command=self.refresh)
        self.btn_refresh.pack(side='left', padx=(16, 4))
        self.btn_source = ttk.Button(bar, text='Set source...', command=self.set_source)
        self.btn_source.pack(side='left')
        self.btn_df00 = ttk.Button(bar, text='REU at $DF00', command=self.change_df00)
        self.btn_df00.pack(side='left', padx=(4, 0))
        self.btn_save = ttk.Button(bar, text='Save + Build', command=self.save_build)
        self.btn_save.pack(side='left', padx=(16, 4))
        ttk.Separator(bar, orient='vertical').pack(side='left', fill='y', padx=12)
        up = ttk.Frame(bar)                     # the label with its button under it, the methods beside them
        up.pack(side='left')
        ttk.Label(up, text='Upload rom_library.uf2:').grid(row=0, column=0, sticky='w')
        self.btn_upload = ttk.Button(up, text='Upload', command=self.upload)
        self.btn_upload.grid(row=1, column=0, sticky='w', pady=(2, 0))
        self.method = tk.StringVar(value='probe')
        ttk.Radiobutton(up, text='Debug probe (SWD)', variable=self.method, value='probe').grid(
            row=0, column=1, sticky='w', padx=(8, 0))
        ttk.Radiobutton(up, text='USB (UF2 / BOOTSEL)', variable=self.method, value='usb').grid(
            row=1, column=1, sticky='w', padx=(8, 0))
        self.status = ttk.Label(bar, text='')
        self.status.pack(side='right')

        logf = ttk.Frame(root, padding=(8, 0, 8, 8))
        logf.pack(fill='both')
        self.log_text = tk.Text(logf, height=9, wrap='word', font=('Menlo', 11), state='disabled')
        self.set_colours()
        for event in ('<<LightAqua>>', '<<DarkAqua>>'):
            root.bind(event, self.set_colours)
        lsb = ttk.Scrollbar(logf, orient='vertical', command=self.log_text.yview)
        self.log_text.configure(yscrollcommand=lsb.set)
        lsb.pack(side='right', fill='y')
        self.log_text.pack(fill='both', expand=True)

        root.protocol('WM_DELETE_WINDOW', self.quit)
        self.reload()
        self.root.after(100, self.poll)
        self.check_probe()

    # ---- display

    def is_dark(self):
        """macOS's dark mode, by the lists' background (elsewhere ttk's default: light)."""
        try:
            return sum(self.root.winfo_rgb('systemTextBackgroundColor')) < 3 * 0x8000
        except tk.TclError:
            return False

    def set_colours(self, _event=None):
        """Colours that read on the light or the dark window; again when macOS changes between them."""
        dark = self.is_dark()
        for tree, _t, _f in self.trees.values():
            for tag, colour in (DARK_COLOURS if dark else LIGHT_COLOURS).items():
                tree.tag_configure(tag, foreground=colour)
        for label in (self.info, self.status):
            label.configure(foreground='#b8b8b8' if dark else '#4d4d4d')

    def log(self, text):
        self.log_text.configure(state='normal')
        self.log_text.insert('end', text.rstrip('\n') + '\n')
        self.log_text.see('end')
        self.log_text.configure(state='disabled')

    def choose(self):
        p = filedialog.askopenfilename(title='roms.toml', filetypes=[('TOML', '*.toml'), ('All files', '*')],
                                       initialdir=os.path.dirname(self.path_var.get()))
        if p:
            self.path_var.set(p)
            self.reload()

    def reload(self):
        if self.removed and not messagebox.askyesno('Reload', 'Forget the removals not saved yet?'):
            return
        self.removed.clear()
        try:
            self.lib = Library(self.path_var.get())
        except OSError as e:
            self.lib = None
            messagebox.showerror('ROM library', str(e))
        self.fill()
        if self.lib:
            self.log('Read %s: %d entries' % (self.lib.path, len(self.lib.entries)))

    def fill(self):
        for title, (tree, types, first) in self.trees.items():
            tree.delete(*tree.get_children())
            tree.insert('', 'end', iid='builtin:' + title, text=first, values=('', '', ''), tags=('builtin',))
            n = 0
            for e in (self.lib.menu(types) if self.lib else []):
                tags = ('removed',) if e['id'] in self.removed else ('missing',) if e['missing'] else \
                    ('newer',) if e['newer'] else ()
                slot = '' if e['slot'] is None else str(e['slot'])
                text = e['name'] + ('   (removed)' if e['id'] in self.removed else
                                    '   (newer on the PC)' if e['newer'] else '')
                tree.insert('', 'end', iid=e['id'], text=text, values=(slot, e['type'], self.df00_text(e)), tags=tags)
                n += e['id'] not in self.removed
            self.counts[title].configure(text='%s  (%d)' % (title, n + 1))
        self.update_buttons()

    @staticmethod
    def df00_text(e):
        """The $DF00 column: only an EasyFlash cartridge has a choice."""
        return '' if not e['easyflash'] else 'REU' if e['df00'] == 'reu' else 'RAM'

    def entry(self, eid):
        return next((e for e in self.lib.entries if e['id'] == eid), None) if self.lib else None

    def selected(self):
        ids = []
        for tree, _t, _f in self.trees.values():
            ids += [i for i in tree.selection() if not i.startswith('builtin:')]
        return ids

    def show_selection(self, event):
        # one selection at a time across the three lists
        for tree, _t, _f in self.trees.values():
            if tree is not event.widget and tree.selection():
                tree.selection_remove(*tree.selection())
        ids = self.selected()
        if len(ids) == 1:
            e = self.entry(ids[0])
            self.info.configure(text='%s   id %s   %s%s   source: %s' % (
                e['type'], e['id'], e['file'], '   (FILE MISSING)' if e['missing'] else '',
                e['source'] or '(none: Set source...)'))
        elif ids:
            self.info.configure(text='%d selected' % len(ids))
        else:
            self.info.configure(text='')
        self.update_buttons()

    def update_buttons(self):
        ids = self.selected()
        idle = not self.busy
        self.btn_remove.configure(state='normal' if idle and any(i not in self.removed for i in ids) else 'disabled')
        self.btn_restore.configure(state='normal' if idle and any(i in self.removed for i in ids) else 'disabled')
        self.btn_save.configure(state='normal' if idle and self.lib else 'disabled',
                                text='Save + Build (%d removed)' % len(self.removed) if self.removed else 'Build')
        newer = [e for e in self.lib.entries if e['newer']] if self.lib else []
        if ids:
            ok = idle and not self.removed and any(self.entry(i)['source'] for i in ids)
            self.btn_refresh.configure(state='normal' if ok else 'disabled', text='Refresh from PC')
        else:
            self.btn_refresh.configure(state='normal' if idle and self.lib and not self.removed else 'disabled',
                                       text='Refresh from PC' + (' (%d newer)' % len(newer) if newer else ''))
        self.btn_source.configure(state='normal' if idle and not self.removed and len(ids) == 1 else 'disabled')
        one = self.entry(ids[0]) if len(ids) == 1 else None
        self.btn_df00.configure(state='normal' if idle and not self.removed and one and one['easyflash'] else 'disabled',
                                text='RAM at $DF00' if one and one['easyflash'] and one['df00'] == 'reu' else
                                'REU at $DF00')
        uf2 = self.lib and os.path.exists(os.path.join(self.lib.dir, 'rom_library.uf2'))
        self.btn_upload.configure(state='normal' if idle and uf2 and not self.removed else 'disabled')

    # ---- edits

    def remove(self):
        if self.busy:
            return
        self.removed.update(self.selected())
        self.fill()

    def restore(self):
        self.removed.difference_update(self.selected())
        self.fill()

    def refresh(self):
        """The selected entries (or, none selected, every one whose source is newer) from their sources, then built
        and offered for upload. Built even with no image updated: one may have been copied into images/ by hand."""
        ids = self.selected()
        targets = [self.entry(i) for i in ids if self.entry(i)['source']] if ids else \
            [e for e in self.lib.entries if e['newer']]
        if ids and not targets:
            return
        failed = 0
        for e in targets:
            try:
                what = self.lib.refresh(e)
            except romupload.UploadError as ex:
                self.log('Refresh: %s' % ex)
                failed += 1
                continue
            if what == 'unchanged':
                what = 'already up to date (the image is the same as its source)'
            self.log('Refresh %s from %s: %s' % (e['name'], e['source'], what))
        if not targets:
            self.log('Refresh: no source is newer than its image')
        self.fill()
        if failed and failed == len(targets):
            return
        toml, before = self.lib.path, self.lib.uf2_bytes()
        self.run('Building', lambda: self.do_build(toml), then=lambda: self.offer_upload(before))

    def set_source(self):
        ids = self.selected()
        if len(ids) != 1:
            return
        e = self.entry(ids[0])
        start = os.path.dirname(e['source']) if e['source'] else self.lib.dir
        p = filedialog.askopenfilename(title='Source of %s on the PC' % e['name'], initialdir=start,
                                       filetypes=[('ROM images', '*.bin *.crt *.rom *.prg'), ('All files', '*')])
        if not p:
            return
        self.lib.set_source(e['id'], os.path.abspath(p))
        self.log('%s: source %s (roms.toml backed up)%s' % (e['name'], p,
                                                            '; newer than its image' if e['newer'] else ''))
        self.lib = Library(self.lib.path)
        self.fill()

    def change_df00(self):
        """The selected EasyFlash cartridge's $DF00: its RAM or the REU."""
        ids = self.selected()
        e = self.entry(ids[0]) if len(ids) == 1 else None
        if self.busy or self.removed or not e or not e['easyflash']:
            return
        new = 'ram' if e['df00'] == 'reu' else 'reu'
        self.lib.set_field(e['id'], 'df00', new)
        self.log('%s: %s at $DF00 (roms.toml backed up). Build and Upload to put it on the board; if you have changed it '
                 "there (F1 in the boot menu), the board's choice stays."
                 % (e['name'], 'the REU' if new == 'reu' else 'its 256 bytes of RAM'))
        self.lib = Library(self.lib.path)
        self.fill()
        tree = self.trees['CARTS'][0]
        tree.selection_set(e['id'])
        tree.see(e['id'])

    def offer_upload(self, before):
        """After Refresh's build. BEFORE: rom_library.uf2's bytes before it."""
        how = 'the debug probe (SWD)' if self.method.get() == 'probe' else 'USB (BOOTSEL)'
        if self.lib.uf2_bytes() == before:
            self.log('The library is the same as the last build')
            if messagebox.askyesno('Upload', 'Nothing has changed since the last build.\n\nIf that build is already on '
                                             'the board, there is nothing to upload. Upload it over %s anyway?\n\n'
                                             'The board resets (the C64 restarts).' % how, default='no'):
                self.upload(confirm=False)
            return
        self.log('The library has changed since the last build')
        if messagebox.askyesno('Upload', 'Built. Upload the library now over %s?\n\nThe board resets (the C64 '
                                         'restarts).' % how):
            self.upload(confirm=False)

    def save_build(self):
        if self.removed:
            names = sorted(self.entry(i)['name'] for i in self.removed)
            if not messagebox.askyesno('Save', 'Take these out of roms.toml (their image files stay)?\n\n' +
                                       '\n'.join(names)):
                return
            backup = self.lib.save_without(self.removed)
            self.log('Removed %d entries from roms.toml (backup %s)' % (len(self.removed), os.path.basename(backup)))
            self.removed.clear()
            self.lib = Library(self.lib.path)
            self.fill()
        toml = self.lib.path
        self.run('Building', lambda: self.do_build(toml))

    def do_build(self, toml):
        ok, out = romupload.build(toml)
        self.events.put(('log', out))
        if not ok:
            raise romupload.UploadError('romcfg.py failed')
        self.events.put(('reload', None))

    # ---- upload

    def upload(self, confirm=True):
        uf2 = os.path.join(self.lib.dir, 'rom_library.uf2')
        if confirm and os.path.getmtime(uf2) < os.path.getmtime(self.lib.path):
            if not messagebox.askyesno('Upload', 'roms.toml is newer than rom_library.uf2: upload the old build?'):
                return
        how = self.method.get()
        if how == 'probe':
            if confirm and not messagebox.askokcancel('Upload', 'Program the library over the debug probe?\n\n'
                                                      'It takes a few minutes and resets the board (the C64 '
                                                      'restarts).'):
                return
            self.run('Uploading over SWD', lambda: self.do_swd(uf2))
        else:
            if confirm and not messagebox.askokcancel('Upload', 'Copy the library to the board over USB?\n\n'
                                                      'The board goes to BOOTSEL and restarts (the C64 restarts).'):
                return
            self.run('Uploading over USB', lambda: romupload.upload_usb(uf2, self.thread_log))

    def do_swd(self, uf2):
        if not romupload.probe_running():
            raise romupload.UploadError('OpenOCD is not answering on port 4444: is the probe connected and OpenOCD '
                                        'running?')
        romupload.upload_swd(uf2, self.thread_log)

    def check_probe(self):
        def work():
            self.events.put(('probe', romupload.probe_running()))
        if not self.busy:
            threading.Thread(target=work, daemon=True).start()
        self.root.after(5000, self.check_probe)

    # ---- background work

    def thread_log(self, text):
        self.events.put(('log', text))

    def run(self, what, fn, then=None):
        self.busy = True
        self.update_buttons()
        self.status.configure(text=what + '...')

        def work():
            try:
                fn()
                self.events.put(('done', what + ': done'))
                if then:
                    self.events.put(('then', then))
            except Exception as e:  # noqa: BLE001  (shown to the user)
                self.events.put(('log', str(e)))
                self.events.put(('done', what + ': FAILED'))
        threading.Thread(target=work, daemon=True).start()

    def poll(self):
        try:
            while True:
                kind, val = self.events.get_nowait()
                if kind == 'log':
                    self.log(val)
                elif kind == 'reload':
                    self.lib = Library(self.lib.path)
                    self.fill()
                elif kind == 'probe' and not self.busy:
                    self.status.configure(text='Probe: OpenOCD running' if val else 'Probe: OpenOCD not running')
                elif kind == 'then':
                    val()
                elif kind == 'done':
                    self.busy = False
                    self.status.configure(text=val)
                    self.log(val)
                    self.update_buttons()
        except queue.Empty:
            pass
        self.root.after(100, self.poll)

    def quit(self):
        if self.busy and not messagebox.askyesno('Quit', 'An upload or build is still running. Quit anyway?'):
            return
        if self.removed and not messagebox.askyesno('Quit', 'Quit without saving the removals?'):
            return
        self.root.destroy()


def refresh_cli(path, ids, upload):
    """--refresh: no window."""
    lib = Library(path)
    if ids:
        unknown = [i for i in ids if not any(e['id'] == i for e in lib.entries)]
        if unknown:
            sys.exit('Not in %s: %s' % (path, ', '.join(unknown)))
        targets = [e for e in lib.entries if e['id'] in ids]
    else:
        targets = [e for e in lib.entries if e['newer']]
        if not targets:
            print('No source is newer than its image.')
    failed = 0
    for e in targets:
        try:
            what = lib.refresh(e)
        except romupload.UploadError as ex:
            print('FAIL %s' % ex)
            failed += 1
            continue
        print('%s (%s) from %s: %s' % (e['name'], e['id'], e['source'],
                                       'already up to date' if what == 'unchanged' else what))
    if not targets or failed < len(targets):    # (built always: an image may have been copied in by hand)
        before = lib.uf2_bytes()
        ok, out = romupload.build(path)
        print(out.rstrip())
        if not ok:
            sys.exit('romcfg.py failed')
        uf2 = os.path.join(lib.dir, 'rom_library.uf2')
        if lib.uf2_bytes() == before:
            print('The library is the same as the last build%s' % (
                ': not uploaded (the window\'s Upload button sends it anyway)' if upload else ''))
            sys.exit(1 if failed else 0)
        try:
            if upload == 'probe':
                if not romupload.probe_running():
                    sys.exit('OpenOCD is not answering on port 4444 (probe): not uploaded')
                romupload.upload_swd(uf2)
            elif upload == 'usb':
                romupload.upload_usb(uf2)
            else:
                print('Built, not uploaded (--upload probe|usb): %s' % uf2)
        except romupload.UploadError as ex:
            sys.exit('Upload failed: %s' % ex)
    sys.exit(1 if failed else 0)


def main():
    import argparse
    ap = argparse.ArgumentParser(description='The ROM library: the window, or --refresh from the PC.')
    ap.add_argument('toml', nargs='?', default=DEFAULT_TOML, help='roms.toml (default %(default)s)')
    ap.add_argument('--refresh', nargs='*', metavar='ID',
                    help="entries' images again from their sources, then build (no IDs: those whose source is newer)")
    ap.add_argument('--upload', choices=('probe', 'usb'), help='with --refresh: upload after building')
    a = ap.parse_args()
    if a.refresh is not None:
        refresh_cli(a.toml, a.refresh, a.upload)
        return
    path = a.toml
    root = tk.Tk()
    App(root, path)
    root.mainloop()


if __name__ == '__main__':
    main()
