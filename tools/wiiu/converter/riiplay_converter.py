#!/usr/bin/env python3
"""Riiplay Converter: a small desktop app (macOS, Linux) that turns wiiu-recorder recordings into MP4s.

Pick a recording folder, a .rwu file, or the whole wiiu-recorder folder from the SD card (or drop one on the app's
icon), tick the recordings, choose the options and press Convert. It runs tools/wiiu/rwu2mp4.py, with rwu2raw and a
small ffmpeg bundled inside the app (see build.sh). From a checkout it also runs as a script:

    python3 tools/wiiu/converter/riiplay_converter.py [FOLDER]    # needs Tk, a C compiler and ffmpeg on PATH
"""
import os
import queue
import subprocess
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import rwu2mp4  # noqa: E402

APP = "Riiplay Converter"
VERSION = "1.0.0"


def find_recordings(path):
    """Recordings at `path`: itself (a recording folder or a .rwu file) or the ones inside it, newest first."""
    path = Path(path)
    if path.is_file():
        return [path] if path.suffix.lower() == ".rwu" else []
    if any(path.glob("part-*.rwu")):
        return [path]
    found = [p for p in path.iterdir() if (p.is_dir() and any(p.glob("part-*.rwu"))) or p.suffix.lower() == ".rwu"]
    if not found and (path / "wiiu-recorder").is_dir():   # the SD card's root
        return find_recordings(path / "wiiu-recorder")
    return sorted(found, key=lambda p: p.stat().st_mtime, reverse=True)


def describe(rec):
    """(game, title, length, screens) for the list; the title falls back to the folder or file name."""
    info = rwu2mp4.read_info(rec) if rec.is_dir() else {}
    game = info.get("game") or ""
    try:
        ms = int(info.get("length_ms", 0))
    except ValueError:
        ms = 0
    length = f"{ms // 60000}:{ms // 1000 % 60:02d}" if ms else ""
    try:
        streams = ", ".join("GamePad" if s == 1 else "TV" for s, _ in rwu2mp4.streams(rec))
    except Exception:  # noqa: BLE001 - an unreadable recording still gets listed, and fails visibly on convert
        streams = "?"
    title = info.get("title") or ("Replay" if info.get("kind") == "replay" or rec.name.endswith("-replay") else "")
    if info.get("kind") == "clip":
        title = title or "Clip"
    return game, title or rec.name, length, streams



def open_in_file_manager(path):
    if sys.platform == "win32":
        os.startfile(str(path))  # noqa: S606 - opens Explorer
    else:
        subprocess.Popen(["open" if sys.platform == "darwin" else "xdg-open", str(path)])


class App:
    def __init__(self, root):
        self.root = root
        self.events = queue.Queue()
        self.busy = False
        self.recordings = {}
        self.out_dir = None
        self.last_output = None
        root.title(APP)
        root.minsize(640, 460)

        main = ttk.Frame(root, padding=12)
        main.pack(fill="both", expand=True)

        top = ttk.Frame(main)
        top.pack(fill="x")
        ttk.Button(top, text="Open Folder…", command=self.pick_folder).pack(side="left")
        ttk.Button(top, text="Open .rwu File…", command=self.pick_file).pack(side="left", padx=(6, 0))
        self.source = ttk.Label(top, text="Choose a recording, or the wiiu-recorder folder on the SD card.",
                                foreground="gray")
        self.source.pack(side="left", padx=10)

        cols = ("game", "title", "length", "streams")
        frame = ttk.Frame(main)
        frame.pack(fill="both", expand=True, pady=10)
        self.tree = ttk.Treeview(frame, columns=cols, show="headings", selectmode="extended", height=8)
        for col, label, width in zip(cols, ("Game", "Title", "Length", "Screens"), (240, 180, 70, 110)):
            self.tree.heading(col, text=label)
            self.tree.column(col, width=width, stretch=col in ("game", "title"))
        scroll = ttk.Scrollbar(frame, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=scroll.set)
        self.tree.pack(side="left", fill="both", expand=True)
        scroll.pack(side="right", fill="y")

        opts = ttk.LabelFrame(main, text="Options", padding=8)
        opts.pack(fill="x")
        self.tv = tk.BooleanVar(value=True)
        self.gamepad = tk.BooleanVar(value=True)
        self.buttons = tk.BooleanVar(value=False)
        self.clips = tk.BooleanVar(value=False)
        self.clip_s = tk.IntVar(value=30)
        ttk.Checkbutton(opts, text="TV", variable=self.tv).grid(row=0, column=0, sticky="w")
        ttk.Checkbutton(opts, text="GamePad", variable=self.gamepad).grid(row=0, column=1, sticky="w", padx=12)
        ttk.Checkbutton(opts, text="Show GamePad buttons on the TV video", variable=self.buttons).grid(
            row=0, column=2, columnspan=3, sticky="w")
        ttk.Checkbutton(opts, text="Also cut a clip at each marker: the", variable=self.clips).grid(
            row=1, column=0, columnspan=3, sticky="w", pady=(6, 0))
        ttk.Spinbox(opts, from_=5, to=600, increment=5, width=5, textvariable=self.clip_s).grid(
            row=1, column=3, sticky="w", pady=(6, 0))
        ttk.Label(opts, text="seconds before it, plus 2 after").grid(row=1, column=4, sticky="w", pady=(6, 0))
        self.out_label = ttk.Label(opts, text="Save next to each recording", foreground="gray")
        self.out_label.grid(row=2, column=0, columnspan=4, sticky="w", pady=(6, 0))
        ttk.Button(opts, text="Save To…", command=self.pick_out).grid(row=2, column=4, sticky="e", pady=(6, 0))

        bottom = ttk.Frame(main)
        bottom.pack(fill="x", pady=(10, 0))
        self.convert_btn = ttk.Button(bottom, text="Convert", command=self.convert)
        self.convert_btn.pack(side="right")
        self.show_btn = ttk.Button(bottom, text="Show MP4s", command=self.show_output, state="disabled")
        self.show_btn.pack(side="right", padx=6)
        self.progress = ttk.Progressbar(bottom, maximum=1.0)
        self.progress.pack(side="left", fill="x", expand=True)
        self.status = ttk.Label(main, text="", foreground="gray")
        self.status.pack(fill="x", pady=(4, 0))

        self.log = tk.Text(main, height=6, wrap="word", state="disabled", font=("TkFixedFont", 10))
        self.log.pack(fill="both", pady=(6, 0))

        # Folders or files dropped on the app's icon (macOS) or passed on the command line.
        root.createcommand("::tk::mac::OpenDocument", lambda *paths: self.load(paths[-1]))
        root.after(100, self.pump)

    # -- choosing ---------------------------------------------------------------------------------------------
    def pick_folder(self):
        path = filedialog.askdirectory(title="A recording, or the wiiu-recorder folder on the SD card")
        if path:
            self.load(path)

    def pick_file(self):
        path = filedialog.askopenfilename(title="A .rwu recording", filetypes=[("Wii U recording", "*.rwu")])
        if path:
            self.load(path)

    def pick_out(self):
        path = filedialog.askdirectory(title="Save the MP4s in")
        if path:
            self.out_dir = Path(path)
            self.out_label.configure(text=f"Save in {path}")

    def load(self, path):
        if self.busy:
            return
        path = Path(path)
        try:
            recs = find_recordings(path)
        except OSError as e:
            messagebox.showerror(APP, str(e))
            return
        self.tree.delete(*self.tree.get_children())
        self.recordings = {}
        for rec in recs:
            iid = self.tree.insert("", "end", values=describe(rec))
            self.recordings[iid] = rec
        self.source.configure(text=f"{path}  ({len(recs)} recording{'s' if len(recs) != 1 else ''})")
        if not recs:
            self.status.configure(text="No recordings there: look for folders with part-0001.rwu, ... inside.")
        else:
            self.status.configure(text="")
            self.tree.selection_set(self.tree.get_children()[0] if len(recs) > 1 else self.tree.get_children())

    # -- converting -------------------------------------------------------------------------------------------
    def convert(self):
        recs = [self.recordings[i] for i in self.tree.selection()]
        which = tuple(w for w, v in (("tv", self.tv), ("gamepad", self.gamepad)) if v.get())
        if not recs:
            messagebox.showinfo(APP, "Choose one or more recordings in the list first.")
            return
        if not which:
            messagebox.showinfo(APP, "Tick TV, GamePad or both.")
            return
        try:
            cut_s = float(self.clip_s.get()) if self.clips.get() else 0.0
        except tk.TclError:
            cut_s = 30.0
        self.busy = True
        self.convert_btn.configure(state="disabled")
        self.show_btn.configure(state="disabled")
        self.clear_log()
        args = dict(buttons=self.buttons.get(), cut_s=cut_s, which=which, out_dir=self.out_dir)
        threading.Thread(target=self.work, args=(recs, args), daemon=True).start()

    def work(self, recs, args):
        failed = 0
        for n, rec in enumerate(recs):
            def progress(suffix, frac, n=n):
                screen = {"-gamepad": "GamePad", "-tv": "TV"}.get(suffix, "")
                self.events.put(("progress", (n + frac) / len(recs), f"{n + 1} of {len(recs)}: {rec.name} {screen}"))
            self.events.put(("progress", n / len(recs), f"{n + 1} of {len(recs)}: {rec.name}"))
            try:
                rc = rwu2mp4.run(rec, log=lambda t: self.events.put(("log", t)), progress=progress, **args)
            except Exception as e:  # noqa: BLE001 - report and carry on with the next recording
                rc = 1
                self.events.put(("log", f"{rec.name}: {e}"))
            failed += bool(rc)
            self.events.put(("output", args["out_dir"] or rec.parent))
        self.events.put(("done", failed, len(recs)))

    def pump(self):
        try:
            while True:
                ev = self.events.get_nowait()
                if ev[0] == "progress":
                    self.progress.configure(value=ev[1])
                    self.status.configure(text=ev[2])
                elif ev[0] == "log":
                    self.append_log(ev[1])
                elif ev[0] == "output":
                    self.last_output = ev[1]
                elif ev[0] == "done":
                    failed, total = ev[1], ev[2]
                    self.busy = False
                    self.convert_btn.configure(state="normal")
                    self.show_btn.configure(state="normal" if self.last_output else "disabled")
                    self.progress.configure(value=1.0)
                    self.status.configure(text=f"Done: {total - failed} of {total} converted."
                                          + (" See the log for what failed." if failed else ""))
        except queue.Empty:
            pass
        self.root.after(100, self.pump)

    def show_output(self):
        if self.last_output:
            open_in_file_manager(self.last_output)

    def clear_log(self):
        self.log.configure(state="normal")
        self.log.delete("1.0", "end")
        self.log.configure(state="disabled")

    def append_log(self, text):
        self.log.configure(state="normal")
        self.log.insert("end", text + "\n")
        self.log.see("end")
        self.log.configure(state="disabled")


def main():
    if "--version" in sys.argv:
        print(f"{APP} {VERSION}")
        return 0
    if "--self-test" in sys.argv:   # used by build.sh / CI: the bundled tools run
        rwu2mp4.ensure_tool()
        subprocess.run([rwu2mp4.FFMPEG, "-hide_banner", "-version"], check=True, stdout=subprocess.DEVNULL,
                       **rwu2mp4.NO_WINDOW)
        subprocess.run([str(rwu2mp4.TOOL)], stderr=subprocess.DEVNULL, **rwu2mp4.NO_WINDOW)
        print(f"{APP} {VERSION}: ffmpeg and rwu2raw OK")
        return 0
    if "--convert" in sys.argv:     # headless: --convert FOLDER [--buttons] [--markers=S] (used by the tests)
        i = sys.argv.index("--convert")
        cut = next((a for a in sys.argv if a.startswith("--markers")), None)
        cut_s = float(cut.split("=", 1)[1]) if cut and "=" in cut else (30.0 if cut else 0.0)
        return max([rwu2mp4.run(r, buttons="--buttons" in sys.argv, cut_s=cut_s)
                    for r in find_recordings(sys.argv[i + 1])] or [1])
    root = tk.Tk()
    app = App(root)
    paths = [a for a in sys.argv[1:] if not a.startswith("-")]   # macOS adds -psn_... when launched from Finder
    if paths:
        root.after(200, lambda: app.load(paths[-1]))
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
