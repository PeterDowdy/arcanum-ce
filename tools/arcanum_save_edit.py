#!/usr/bin/env python3
"""Arcanum: Of Steamworks and Magick Obscura — Retail-Compatible Save Editor & Test-Arena Tool.

Supports inspecting, editing, unpacking, repacking, and round-trip verifying
Arcanum v1.0.7.4 / Arcanum-CE save slots (.gsi, .tfai, .tfaf, data.sav, mobile.mdy).

Field layouts are parsed directly from src/game/obj.h and src/game/obj.c so all
18 object types and ~250 OBJ_F_* fields stay 100% synchronized with the engine.
"""

from __future__ import annotations

import argparse
import dataclasses
import glob
import io
import os
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Optional, Tuple

REPO_ROOT = Path(__file__).resolve().parent.parent
OBJ_H_PATH = REPO_ROOT / "src" / "game" / "obj.h"
OBJ_C_PATH = REPO_ROOT / "src" / "game" / "obj.c"

# ObjectType enum values (src/game/obj.h)
OBJ_TYPE_NAMES = {
    0: "WALL",
    1: "PORTAL",
    2: "CONTAINER",
    3: "SCENERY",
    4: "PROJECTILE",
    5: "WEAPON",
    6: "AMMO",
    7: "ARMOR",
    8: "GOLD",
    9: "FOOD",
    10: "SCROLL",
    11: "KEY",
    12: "KEY_RING",
    13: "WRITTEN",
    14: "GENERIC",
    15: "PC",
    16: "NPC",
    17: "TRAP",
}

# Stat enum values (src/game/stat.h)
STAT_NAMES = {
    "STR": 0,
    "DEX": 1,
    "CON": 2,
    "BEA": 3,
    "INT": 4,
    "PER": 5,
    "WP": 6,
    "CH": 7,
    "LEVEL": 17,
    "XP": 18,
    "EXPERIENCE_POINTS": 18,
    "ALIGNMENT": 19,
    "FATE_POINTS": 20,
    "UNSPENT_POINTS": 21,
    "MAGICK_POINTS": 22,
    "TECH_POINTS": 23,
    "POISON_LEVEL": 24,
    "AGE": 25,
    "GENDER": 26,
    "RACE": 27,
}
STAT_ID_TO_NAME = {v: k for k, v in STAT_NAMES.items() if k != "EXPERIENCE_POINTS"}

SPELL_COLLEGES = [
    "CONVEYANCE", "DIVINATION", "AIR", "EARTH", "FIRE", "WATER",
    "FORCE", "MENTAL", "META", "MORPH", "NATURE", "NECROMANTIC_BLACK",
    "NECROMANTIC_WHITE", "PHANTASM", "SUMMONING", "TEMPORAL",
]
TECH_DISCIPLINES = [
    "HERBOLOGY", "CHEMISTRY", "ELECTRIC", "EXPLOSIVES",
    "GUN_SMITHY", "MECHANICAL", "SMITHY", "THERAPEUTICS",
]

# Type-specific block mapping: obj_type -> list of (block_begin_name, block_end_name, base_word)
TYPE_BLOCKS: Dict[int, List[Tuple[str, str, int]]] = {
    0: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_WALL_BEGIN", "OBJ_F_WALL_END", 2)],
    1: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_PORTAL_BEGIN", "OBJ_F_PORTAL_END", 2)],
    2: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_CONTAINER_BEGIN", "OBJ_F_CONTAINER_END", 2)],
    3: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_SCENERY_BEGIN", "OBJ_F_SCENERY_END", 2)],
    4: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_PROJECTILE_BEGIN", "OBJ_F_PROJECTILE_END", 2)],
    5: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_WEAPON_BEGIN", "OBJ_F_WEAPON_END", 3)],
    6: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_AMMO_BEGIN", "OBJ_F_AMMO_END", 3)],
    7: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_ARMOR_BEGIN", "OBJ_F_ARMOR_END", 3)],
    8: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_GOLD_BEGIN", "OBJ_F_GOLD_END", 3)],
    9: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_FOOD_BEGIN", "OBJ_F_FOOD_END", 3)],
    10: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_SCROLL_BEGIN", "OBJ_F_SCROLL_END", 3)],
    11: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_KEY_BEGIN", "OBJ_F_KEY_END", 3)],
    12: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_KEY_RING_BEGIN", "OBJ_F_KEY_RING_END", 3)],
    13: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_WRITTEN_BEGIN", "OBJ_F_WRITTEN_END", 3)],
    14: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_ITEM_BEGIN", "OBJ_F_ITEM_END", 2), ("OBJ_F_GENERIC_BEGIN", "OBJ_F_GENERIC_END", 3)],
    15: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_CRITTER_BEGIN", "OBJ_F_CRITTER_END", 2), ("OBJ_F_PC_BEGIN", "OBJ_F_PC_END", 4)],
    16: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_CRITTER_BEGIN", "OBJ_F_CRITTER_END", 2), ("OBJ_F_NPC_BEGIN", "OBJ_F_NPC_END", 4)],
    17: [("OBJ_F_BEGIN", "OBJ_F_END", 0), ("OBJ_F_TRAP_BEGIN", "OBJ_F_TRAP_END", 2)],
}

BITMAP_WORDS = {
    0: 3, 1: 3, 2: 3, 3: 3, 4: 3,
    5: 4, 6: 4, 7: 4, 8: 4, 9: 4, 10: 4, 11: 4, 12: 4, 13: 4, 14: 4,
    15: 5, 16: 5,
    17: 3,
}


@dataclasses.dataclass
class FieldSpec:
    name: str
    od_type: str
    word: int
    bit: int


class SchemaCache:
    """Loads exact OBJ_F_* enum order and OD_TYPE_* assignments from C source."""

    def __init__(self) -> None:
        self.enum_order: List[str] = []
        self.field_types: Dict[str, str] = {}
        self.type_fields: Dict[int, List[FieldSpec]] = {}
        self._load()

    def _load(self) -> None:
        h_text = OBJ_H_PATH.read_text(encoding="utf-8")
        # Extract ObjectField enum
        m = re.search(r"typedef enum ObjectField\s*\{(.*?)\}\s*ObjectField;", h_text, re.S)
        if not m:
            raise RuntimeError(f"Could not find ObjectField enum in {OBJ_H_PATH}")
        for line in m.group(1).splitlines():
            line = re.sub(r"//.*", "", line).strip()
            if not line or not line.startswith("OBJ_F_"):
                continue
            name = line.split(",")[0].split("=")[0].strip()
            self.enum_order.append(name)

        c_text = OBJ_C_PATH.read_text(encoding="utf-8")
        for m2 in re.finditer(r"object_fields\[(OBJ_F_\w+)\]\.type\s*=\s*(OD_TYPE_\w+);", c_text):
            self.field_types[m2.group(1)] = m2.group(2)

        idx_of = {name: i for i, name in enumerate(self.enum_order)}
        for obj_type, blocks in TYPE_BLOCKS.items():
            specs: List[FieldSpec] = []
            for begin_name, end_name, base_word in blocks:
                b_idx = idx_of[begin_name]
                e_idx = idx_of[end_name]
                for offset, enum_idx in enumerate(range(b_idx + 1, e_idx)):
                    fname = self.enum_order[enum_idx]
                    od_type = self.field_types[fname]
                    word = base_word + (offset // 32)
                    bit = offset % 32
                    specs.append(FieldSpec(fname, od_type, word, bit))
            self.type_fields[obj_type] = specs


SCHEMA = SchemaCache()


# ---------------------------------------------------------------------------
# .gsi metadata
# ---------------------------------------------------------------------------

@dataclasses.dataclass
class SaveInfoGsi:
    version: int
    module_name: str
    pc_name: str
    map_id: int
    days: int
    milliseconds: int
    pc_portrait: int
    pc_level: int
    pc_location: int
    story_state: int
    description: str

    @property
    def pc_x(self) -> int:
        return self.pc_location & 0xFFFFFFFF

    @property
    def pc_y(self) -> int:
        return (self.pc_location >> 32) & 0xFFFFFFFF

    def set_pc_xy(self, x: int, y: int) -> None:
        self.pc_location = (x & 0xFFFFFFFF) | ((y & 0xFFFFFFFF) << 32)


def _read_len_str(f: io.BufferedIOBase) -> str:
    (n,) = struct.unpack("<i", f.read(4))
    if n <= 0:
        return ""
    return f.read(n).decode("latin1")


def _write_len_str(f: io.BufferedIOBase, s: str) -> None:
    b = s.encode("latin1")
    f.write(struct.pack("<i", len(b)))
    if b:
        f.write(b)


def read_gsi(path: Path) -> SaveInfoGsi:
    with open(path, "rb") as f:
        (version,) = struct.unpack("<i", f.read(4))
        module_name = _read_len_str(f)
        pc_name = _read_len_str(f)
        map_id, days, ms, portrait, level, loc, story = struct.unpack("<iIIiiqi", f.read(32))
        desc = _read_len_str(f)
    return SaveInfoGsi(version, module_name, pc_name, map_id, days, ms, portrait, level, loc, story, desc)


def write_gsi(path: Path, gsi: SaveInfoGsi) -> None:
    with open(path, "wb") as f:
        f.write(struct.pack("<i", gsi.version))
        _write_len_str(f, gsi.module_name)
        _write_len_str(f, gsi.pc_name)
        f.write(struct.pack(
            "<iIIiiqi",
            gsi.map_id, gsi.days, gsi.milliseconds,
            gsi.pc_portrait, gsi.pc_level, gsi.pc_location, gsi.story_state,
        ))
        _write_len_str(f, gsi.description)


# ---------------------------------------------------------------------------
# .tfai / .tfaf archive
# ---------------------------------------------------------------------------

def unpack_tfa(tfai_path: Path, tfaf_path: Path, out_dir: Path) -> List[str]:
    """Unpacks .tfai/.tfaf into out_dir, returning ordered relative file paths."""
    out_dir.mkdir(parents=True, exist_ok=True)
    cur_parts: List[str] = []
    files: List[str] = []
    with open(tfai_path, "rb") as fi, open(tfaf_path, "rb") as ff:
        while True:
            raw_type = fi.read(4)
            if not raw_type:
                break
            (rec_type,) = struct.unpack("<i", raw_type)
            if rec_type == 0:
                (name_len,) = struct.unpack("<i", fi.read(4))
                name = fi.read(name_len).decode("latin1")
                (size,) = struct.unpack("<i", fi.read(4))
                data = ff.read(size)
                if len(data) != size:
                    raise EOFError(f"Short read in {tfaf_path} for {name}: expected {size}, got {len(data)}")
                rel = Path(*cur_parts, name)
                dest = out_dir / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
                files.append(str(rel))
            elif rec_type == 1:
                (name_len,) = struct.unpack("<i", fi.read(4))
                name = fi.read(name_len).decode("latin1")
                cur_parts.append(name)
                (out_dir / Path(*cur_parts)).mkdir(parents=True, exist_ok=True)
            elif rec_type == 2:
                if cur_parts:
                    cur_parts.pop()
            elif rec_type == 3:
                break
            else:
                raise ValueError(f"Unknown .tfai record type {rec_type}")
    return files


def pack_tfa(in_dir: Path, tfai_path: Path, tfaf_path: Path) -> None:
    """Packs in_dir into .tfai/.tfaf (skipping 0-byte files per tig_file_archive rules)."""
    with open(tfai_path, "wb") as fi, open(tfaf_path, "wb") as ff:
        def _walk(d: Path) -> None:
            entries = sorted(d.iterdir(), key=lambda p: (p.is_dir(), p.name.lower()))
            for entry in entries:
                if entry.is_dir():
                    bname = entry.name.encode("latin1")
                    fi.write(struct.pack("<ii", 1, len(bname)))
                    fi.write(bname)
                    _walk(entry)
                    fi.write(struct.pack("<i", 2))
                elif entry.is_file():
                    data = entry.read_bytes()
                    if len(data) == 0:
                        continue  # copy_file_stream_size rejects 0-byte files
                    bname = entry.name.encode("latin1")
                    fi.write(struct.pack("<ii", 0, len(bname)))
                    fi.write(bname)
                    fi.write(struct.pack("<i", len(data)))
                    ff.write(data)

        _walk(in_dir)
        fi.write(struct.pack("<i", 3))


# ---------------------------------------------------------------------------
# SizeableArray & ObjectID & ObjRecord (mobile.mdy / .mob)
# ---------------------------------------------------------------------------

@dataclasses.dataclass
class SizeableArray:
    elem_size: int
    bitset_id: int
    items: Dict[int, bytes]  # key -> raw bytes of length elem_size
    min_words: int = 0

    @classmethod
    def read(cls, f: io.BufferedIOBase) -> "SizeableArray":
        elem_size, count, bitset_id = struct.unpack("<iii", f.read(12))
        raw_elems = f.read(elem_size * count)
        (word_count,) = struct.unpack("<i", f.read(4))
        words = struct.unpack(f"<{word_count}I", f.read(4 * word_count)) if word_count else ()
        keys: List[int] = []
        for wi, w in enumerate(words):
            if w == 0:
                continue
            for bi in range(32):
                if (w >> bi) & 1:
                    keys.append(wi * 32 + bi)
        if len(keys) != count:
            raise ValueError(f"SizeableArray popcount mismatch: {len(keys)} != {count}")
        items = {k: raw_elems[i * elem_size:(i + 1) * elem_size] for i, k in enumerate(keys)}
        return cls(elem_size, bitset_id, items, min_words=word_count)

    def write(self, f: io.BufferedIOBase) -> None:
        keys = sorted(self.items.keys())
        max_key = keys[-1] if keys else -1
        needed_words = max(self.min_words, (max_key // 32) + 1 if max_key >= 0 else 0)
        words = [0] * needed_words
        for k in keys:
            words[k // 32] |= 1 << (k % 32)
        f.write(struct.pack("<iii", self.elem_size, len(keys), self.bitset_id))
        for k in keys:
            val = self.items[k]
            assert len(val) == self.elem_size
            f.write(val)
        f.write(struct.pack("<i", needed_words))
        if words:
            f.write(struct.pack(f"<{needed_words}I", *words))

    def get_i32(self, key: int, default: int = 0) -> int:
        return struct.unpack("<i", self.items[key])[0] if key in self.items else default

    def set_i32(self, key: int, val: int) -> None:
        self.items[key] = struct.pack("<i", val)

    def get_u32(self, key: int, default: int = 0) -> int:
        return struct.unpack("<I", self.items[key])[0] if key in self.items else default

    def set_u32(self, key: int, val: int) -> None:
        self.items[key] = struct.pack("<I", val)


@dataclasses.dataclass
class ObjRecord:
    version: int
    proto_oid: bytes  # 24 bytes
    oid: bytes        # 24 bytes
    obj_type: int
    bitmap: List[int]
    fields: Dict[str, object]  # field_name -> parsed value (None if presence==0)

    @property
    def proto_id(self) -> Optional[int]:
        oid_type = struct.unpack_from("<h", self.proto_oid, 0)[0]
        if oid_type == 1:  # OID_TYPE_A
            return struct.unpack_from("<i", self.proto_oid, 8)[0]
        return None

    def set_field(self, name: str, value: object) -> None:
        specs = SCHEMA.type_fields[self.obj_type]
        for sp in specs:
            if sp.name == name:
                self.bitmap[sp.word] |= 1 << sp.bit
                self.fields[name] = value
                return
        raise KeyError(f"Field {name} not valid for obj_type {self.obj_type}")

    def get_field(self, name: str, default: object = None) -> object:
        return self.fields.get(name, default)

    @classmethod
    def read(cls, f: io.BufferedIOBase) -> Optional["ObjRecord"]:
        raw_ver = f.read(4)
        if not raw_ver:
            return None
        (version,) = struct.unpack("<i", raw_ver)
        if version != 119:
            raise ValueError(f"Unexpected ObjRecord version {version} (expected 119)")
        proto_oid = f.read(24)
        oid = f.read(24)
        (obj_type,) = struct.unpack("<i", f.read(4))
        (num_fields,) = struct.unpack("<h", f.read(2))
        nwords = BITMAP_WORDS[obj_type]
        bitmap = list(struct.unpack(f"<{nwords}I", f.read(4 * nwords)))

        fields: Dict[str, object] = {}
        set_count = 0
        for sp in SCHEMA.type_fields[obj_type]:
            if (bitmap[sp.word] >> sp.bit) & 1:
                set_count += 1
                fields[sp.name] = _read_field_val(f, sp.od_type)

        if set_count != num_fields:
            raise ValueError(
                f"ObjRecord num_fields mismatch for type {obj_type}: header={num_fields}, bitmap={set_count}"
            )
        return cls(version, proto_oid, oid, obj_type, bitmap, fields)

    def write(self, f: io.BufferedIOBase) -> None:
        specs = SCHEMA.type_fields[self.obj_type]
        num_fields = sum(1 for sp in specs if (self.bitmap[sp.word] >> sp.bit) & 1)
        f.write(struct.pack("<i", self.version))
        f.write(self.proto_oid)
        f.write(self.oid)
        f.write(struct.pack("<ih", self.obj_type, num_fields))
        f.write(struct.pack(f"<{len(self.bitmap)}I", *self.bitmap))
        for sp in specs:
            if (self.bitmap[sp.word] >> sp.bit) & 1:
                _write_field_val(f, sp.od_type, self.fields[sp.name])


def _read_field_val(f: io.BufferedIOBase, od_type: str) -> object:
    if od_type == "OD_TYPE_INT32":
        return struct.unpack("<i", f.read(4))[0]
    (presence,) = struct.unpack("<B", f.read(1))
    if presence == 0:
        return None
    if od_type == "OD_TYPE_INT64":
        return struct.unpack("<q", f.read(8))[0]
    if od_type == "OD_TYPE_HANDLE":
        return f.read(24)
    if od_type == "OD_TYPE_STRING":
        (slen,) = struct.unpack("<i", f.read(4))
        raw = f.read(slen + 1)
        return raw[:-1].decode("latin1") if raw.endswith(b"\x00") else raw.decode("latin1")
    if od_type.endswith("_ARRAY"):
        return SizeableArray.read(f)
    raise ValueError(f"Unsupported OD_TYPE in file: {od_type}")


def _write_field_val(f: io.BufferedIOBase, od_type: str, val: object) -> None:
    if od_type == "OD_TYPE_INT32":
        f.write(struct.pack("<i", int(val)))
        return
    if val is None:
        f.write(b"\x00")
        return
    f.write(b"\x01")
    if od_type == "OD_TYPE_INT64":
        f.write(struct.pack("<q", int(val)))
    elif od_type == "OD_TYPE_HANDLE":
        assert isinstance(val, (bytes, bytearray)) and len(val) == 24
        f.write(val)
    elif od_type == "OD_TYPE_STRING":
        b = str(val).encode("latin1")
        f.write(struct.pack("<i", len(b)))
        f.write(b + b"\x00")
    elif od_type.endswith("_ARRAY"):
        assert isinstance(val, SizeableArray)
        val.write(f)
    else:
        raise ValueError(f"Unsupported OD_TYPE in file: {od_type}")


def read_mobile_mdy(path: Path) -> List[ObjRecord]:
    objs: List[ObjRecord] = []
    with open(path, "rb") as f:
        while True:
            rec = ObjRecord.read(f)
            if rec is None:
                break
            objs.append(rec)
    return objs


def write_mobile_mdy(path: Path, objs: List[ObjRecord]) -> None:
    with open(path, "wb") as f:
        for obj in objs:
            obj.write(f)


# ---------------------------------------------------------------------------
# Save slot helpers
# ---------------------------------------------------------------------------

def resolve_slot_files(save_dir: Path, slot_prefix: str) -> Tuple[Path, Path, Path, Optional[Path]]:
    """Returns (gsi_path, tfai_path, tfaf_path, bmp_path) for a slot like Slot0000."""
    tfai = save_dir / f"{slot_prefix}.tfai"
    tfaf = save_dir / f"{slot_prefix}.tfaf"
    bmp = save_dir / f"{slot_prefix}.bmp"
    gsi_matches = sorted(save_dir.glob(f"{slot_prefix}*.gsi"))
    if not gsi_matches:
        raise FileNotFoundError(f"No .gsi file matching {save_dir}/{slot_prefix}*.gsi")
    return gsi_matches[0], tfai, tfaf, (bmp if bmp.exists() else None)


def find_current_map_mdy(unpacked_dir: Path) -> Tuple[Path, Optional[str]]:
    """Reads data.sav section 3 (Map) to find the active map's mobile.mdy."""
    data_sav = unpacked_dir / "data.sav"
    if data_sav.exists():
        raw = data_sav.read_bytes()
        # Look for Save\Current\maps\<map>\n or maps\<map>\n
        m = re.search(rb"maps\\([^\r\n\\]+)\n", raw)
        if m:
            map_name = m.group(1).decode("latin1")
            cand = unpacked_dir / "maps" / map_name / "mobile.mdy"
            if cand.exists():
                return cand, map_name
    # Fallback: first mobile.mdy containing an OBJ_TYPE_PC
    for cand in sorted((unpacked_dir / "maps").glob("*/mobile.mdy")):
        objs = read_mobile_mdy(cand)
        if any(o.obj_type == 15 for o in objs):
            return cand, cand.parent.name
    raise FileNotFoundError(f"Could not locate active map mobile.mdy in {unpacked_dir}")


# ---------------------------------------------------------------------------
# CLI commands
# ---------------------------------------------------------------------------

def cmd_inspect(args: argparse.Namespace) -> None:
    save_dir = Path(args.save_dir)
    gsi_path, tfai_path, tfaf_path, _ = resolve_slot_files(save_dir, args.slot)
    gsi = read_gsi(gsi_path)
    print(f"=== Save Slot: {args.slot} ({gsi_path.name}) ===")
    print(f"  Version:     {gsi.version}")
    print(f"  Module:      {gsi.module_name}")
    print(f"  PC Name:     {gsi.pc_name}")
    print(f"  Description: {gsi.description}")
    print(f"  Map ID:      {gsi.map_id}")
    print(f"  DateTime:    day {gsi.days}, {gsi.milliseconds} ms")
    print(f"  Level:       {gsi.pc_level}")
    print(f"  Location:    ({gsi.pc_x}, {gsi.pc_y})")
    print(f"  Story State: {gsi.story_state}")

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        files = unpack_tfa(tfai_path, tfaf_path, tmp_path)
        print(f"  Archived files: {len(files)}")
        mdy_path, map_name = find_current_map_mdy(tmp_path)
        objs = read_mobile_mdy(mdy_path)
        print(f"  Active map:  {map_name} ({len(objs)} objects in mobile.mdy)")

        pcs = [o for o in objs if o.obj_type == 15]
        if not pcs:
            print("  [No PC object found in mobile.mdy]")
            return
        pc = pcs[0]
        print("\n=== PC Object ===")
        loc = pc.get_field("OBJ_F_LOCATION")
        if loc is not None:
            print(f"  OBJ_F_LOCATION: ({loc & 0xFFFFFFFF}, {(loc >> 32) & 0xFFFFFFFF})")
        print(f"  Name:           {pc.get_field('OBJ_F_PC_PLAYER_NAME')}")
        print(f"  HP pts/adj/dmg: {pc.get_field('OBJ_F_HP_PTS')}/{pc.get_field('OBJ_F_HP_ADJ')}/{pc.get_field('OBJ_F_HP_DAMAGE')}")
        print(f"  Fatigue p/a/d:  {pc.get_field('OBJ_F_CRITTER_FATIGUE_PTS')}/{pc.get_field('OBJ_F_CRITTER_FATIGUE_ADJ')}/{pc.get_field('OBJ_F_CRITTER_FATIGUE_DAMAGE')}")
        print(f"  Inventory num:  {pc.get_field('OBJ_F_CRITTER_INVENTORY_NUM')}")

        stats: Optional[SizeableArray] = pc.get_field("OBJ_F_CRITTER_STAT_BASE_IDX")
        if isinstance(stats, SizeableArray):
            stat_strs = [f"{STAT_ID_TO_NAME.get(k, k)}={stats.get_i32(k)}" for k in sorted(stats.items.keys())]
            print("  Stats:          " + ", ".join(stat_strs))

        gold_oid = pc.get_field("OBJ_F_CRITTER_GOLD")
        if gold_oid is not None:
            for o in objs:
                if o.oid == gold_oid:
                    print(f"  Gold:           {o.get_field('OBJ_F_GOLD_QUANTITY')}")
                    break

        st: Optional[SizeableArray] = pc.get_field("OBJ_F_CRITTER_SPELL_TECH_IDX")
        if isinstance(st, SizeableArray):
            spells = [f"{SPELL_COLLEGES[k]}={st.get_u32(k)}" for k in range(16) if k in st.items and st.get_u32(k)]
            techs = [f"{TECH_DISCIPLINES[k-17]}={st.get_u32(k)}" for k in range(17, 25) if k in st.items and st.get_u32(k)]
            if spells:
                print("  Spells:         " + ", ".join(spells))
            if techs:
                print("  Tech:           " + ", ".join(techs))


def cmd_edit(args: argparse.Namespace) -> None:
    save_dir = Path(args.save_dir)
    gsi_path, tfai_path, tfaf_path, bmp_path = resolve_slot_files(save_dir, args.slot)
    out_slot = args.out_slot or args.slot
    gsi = read_gsi(gsi_path)

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        unpack_tfa(tfai_path, tfaf_path, tmp_path)
        mdy_path, _ = find_current_map_mdy(tmp_path)
        objs = read_mobile_mdy(mdy_path)

        pc = next((o for o in objs if o.obj_type == 15), None)
        if pc is None:
            raise RuntimeError("No PC object found in active map mobile.mdy")

        # Edit stats
        if args.set_stat:
            stats = pc.get_field("OBJ_F_CRITTER_STAT_BASE_IDX")
            if not isinstance(stats, SizeableArray):
                stats = SizeableArray(4, 0, {})
            for spec in args.set_stat:
                k_str, v_str = spec.split("=", 1)
                k = STAT_NAMES[k_str.upper()] if k_str.upper() in STAT_NAMES else int(k_str)
                v = int(v_str)
                stats.set_i32(k, v)
                if k == STAT_NAMES["LEVEL"]:
                    gsi.pc_level = v
            pc.set_field("OBJ_F_CRITTER_STAT_BASE_IDX", stats)

        # Edit gold
        if args.set_gold is not None:
            gold_oid = pc.get_field("OBJ_F_CRITTER_GOLD")
            found_gold = False
            if gold_oid is not None:
                for o in objs:
                    if o.oid == gold_oid:
                        o.set_field("OBJ_F_GOLD_QUANTITY", args.set_gold)
                        found_gold = True
                        break
            if not found_gold:
                raise RuntimeError("PC has no existing gold stack object to modify")

        # Edit location
        if args.set_loc:
            x_s, y_s = args.set_loc.split(",", 1)
            x, y = int(x_s), int(y_s)
            loc = (x & 0xFFFFFFFF) | ((y & 0xFFFFFFFF) << 32)
            pc.set_field("OBJ_F_LOCATION", loc)
            gsi.set_pc_xy(x, y)

        # Edit spells / tech
        if args.set_spell or args.set_tech:
            st = pc.get_field("OBJ_F_CRITTER_SPELL_TECH_IDX")
            if not isinstance(st, SizeableArray):
                st = SizeableArray(4, 0, {})
            for spec in (args.set_spell or []):
                k_str, v_str = spec.split("=", 1)
                k = SPELL_COLLEGES.index(k_str.upper()) if k_str.upper() in SPELL_COLLEGES else int(k_str)
                st.set_u32(k, int(v_str))
            for spec in (args.set_tech or []):
                k_str, v_str = spec.split("=", 1)
                k = (17 + TECH_DISCIPLINES.index(k_str.upper())) if k_str.upper() in TECH_DISCIPLINES else (17 + int(k_str))
                st.set_u32(k, int(v_str))
            pc.set_field("OBJ_F_CRITTER_SPELL_TECH_IDX", st)

        if args.set_name:
            pc.set_field("OBJ_F_PC_PLAYER_NAME", args.set_name)
            gsi.pc_name = args.set_name

        if args.description is not None:
            gsi.description = args.description

        write_mobile_mdy(mdy_path, objs)

        # Write output slot files
        out_tfai = save_dir / f"{out_slot}.tfai"
        out_tfaf = save_dir / f"{out_slot}.tfaf"
        out_bmp = save_dir / f"{out_slot}.bmp"
        out_gsi = save_dir / f"{out_slot}{gsi.description}.gsi"
        pack_tfa(tmp_path, out_tfai, out_tfaf)
        write_gsi(out_gsi, gsi)
        if bmp_path and out_bmp != bmp_path:
            shutil.copy2(bmp_path, out_bmp)
        print(f"Wrote edited save slot: {out_gsi}")


def cmd_roundtrip(args: argparse.Namespace) -> None:
    save_dir = Path(args.save_dir)
    gsi_path, tfai_path, tfaf_path, _ = resolve_slot_files(save_dir, args.slot)
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        # 1. GSI round-trip
        gsi = read_gsi(gsi_path)
        gsi_out = tmp_path / "test.gsi"
        write_gsi(gsi_out, gsi)
        assert gsi_path.read_bytes() == gsi_out.read_bytes(), "GSI round-trip byte mismatch!"
        print("[PASS] .gsi byte-for-byte round-trip")

        # 2. TFA unpack + every mobile.mdy round-trip
        unpacked = tmp_path / "unpacked"
        unpack_tfa(tfai_path, tfaf_path, unpacked)
        mdy_count = 0
        obj_count = 0
        for mdy in sorted(unpacked.glob("maps/*/mobile.mdy")):
            orig = mdy.read_bytes()
            objs = read_mobile_mdy(mdy)
            re_out = tmp_path / f"re_{mdy.parent.name}.mdy"
            write_mobile_mdy(re_out, objs)
            re_bytes = re_out.read_bytes()
            assert orig == re_bytes, f"mobile.mdy mismatch in {mdy}: orig={len(orig)}B vs re={len(re_bytes)}B"
            mdy_count += 1
            obj_count += len(objs)
        print(f"[PASS] {mdy_count} mobile.mdy file(s) ({obj_count} objects) byte-for-byte round-trip")

        # 3. Repack & re-unpack equality
        re_tfai = tmp_path / "re.tfai"
        re_tfaf = tmp_path / "re.tfaf"
        pack_tfa(unpacked, re_tfai, re_tfaf)
        unpacked2 = tmp_path / "unpacked2"
        unpack_tfa(re_tfai, re_tfaf, unpacked2)
        for p in sorted(unpacked.rglob("*")):
            if p.is_file() and p.stat().st_size > 0:
                rel = p.relative_to(unpacked)
                assert (unpacked2 / rel).read_bytes() == p.read_bytes(), f"Repack mismatch on {rel}"
        print("[PASS] .tfai/.tfaf unpack -> pack -> unpack lossless verification")


def cmd_unpack(args: argparse.Namespace) -> None:
    save_dir = Path(args.save_dir)
    _, tfai_path, tfaf_path, _ = resolve_slot_files(save_dir, args.slot)
    files = unpack_tfa(tfai_path, tfaf_path, Path(args.out_dir))
    print(f"Unpacked {len(files)} files into {args.out_dir}")


def cmd_pack(args: argparse.Namespace) -> None:
    save_dir = Path(args.save_dir)
    pack_tfa(Path(args.in_dir), save_dir / f"{args.slot}.tfai", save_dir / f"{args.slot}.tfaf")
    print(f"Packed {args.in_dir} into {save_dir}/{args.slot}.tfai/.tfaf")


def main() -> None:
    p = argparse.ArgumentParser(description="Arcanum Save Editor & Test-Arena Tool")
    sub = p.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="Inspect a save slot")
    p_ins.add_argument("save_dir", help="Path to modules/Arcanum/Save")
    p_ins.add_argument("slot", help="8-char slot prefix (e.g. Slot0000 or SlotAuto)")
    p_ins.set_defaults(func=cmd_inspect)

    p_ed = sub.add_parser("edit", help="Edit a save slot into a test arena")
    p_ed.add_argument("save_dir", help="Path to modules/Arcanum/Save")
    p_ed.add_argument("slot", help="Source 8-char slot prefix")
    p_ed.add_argument("--out-slot", help="Destination 8-char slot prefix (defaults to overwrite)")
    p_ed.add_argument("--description", help="Save description string")
    p_ed.add_argument("--set-stat", action="append", help="Set base stat, e.g. STR=20 or LEVEL=50")
    p_ed.add_argument("--set-gold", type=int, help="Set PC gold quantity")
    p_ed.add_argument("--set-loc", help="Set PC tile location X,Y")
    p_ed.add_argument("--set-spell", action="append", help="Set spell college rank 0..5, e.g. FORCE=5")
    p_ed.add_argument("--set-tech", action="append", help="Set tech discipline rank 0..7, e.g. SMITHY=7")
    p_ed.add_argument("--set-name", help="Set PC name")
    p_ed.set_defaults(func=cmd_edit)

    p_rt = sub.add_parser("roundtrip", help="Verify byte-for-byte round-trip of a save slot")
    p_rt.add_argument("save_dir")
    p_rt.add_argument("slot")
    p_rt.set_defaults(func=cmd_roundtrip)

    p_un = sub.add_parser("unpack", help="Unpack .tfai/.tfaf to a directory")
    p_un.add_argument("save_dir")
    p_un.add_argument("slot")
    p_un.add_argument("out_dir")
    p_un.set_defaults(func=cmd_unpack)

    p_pk = sub.add_parser("pack", help="Pack a directory to .tfai/.tfaf")
    p_pk.add_argument("save_dir")
    p_pk.add_argument("slot")
    p_pk.add_argument("in_dir")
    p_pk.set_defaults(func=cmd_pack)

    args = p.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
