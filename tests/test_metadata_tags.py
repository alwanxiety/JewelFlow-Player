import base64
import importlib.util
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def _load_bridge(tmp: Path):
    keys = ("JEWELFLOW_DATA_DIR", "JEWELFLOW_ISOLATED", "JEWELFLOW_VK_DATA",
            "JEWELFLOW_MUSIC_VK", "JEWELFLOW_COVERS_DIR", "JEWELFLOW_CACHE_DIR",
            "JEWELFLOW_MUSIC_YANDEX", "JEWELFLOW_MUSIC_SOUNDCLOUD", "JEWELFLOW_HELPER_SHA256")
    old = {k: os.environ.get(k) for k in keys}
    os.environ["JEWELFLOW_DATA_DIR"] = str(tmp)
    os.environ["JEWELFLOW_ISOLATED"] = "1"
    try:
        spec = importlib.util.spec_from_file_location("ym_bridge_meta_test", ROOT / "ym_bridge.py")
        module = importlib.util.module_from_spec(spec)
        sys.modules["ym_bridge_meta_test"] = module
        spec.loader.exec_module(module)
        return module
    finally:
        for k, v in old.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


def _ogg_crc_table():
    table = []
    for i in range(256):
        r = i << 24
        for _ in range(8):
            r = ((r << 1) ^ 0x04C11DB7) if (r & 0x80000000) else (r << 1)
            r &= 0xFFFFFFFF
        table.append(r)
    return table


def _ogg_page(packet: bytes, seq: int, flags: int, serial: int = 0x1234) -> bytes:
    table = _ogg_crc_table()
    segs = []
    n = len(packet)
    while n >= 255:
        segs.append(255)
        n -= 255
    segs.append(n)
    hdr = bytearray(b"OggS" + bytes([0, flags]) + struct.pack("<qIII", 0, serial, seq, 0)
                    + bytes([len(segs)]) + bytes(segs))
    out = bytes(hdr) + packet
    crc = 0
    for b in out:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[((crc >> 24) & 0xFF) ^ b]
    hdr[22:26] = struct.pack("<I", crc)
    return bytes(hdr) + packet


class MetadataTagTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="jf_meta_test_", ignore_cleanup_errors=True)
        cls.bridge = _load_bridge(Path(cls.tmp.name))
        cls.tmp_path = Path(cls.tmp.name)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def _make_flac(self, name: str) -> Path:
        p = self.tmp_path / name
        si = bytearray(34)
        bits = (44100 << 44) | (1 << 41) | (15 << 36)
        si[10:18] = bits.to_bytes(8, "big")
        p.write_bytes(b"fLaC" + bytes([0x80, 0, 0, 34]) + bytes(si))
        return p

    def _make_ogg(self, name: str) -> Path:
        p = self.tmp_path / name
        idp = (bytes([1]) + b"vorbis" + struct.pack("<IBIiiiB", 0, 1, 44100, 0, 0, 0, 0xB8) + bytes([1]))
        comment = (bytes([3]) + b"vorbis" + struct.pack("<I", 4) + b"test"
                   + struct.pack("<I", 1) + struct.pack("<I", 11) + b"COMMENT=old" + bytes([1]))
        p.write_bytes(_ogg_page(idp, 0, 2) + _ogg_page(comment, 1, 4))
        return p

    def test_mp3_preserves_extra_images_languages_and_tags(self):
        from mutagen.id3 import APIC, COMM, ID3, TIT2, USLT
        p = self.tmp_path / "extra.mp3"
        tags = ID3()
        tags.add(TIT2(encoding=3, text="Old"))
        tags.add(APIC(encoding=3, mime="image/jpeg", type=3, desc="Cover", data=b"front-old"))
        tags.add(APIC(encoding=3, mime="image/jpeg", type=4, desc="Back", data=b"back"))
        tags.add(APIC(encoding=3, mime="image/jpeg", type=4, desc="Cover", data=b"back-cover"))
        tags.add(USLT(encoding=3, lang="eng", desc="", text="old lyrics"))
        tags.add(USLT(encoding=3, lang="rus", desc="", text="перевод"))
        tags.add(COMM(encoding=3, lang="eng", desc="", text="keep comment"))
        tags.save(str(p), v2_version=3)

        self.bridge._write_tags(str(p), "mp3", "New", "Artist", "", b"front-new", "new lyrics")
        self.bridge._write_tags(str(p), "mp3", "New", "Artist", "", b"front-new", "new lyrics")
        loaded = ID3(str(p))
        apics = loaded.getall("APIC")
        self.assertEqual(sorted(f.type for f in apics), [3, 4, 4])
        self.assertEqual(sorted(f.desc for f in apics if f.type == 4), ["Back", "Cover"])
        self.assertEqual(sorted(f.data for f in apics if f.type == 4), [b"back", b"back-cover"])
        self.assertEqual([f.data for f in apics if f.type == 3], [b"front-new"])
        uslts = loaded.getall("USLT")
        self.assertEqual(sorted((f.lang, str(f)) for f in uslts),
                         [("eng", "new lyrics"), ("rus", "перевод")])
        self.assertEqual([str(f) for f in loaded.getall("COMM")], ["keep comment"])
        # Header version must remain ID3v2.3 without forced conversion.
        self.assertEqual(p.read_bytes()[3], 3)

    def test_flac_preserves_other_pictures_and_metadata(self):
        from mutagen.flac import FLAC, Picture
        p = self._make_flac("extra.flac")
        audio = FLAC(str(p))
        audio["comment"] = "keep"
        audio["custom"] = "value"
        front = Picture(); front.type = 3; front.mime = "image/jpeg"; front.desc = "Cover"; front.data = b"front-old"
        back = Picture(); back.type = 4; back.mime = "image/jpeg"; back.desc = "Back"; back.data = b"back"
        audio.add_picture(front); audio.add_picture(back)
        audio.save()
        self.bridge._write_tags(str(p), "flac", "Title", "Artist", "Album", b"front-new", "lyrics")
        self.bridge._write_tags(str(p), "flac", "Title", "Artist", "Album", b"front-new", "lyrics")
        loaded = FLAC(str(p))
        self.assertEqual(sorted(pic.type for pic in loaded.pictures), [3, 4])
        self.assertEqual([pic.data for pic in loaded.pictures if pic.type == 4], [b"back"])
        self.assertEqual([pic.data for pic in loaded.pictures if pic.type == 3], [b"front-new"])
        self.assertEqual(loaded.get("comment"), ["keep"])
        self.assertEqual(loaded.get("custom"), ["value"])
        self.assertEqual(loaded.get("lyrics"), ["lyrics"])

    def test_ogg_preserves_other_pictures_and_metadata(self):
        from mutagen.flac import Picture
        from mutagen.oggvorbis import OggVorbis
        p = self._make_ogg("extra.ogg")
        audio = OggVorbis(str(p))
        audio["comment"] = "keep"
        front = Picture(); front.type = 3; front.mime = "image/jpeg"; front.desc = "Cover"; front.data = b"front-old"
        back = Picture(); back.type = 4; back.mime = "image/jpeg"; back.desc = "Back"; back.data = b"back"
        audio["metadata_block_picture"] = [base64.b64encode(x.write()).decode("ascii") for x in (front, back)]
        audio.save()
        self.bridge._write_tags(str(p), "ogg", "Title", "Artist", "Album", b"front-new", "lyrics")
        self.bridge._write_tags(str(p), "ogg", "Title", "Artist", "Album", b"front-new", "lyrics")
        loaded = OggVorbis(str(p))
        pics = [Picture(base64.b64decode(x)) for x in loaded.get("metadata_block_picture", [])]
        self.assertEqual(sorted(pic.type for pic in pics), [3, 4])
        self.assertEqual([pic.data for pic in pics if pic.type == 4], [b"back"])
        self.assertEqual([pic.data for pic in pics if pic.type == 3], [b"front-new"])
        self.assertEqual(loaded.get("comment"), ["keep"])
        self.assertEqual(loaded.get("lyrics"), ["lyrics"])

    def test_tag_local_file_verifies_and_replaces_atomically(self):
        from mutagen.id3 import APIC, ID3, TIT2
        p = self.tmp_path / "atomic.mp3"
        tags = ID3()
        tags.add(TIT2(encoding=3, text="Old"))
        tags.add(APIC(encoding=3, mime="image/jpeg", type=4, desc="Back", data=b"back"))
        tags.save(str(p), v2_version=3)
        cover = self.tmp_path / "cover.jpg"
        cover.write_bytes(b"new-cover")
        result = self.bridge.tag_local_file(str(p), str(cover), "new lyrics", title="New", artist="Artist")
        self.assertEqual(result["status"], "ok")
        loaded = ID3(str(p))
        self.assertEqual(str(loaded.getall("TIT2")[0]), "New")
        self.assertEqual(sorted(f.type for f in loaded.getall("APIC")), [3, 4])
        leftovers = list(self.tmp_path.glob("atomic.mp3.jewel_tmp.*"))
        self.assertEqual(leftovers, [])

    def test_unsupported_cover_format_rejected(self):
        from mutagen.id3 import ID3, TIT2
        p = self.tmp_path / "bmp.mp3"
        tags = ID3()
        tags.add(TIT2(encoding=3, text="Old"))
        tags.save(str(p), v2_version=3)
        bmp = self.tmp_path / "cover.bmp"
        bmp.write_bytes(b"BM" + b"\x00" * 64)
        with self.assertRaises(RuntimeError):
            self.bridge.tag_local_file(str(p), str(bmp), "", title="New")


if __name__ == "__main__":
    unittest.main()
