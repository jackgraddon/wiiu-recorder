# PyInstaller spec for the Riiplay Converter app; run through build.sh, which sets BIN_DIR (rwu2raw + ffmpeg).
import os
import sys

HERE = os.path.dirname(os.path.abspath(SPEC))
BIN = os.environ["BIN_DIR"]
EXT = ".exe" if sys.platform == "win32" else ""
VERSION = os.environ.get("APP_VERSION", "1.0.0")

a = Analysis([os.path.join(HERE, "riiplay_converter.py")], pathex=[os.path.dirname(HERE)],
             binaries=[(os.path.join(BIN, "rwu2raw" + EXT), "."), (os.path.join(BIN, "ffmpeg" + EXT), ".")],
             excludes=["numpy", "PIL"])
pyz = PYZ(a.pure)
exe = EXE(pyz, a.scripts, [], exclude_binaries=True, name="riiplay-converter", console=False,
          argv_emulation=False, strip=False, upx=False)
coll = COLLECT(exe, a.binaries, a.datas, name="riiplay-converter", strip=False, upx=False)

if sys.platform == "darwin":
    app = BUNDLE(coll, name="Riiplay Converter.app", bundle_identifier="com.jackgraddon.riiplay-converter",
                 version=VERSION,
                 info_plist={
                     "CFBundleShortVersionString": VERSION,
                     "NSHighResolutionCapable": True,
                     "LSMinimumSystemVersion": "11.0",
                     # Drop a recording folder, the SD card's wiiu-recorder folder or a .rwu file on the icon.
                     "CFBundleDocumentTypes": [
                         {"CFBundleTypeName": "Folder", "CFBundleTypeRole": "Viewer",
                          "LSItemContentTypes": ["public.folder", "public.volume"]},
                         {"CFBundleTypeName": "Wii U recording", "CFBundleTypeRole": "Viewer",
                          "CFBundleTypeExtensions": ["rwu"], "LSItemContentTypes": ["public.data"]},
                     ],
                 })
