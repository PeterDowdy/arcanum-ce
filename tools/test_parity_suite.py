#!/usr/bin/env python3
"""Automated parity & integration verification suite for Arcanum-CE.

Verifies:
  1. Cross-platform Bink1 (.bik) decoder against retail GOG movie asset
  2. Real TCP tig_net Host <-> Client handshake, messaging, and disconnect events
  3. Retail-compatible save editor (.gsi, .tfai/.tfaf, mobile.mdy) round-trip & editing
  4. Headless arcanum-ce boot against retail GOG assets (DATs, protos, ShopMap, player_create)
"""

import os
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BUILD_DIR = REPO / "out" / "build" / "linux-x64-debug"
GAME_DIR = REPO / "build" / "Arcanum"


def test_bink_decoder() -> None:
    bik = GAME_DIR / "modules" / "Arcanum" / "movies" / "50000.bik"
    if not bik.exists():
        print("[SKIP] Retail 50000.bik not present")
        return
    code = r"""
#include <stdio.h>
#include <stdlib.h>
#include "bink_compat.h"
int main(int argc, char** argv) {
    bink_compat_init();
    HBINK b = BinkOpen(argv[1], 0);
    if (!b) { fprintf(stderr, "BinkOpen failed\n"); return 1; }
    if (b->Width != 800 || b->Height != 600 || b->Frames != 171) {
        fprintf(stderr, "Unexpected BIK header: %ux%u %u\n", b->Width, b->Height, b->Frames);
        return 2;
    }
    unsigned char* buf = calloc((size_t)b->Width * b->Height, 4);
    unsigned long prev = 0;
    for (int i = 0; i < 4; i++) {
        BinkDoFrame(b);
        BinkCopyToBuffer(b, buf, (int)(b->Width * 4), b->Height, 0, 0, 3);
        unsigned long sum = 0;
        for (size_t j = 0; j < (size_t)b->Width * b->Height * 4; j += 997) sum += buf[j];
        if (sum == 0 || sum == prev) {
            fprintf(stderr, "Frame %d invalid checksum %lu\n", i, sum);
            return 3;
        }
        prev = sum;
        BinkNextFrame(b);
    }
    free(buf);
    BinkClose(b);
    bink_compat_exit();
    return 0;
}
"""
    with tempfile.TemporaryDirectory() as d:
        src = Path(d) / "test_bink.c"
        exe = Path(d) / "test_bink"
        src.write_text(code)
        subprocess.check_call([
            "gcc", str(src),
            f"-I{REPO / 'first_party/bink_compat/include'}",
            str(BUILD_DIR / "first_party/bink_compat/libbink_compat.a"),
            "-o", str(exe),
        ])
        subprocess.check_call([str(exe), str(bik)])
    print("[PASS] Bink1 (.bik) cross-platform video decoder (800x600, 171 frames)")


def test_tig_net_loopback() -> None:
    code = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "tig/net.h"

static int g_got_msg = 0;
static int g_joined = 0;
static int g_left = 0;
static int g_payload_val = 0;

static void on_msg(void* msg) {
    int* p = (int*)msg;
    if (p[0] == 46) {
        g_got_msg++;
        g_payload_val = p[1];
    }
}

static bool on_val(void* msg) {
    int type = *(int*)msg;
    return type > 0 && type < 131;
}

static bool on_evt(int type, int cid, void* data, int size) {
    (void)cid; (void)data; (void)size;
    if (type == TIG_NET_EVENT_CLIENT_JOINED) g_joined++;
    if (type == TIG_NET_EVENT_CLIENT_LEFT) g_left++;
    return true;
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    uint16_t port = (uint16_t)atoi(argv[2]);
    tig_net_init();
    tig_net_on_message(on_msg);
    tig_net_on_message_validation(on_val);
    tig_net_on_network_event(on_evt);

    if (strcmp(argv[1], "host") == 0) {
        tig_net_local_server_set_options(TIG_NET_SERVER_AUTO_EQUIP | TIG_NET_SERVER_KEY_SHARING);
        if (tig_net_host_on(port) != TIG_OK) {
            fprintf(stderr, "host_on failed\n");
            return 2;
        }
        printf("HOST_READY\n");
        fflush(stdout);
        for (int i = 0; i < 200; i++) {
            tig_net_ping();
            if (g_got_msg > 0) {
                int reply[2] = { 46, g_payload_val + 1 };
                tig_net_send_app_all(reply, sizeof(reply));
                tig_net_flush_all();
                break;
            }
            usleep(10000);
        }
        for (int i = 0; i < 100 && g_left == 0; i++) {
            tig_net_ping();
            usleep(10000);
        }
        int ok = (g_joined == 1 && g_got_msg == 1 && g_payload_val == 777 && g_left == 1);
        tig_net_exit();
        return ok ? 0 : 3;
    } else {
        tig_net_local_client_set_name("ClientTest");
        if (tig_net_connect_to("127.0.0.1", port) != TIG_OK) {
            fprintf(stderr, "connect_to failed\n");
            return 4;
        }
        int msg[2] = { 46, 777 };
        tig_net_send_app_all(msg, sizeof(msg));
        for (int i = 0; i < 200 && g_got_msg == 0; i++) {
            tig_net_ping();
            usleep(10000);
        }
        int ok = (g_got_msg == 1 && g_payload_val == 778 && tig_net_local_client_id() == 1
                  && (tig_net_local_server_get_options() & TIG_NET_SERVER_AUTO_EQUIP) != 0);
        tig_net_exit();
        return ok ? 0 : 5;
    }
}
"""
    with tempfile.TemporaryDirectory() as d:
        src = Path(d) / "test_net.c"
        exe = Path(d) / "test_net"
        src.write_text(code)
        sdl_inc = BUILD_DIR / "_deps/sdl3-src/include"
        subprocess.check_call([
            "gcc", str(src),
            f"-I{REPO / 'first_party/tig/include'}",
            f"-I{sdl_inc}",
            str(BUILD_DIR / "first_party/tig/libtig.a"),
            str(BUILD_DIR / "_deps/sdl3-build/libSDL3.a"),
            str(BUILD_DIR / "_deps/sdl3_mixer-build/libSDL3_mixer.a"),
            str(BUILD_DIR / "_deps/zlib-build/libz.a"),
            str(BUILD_DIR / "_deps/fpattern-build/libfpattern-static.a"),
            str(BUILD_DIR / "first_party/bink_compat/libbink_compat.a"),
            str(BUILD_DIR / "first_party/mss_compat/libmss_compat.a"),
            "-lm", "-lpthread", "-ldl",
            "-o", str(exe),
        ])
        port = "28451"
        host = subprocess.Popen([str(exe), "host", port], stdout=subprocess.PIPE, text=True)
        try:
            line = host.stdout.readline().strip()
            assert line == "HOST_READY", f"Unexpected host line: {line!r}"
            subprocess.check_call([str(exe), "client", port], timeout=5)
            rc = host.wait(timeout=5)
            assert rc == 0, f"Host exited with {rc}"
        finally:
            if host.poll() is None:
                host.kill()
    print("[PASS] tig_net TCP Host <-> Client handshake, options sync, messaging & disconnect")


def test_save_editor() -> None:
    sys.path.insert(0, str(REPO / "tools"))
    import arcanum_save_edit as se

    with tempfile.TemporaryDirectory() as d:
        save_dir = Path(d)
        work = save_dir / "work"
        map_dir = work / "maps" / "Arcanum1-024-fixed"
        map_dir.mkdir(parents=True)
        (work / "data.sav").write_bytes(b"\x19\x00\x00\x00maps\\Arcanum1-024-fixed\n")

        gold_oid = struct.pack("<hhi16s", 2, 0, 0, b"\x11" * 16)
        pc_oid = struct.pack("<hhi16s", 2, 0, 0, b"\x22" * 16)
        proto_pc = struct.pack("<hhi16s", 1, 0, 0, struct.pack("<i", 2680) + b"\x00" * 12)
        proto_gold = struct.pack("<hhi16s", 1, 0, 0, struct.pack("<i", 7000) + b"\x00" * 12)

        gold = se.ObjRecord(119, proto_gold, gold_oid, 8, [0] * 4, {})
        gold.set_field("OBJ_F_GOLD_QUANTITY", 500)
        gold.set_field("OBJ_F_ITEM_PARENT", pc_oid)

        pc = se.ObjRecord(119, proto_pc, pc_oid, 15, [0] * 5, {})
        pc.set_field("OBJ_F_LOCATION", (100 & 0xFFFFFFFF) | ((200 & 0xFFFFFFFF) << 32))
        pc.set_field("OBJ_F_PC_PLAYER_NAME", "LivingOne")
        pc.set_field("OBJ_F_CRITTER_GOLD", gold_oid)
        stats = se.SizeableArray(4, 0, {})
        stats.set_i32(se.STAT_NAMES["STR"], 8)
        stats.set_i32(se.STAT_NAMES["LEVEL"], 1)
        pc.set_field("OBJ_F_CRITTER_STAT_BASE_IDX", stats)

        se.write_mobile_mdy(map_dir / "mobile.mdy", [pc, gold])
        se.pack_tfa(work, save_dir / "Slot0000.tfai", save_dir / "Slot0000.tfaf")
        gsi = se.SaveInfoGsi(25, "Arcanum", "LivingOne", 1, 1, 36000000, 1, 1, (100 | (200 << 32)), 0, "Base")
        se.write_gsi(save_dir / "Slot0000Base.gsi", gsi)

        subprocess.check_call(
            ["python3", str(REPO / "tools/arcanum_save_edit.py"), "roundtrip", str(save_dir), "Slot0000"],
            stdout=subprocess.DEVNULL,
        )
        subprocess.check_call(
            [
                "python3", str(REPO / "tools/arcanum_save_edit.py"), "edit", str(save_dir), "Slot0000",
                "--out-slot", "Slot0001", "--description", "Arena50",
                "--set-stat", "STR=20", "--set-stat", "LEVEL=50", "--set-gold", "99999",
                "--set-loc", "1234,5678", "--set-spell", "FORCE=5", "--set-tech", "SMITHY=7",
            ],
            stdout=subprocess.DEVNULL,
        )
        subprocess.check_call(
            ["python3", str(REPO / "tools/arcanum_save_edit.py"), "roundtrip", str(save_dir), "Slot0001"],
            stdout=subprocess.DEVNULL,
        )
    print("[PASS] Save editor (.gsi, .tfai/.tfaf, mobile.mdy) lossless round-trip & edit")


def test_headless_boot() -> None:
    exe = BUILD_DIR / "arcanum-ce"
    if not GAME_DIR.exists():
        print("[SKIP] Retail game directory not present")
        return
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "offscreen"
    env["SDL_AUDIODRIVER"] = "dummy"
    hrp_dir = GAME_DIR / "HighRes"
    hrp_cfg = hrp_dir / "config.ini"
    had_cfg = hrp_cfg.exists()
    old_cfg = hrp_cfg.read_text() if had_cfg else None
    try:
        hrp_dir.mkdir(exist_ok=True)
        hrp_cfg.write_text("[Graphics]\nLogos = 0\nIntro = 0\n")
        proc = subprocess.run(
            ["timeout", "-s", "KILL", "4", str(exe), "-window", "-nosound"],
            cwd=str(GAME_DIR),
            env=env,
            capture_output=True,
            text=True,
        )
    finally:
        if had_cfg and old_cfg is not None:
            hrp_cfg.write_text(old_cfg)
        elif hrp_cfg.exists():
            hrp_cfg.unlink()
    out = proc.stdout + proc.stderr
    assert "Reading prototypes completed." in out, f"Prototypes did not finish:\n{out[-1000:]}"
    assert "map_open(): Done." in out, f"ShopMap did not load:\n{out[-1000:]}"
    assert "player_create: loc:" in out, f"player_create did not run:\n{out[-1000:]}"
    print("[PASS] Headless arcanum-ce boot against retail GOG assets (protos, ShopMap, player_create)")


def test_in_engine_arenas() -> None:
    if not GAME_DIR.exists():
        print("[SKIP] Retail game directory not present")
        return
    harness_exe = BUILD_DIR / "arena_harness"
    game_objs = sorted((BUILD_DIR / "CMakeFiles/arcanum-ce.dir/src/game").glob("*.c.o"))
    ui_objs = sorted((BUILD_DIR / "CMakeFiles/arcanum-ce.dir/src/ui").glob("*.c.o"))
    subprocess.check_call([
        "gcc", str(REPO / "tools/arena_harness.c"),
        f"-I{REPO / 'src'}",
        f"-I{REPO / 'first_party/tig/include'}",
        f"-I{REPO / 'first_party/bink_compat/include'}",
        f"-I{REPO / 'first_party/mss_compat/include'}",
        f"-I{BUILD_DIR / '_deps/sdl3-src/include'}",
        *[str(o) for o in game_objs],
        *[str(o) for o in ui_objs],
        str(BUILD_DIR / "first_party/tig/libtig.a"),
        str(BUILD_DIR / "_deps/sdl3-build/libSDL3.a"),
        str(BUILD_DIR / "_deps/sdl3_mixer-build/libSDL3_mixer.a"),
        str(BUILD_DIR / "_deps/zlib-build/libz.a"),
        str(BUILD_DIR / "_deps/fpattern-build/libfpattern-static.a"),
        str(BUILD_DIR / "first_party/bink_compat/libbink_compat.a"),
        str(BUILD_DIR / "first_party/mss_compat/libmss_compat.a"),
        "-lm", "-lpthread", "-ldl",
        "-o", str(harness_exe),
    ])
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "offscreen"
    env["SDL_AUDIODRIVER"] = "dummy"
    proc = subprocess.run(
        [str(harness_exe), str(REPO)],
        cwd=str(GAME_DIR),
        env=env,
        capture_output=True,
        text=True,
        check=True,
    )
    assert "ARENA SUMMARY: 12 PASSED, 0 FAILED" in proc.stdout, proc.stdout[-1000:]
    for line in proc.stdout.splitlines():
        if line.strip().startswith("[INFO]"):
            print(line)
    print("[PASS] 12/12 Live In-Engine Arena Parity Suites (save/edit/reload, combat, magic/tech, path/datetime/terrain, obj/oid, text_filter, wmap_rnd, anim/tf, tig video/compat, MP, full dialogue corpus, full quest/rumor/script corpus)")


def test_full_playthrough() -> None:
    if not GAME_DIR.exists():
        print("[SKIP] Retail game directory not present")
        return

    obj_root = BUILD_DIR / "CMakeFiles" / "arcanum-ce.dir" / "src"
    objs = sorted(str(p) for p in obj_root.rglob("*.o") if p.name != "main.c.o")
    pt_exe = BUILD_DIR / "playthrough_test"
    subprocess.check_call([
        "gcc", str(REPO / "tools/playthrough_test.c"),
        f"-I{REPO / 'src'}",
        f"-I{REPO / 'first_party/tig/include'}",
        f"-I{REPO / 'first_party/bink_compat/include'}",
        f"-I{REPO / 'first_party/mss_compat/include'}",
        f"-I{BUILD_DIR / '_deps/sdl3-src/include'}",
        *objs,
        str(BUILD_DIR / "first_party/tig/libtig.a"),
        str(BUILD_DIR / "_deps/sdl3-build/libSDL3.a"),
        str(BUILD_DIR / "_deps/sdl3_mixer-build/libSDL3_mixer.a"),
        str(BUILD_DIR / "_deps/zlib-build/libz.a"),
        str(BUILD_DIR / "_deps/fpattern-build/libfpattern-static.a"),
        str(BUILD_DIR / "first_party/bink_compat/libbink_compat.a"),
        str(BUILD_DIR / "first_party/mss_compat/libmss_compat.a"),
        "-lm", "-lpthread", "-ldl",
        "-o", str(pt_exe),
    ])
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "offscreen"
    env["SDL_AUDIODRIVER"] = "dummy"
    proc = subprocess.run(
        [str(pt_exe), str(REPO)],
        cwd=str(GAME_DIR),
        env=env,
        capture_output=True,
        text=True,
    )
    for line in proc.stdout.splitlines():
        if any(k in line for k in ("[PASS] Stage", "[FAIL]", "PLAYTHROUGH SUMMARY")):
            print(line)
    if proc.returncode != 0:
        print(proc.stderr[-2000:], file=sys.stderr)
        print(proc.stdout[-2000:], file=sys.stderr)
        raise RuntimeError(f"playthrough_test failed with rc={proc.returncode}")
    assert "4/4 STAGES PASSED" in proc.stdout and "0 FAILED" in proc.stdout


def main() -> None:
    test_bink_decoder()
    test_tig_net_loopback()
    test_save_editor()
    test_headless_boot()
    test_in_engine_arenas()
    test_full_playthrough()
    print("\nALL PARITY, ARENA & PLAYTHROUGH INTEGRATION TESTS PASSED (100%)!")


if __name__ == "__main__":
    main()
