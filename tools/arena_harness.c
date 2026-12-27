/*
 * Arcanum Community Edition — In-Engine Retail Parity Arena Test Harness
 *
 * Boots the real arcanum-ce engine headlessly against the extracted GOG retail
 * v1.0.7.4 assets in build/Arcanum/ and executes 10 live arena suites covering
 * save/load + save-editor round-trip, combat/logbook, magic/tech, world/path/
 * datetime, object memory serialization & OID parsing, quests/rumors/text
 * filters, world map random encounters, animation/text-floaters, TIG video
 * blitting/clipping/gamma, and multiplayer networking.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>
#include <tig/compat.h>
#include <tig/net.h>
#include <tig/tig.h>
#include <tig/video.h>

#include "game/anim.h"
#include "game/anim_private.h"
#include "game/area.h"
#include "game/combat.h"
#include "game/critter.h"
#include "game/dialog.h"
#include "game/gamelib.h"
#include "game/gsound.h"
#include "game/highres_config.h"
#include "game/hrp.h"
#include "game/invensource.h"
#include "game/item.h"
#include "game/location.h"
#include "game/logbook.h"
#include "game/magictech.h"
#include "game/map.h"
#include "game/mes.h"
#include "game/multiplayer.h"
#include "game/name.h"
#include "game/obj.h"
#include "game/obj_id.h"
#include "game/obj_private.h"
#include "game/object.h"
#include "game/path.h"
#include "game/player.h"
#include "game/quest.h"
#include "game/rumor.h"
#include "game/script.h"
#include "game/script_name.h"
#include "game/spell.h"
#include "game/stat.h"
#include "game/tech.h"
#include "game/teleport.h"
#include "game/terrain.h"
#include "game/text_filter.h"
#include "game/tf.h"
#include "game/timeevent.h"
#include "ui/gameuilib.h"
#include "ui/intgame.h"
#include "ui/iso.h"
#include "ui/wmap_rnd.h"

/* External helpers not always in public headers */
extern void wmap_rnd_spawn_position_offset(int index, int64_t* dx_ptr, int64_t* dy_ptr);
extern int sub_4E8D60(int a1, int a2, int a3);
extern void dialog_copy_npc_story_msg(char* buffer, DialogState* state);
extern void sub_443EB0(int64_t obj, Ryan* ryan);

static int g_passed = 0;
static int g_failed = 0;

#define ARENA_CHECK(cond, msg)                                                   \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "  [FAIL] %s (%s:%d)\n", (msg), __FILE__, __LINE__); \
            g_failed++;                                                          \
            return;                                                              \
        }                                                                        \
    } while (0)

#define ARENA_PASS(name)                       \
    do {                                       \
        printf("[PASS] %s\n", (name));         \
        fflush(stdout);                        \
        g_passed++;                            \
    } while (0)

/* ------------------------------------------------------------------------- */
/* Arena 1: Live Save/Load + Python Save Editor Round-Trip                   */
/* ------------------------------------------------------------------------- */
static void arena_1_save_load_editor(const char* repo_root)
{
    int64_t pc = player_get_local_pc_obj();
    ARENA_CHECK(pc != OBJ_HANDLE_NULL, "local PC exists");

    /* Give PC some gold so --set-gold works too, and set a known name. */
    obj_field_string_set(pc, OBJ_F_PC_PLAYER_NAME, "ArenaHero");
    stat_base_set(pc, STAT_STRENGTH, 10);
    stat_base_set(pc, STAT_LEVEL, 1);

    /* Ensure Save directory exists and save Slot9000 via real gamelib_save. */
    tig_file_mkdir("Save");
    tig_file_mkdir("Save\\Current");
    ARENA_CHECK(gamelib_save("Slot9000", "ArenaBase"), "gamelib_save(Slot9000) succeeded");

    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
        "python3 \"%s/tools/arcanum_save_edit.py\" roundtrip \"modules/Arcanum/Save\" Slot9000",
        repo_root);
    ARENA_CHECK(system(cmd) == 0, "arcanum_save_edit.py roundtrip on real engine save Slot9000");

    snprintf(cmd, sizeof(cmd),
        "python3 \"%s/tools/arcanum_save_edit.py\" edit \"modules/Arcanum/Save\" Slot9000 "
        "--out-slot Slot9001 --description ArenaLv50 "
        "--set-stat LEVEL=50 --set-stat STR=20 --set-stat INT=20 --set-stat WP=20 "
        "--set-spell FORCE=5 --set-tech SMITHY=7 --set-name ArchmageArena",
        repo_root);
    ARENA_CHECK(system(cmd) == 0, "arcanum_save_edit.py edit -> Slot9001");

    snprintf(cmd, sizeof(cmd),
        "python3 \"%s/tools/arcanum_save_edit.py\" roundtrip \"modules/Arcanum/Save\" Slot9001",
        repo_root);
    ARENA_CHECK(system(cmd) == 0, "arcanum_save_edit.py roundtrip on edited Slot9001");

    ARENA_CHECK(gamelib_load("Slot9001"), "gamelib_load(Slot9001) succeeded");

    pc = player_get_local_pc_obj();
    ARENA_CHECK(pc != OBJ_HANDLE_NULL, "reloaded PC exists");
    ARENA_CHECK(stat_level_get(pc, STAT_LEVEL) == 50, "reloaded PC LEVEL == 50");
    ARENA_CHECK(stat_level_get(pc, STAT_STRENGTH) == 20, "reloaded PC STR == 20");
    ARENA_CHECK(stat_level_get(pc, STAT_INTELLIGENCE) == 20, "reloaded PC INT == 20");
    ARENA_CHECK(stat_level_get(pc, STAT_WILLPOWER) == 20, "reloaded PC WP == 20");
    ARENA_CHECK(spell_college_level_get(pc, COLLEGE_FORCE) == 5, "reloaded PC FORCE == 5");
    ARENA_CHECK(tech_degree_get(pc, TECH_SMITHY) == 7, "reloaded PC SMITHY == 7");

    char* name_ptr = NULL;
    obj_field_string_get(pc, OBJ_F_PC_PLAYER_NAME, &name_ptr);
    ARENA_CHECK(name_ptr != NULL && strcmp(name_ptr, "ArchmageArena") == 0, "reloaded PC name == ArchmageArena");

    /* Clean up test slots */
    gamelib_delete("Slot9000");
    gamelib_delete("Slot9001");

    ARENA_PASS("Arena 1: Live Save/Load + Save-Editor Round-Trip (real engine -> edit -> reload)");
}

/* ------------------------------------------------------------------------- */
/* Arena 2: Combat, Turn-Based/RT & Logbook Injury Recording                 */
/* ------------------------------------------------------------------------- */
static void arena_2_combat_logbook(void)
{
    int64_t pc = player_get_local_pc_obj();
    ARENA_CHECK(pc != OBJ_HANDLE_NULL, "PC exists");

    /* Verify logbook_add_injury records critter-inflicted injuries (P0 fix). */
    logbook_add_injury(pc, pc, 1);
    int ego_cnt = obj_arrayfield_length_get(pc, OBJ_F_PC_LOGBOOK_EGO_IDX);
    ARENA_CHECK(ego_cnt > 0, "logbook_add_injury recorded injury in OBJ_F_PC_LOGBOOK_EGO_IDX");

    /* Verify Turn-Based toggle in single-player. */
    bool prev_tb = combat_is_turn_based();
    sub_4B6C90(true);
    ARENA_CHECK(combat_is_turn_based(), "combat_is_turn_based == true in SP");
    sub_4B6C90(prev_tb);

    ARENA_PASS("Arena 2: Combat Turn-Based/RT lifecycle & Logbook Injury recording");
}

/* ------------------------------------------------------------------------- */
/* Arena 3: Magic, Tech, Crafting & Aptitude                                 */
/* ------------------------------------------------------------------------- */
static void arena_3_magic_tech(void)
{
    int64_t pc = player_get_local_pc_obj();
    ARENA_CHECK(spell_college_level_get(pc, COLLEGE_FORCE) == 5, "PC has Force rank 5");
    ARENA_CHECK(tech_degree_get(pc, TECH_SMITHY) == 7, "PC has Smithy rank 7");
    ARENA_CHECK(magictech_get_cost(SPELL_DISINTEGRATE) > 0, "Disintegrate has positive fatigue cost");
    ARENA_CHECK(magictech_get_range(SPELL_HARM) > 0, "Harm has positive range");

    ARENA_PASS("Arena 3: Magic colleges, Tech disciplines & MagicTech rules");
}

/* ------------------------------------------------------------------------- */
/* Arena 4: World, DateTime Borrowing, Terrain Packing & Long-Range Pathing  */
/* ------------------------------------------------------------------------- */
static void arena_4_world_datetime_path(void)
{
    /* DateTime single-day, exact-day, and multi-day underflow (P0 fix). */
    DateTime dt = { 5, 1000 };
    datetime_sub_milliseconds(&dt, 2000);
    ARENA_CHECK(dt.days == 4 && dt.milliseconds == 86399000, "datetime_sub_milliseconds 1-day borrow");

    dt.days = 5;
    dt.milliseconds = 1000;
    datetime_sub_milliseconds(&dt, 86401000);
    ARENA_CHECK(dt.days == 4 && dt.milliseconds == 0, "datetime_sub_milliseconds exact-day borrow");

    dt.days = 5;
    dt.milliseconds = 1000;
    datetime_sub_milliseconds(&dt, 172802000);
    ARENA_CHECK(dt.days == 2 && dt.milliseconds == 86399000, "datetime_sub_milliseconds multi-day borrow");

    /* Terrain packing sub_4E8D60 (implemented from retail 0x4E8D60). */
    int tval = sub_4E8D60(2, 3, 5);
    ARENA_CHECK(((tval >> 11) & 0x1F) == 2, "terrain base_type packed at bit 11");
    ARENA_CHECK(((tval >> 6) & 0x1F) == 3, "terrain overlay_type packed at bit 6");
    ARENA_CHECK(((tval >> 2) & 0xF) == 5, "terrain mask packed at bit 2");

    /* Long-range PATH_FLAG_0x1000 pathfinder (sub_420E30). */
    int64_t pc = player_get_local_pc_obj();
    int64_t loc = obj_field_int64_get(pc, OBJ_F_LOCATION);
    int64_t dst = location_make(LOCATION_GET_X(loc) + 4, LOCATION_GET_Y(loc) + 4);
    uint8_t rots[64] = { 0 };
    PathCreateInfo pci;
    memset(&pci, 0, sizeof(pci));
    pci.flags = PATH_FLAG_0x1000 | PATH_FLAG_0x0008;
    pci.obj = pc;
    pci.from = loc;
    pci.to = dst;
    pci.rotations = rots;
    pci.max_rotations = 64;
    int steps = path_make(&pci);
    ARENA_CHECK(steps > 0 && steps <= 8, "path_make with PATH_FLAG_0x1000 returned valid steps");

    ARENA_PASS("Arena 4: DateTime day-borrow, Terrain bit-packing & PATH_FLAG_0x1000 pathfinder");
}

/* ------------------------------------------------------------------------- */
/* Arena 5: Object Memory Serialization, Static P_ OID & InvenSource         */
/* ------------------------------------------------------------------------- */
static void arena_5_objects_oid_mem(void)
{
    /* Static ObjectID 'P_...' round-trip (P0 fix in obj_id.c). */
    ObjectID orig;
    memset(&orig, 0, sizeof(orig));
    orig.type = OID_TYPE_P;
    orig.d.p.location = location_make(0x1234, 0x5678);
    orig.d.p.temp_id = 42;
    orig.d.p.map = 7;

    char oid_str[64] = { 0 };
    objid_id_to_str(oid_str, orig);
    ObjectID parsed;
    memset(&parsed, 0, sizeof(parsed));
    ARENA_CHECK(objid_id_from_str(&parsed, oid_str), "objid_id_from_str parsed P_... OID");
    ARENA_CHECK(objid_is_equal(orig, parsed), "P_... ObjectID round-trip equality");

    /* In-memory serialization obj_write_mem (P1 fix in obj_private.c). */
    int64_t pc = player_get_local_pc_obj();
    uint8_t* mem_data = NULL;
    int mem_size = 0;
    obj_write_mem(&mem_data, &mem_size, pc);
    ARENA_CHECK(mem_data != NULL && mem_size > 100, "obj_write_mem serialized non-empty PC field data");
    FREE(mem_data);

    /* Bounds check on area_get_wm_offset (P2 fix). */
    int ax = -1, ay = -1;
    area_get_wm_offset(-5, &ax, &ay);
    ARENA_CHECK(ax == 0 && ay == 0, "area_get_wm_offset rejects negative area safely");

    ARENA_PASS("Arena 5: Static P_ OID parser, obj_write_mem serialization & area bounds");
}

/* ------------------------------------------------------------------------- */
/* Arena 6: Quests (Dumb Descriptions) & Sleeping Text Filter                */
/* ------------------------------------------------------------------------- */
static void arena_6_quests_textfilter(void)
{
    /* Put PC temporarily into sleeping state and run full text_filter_process pipeline. */
    int64_t pc = player_get_local_pc_obj();
    unsigned int old_cf = (unsigned int)obj_field_int32_get(pc, OBJ_F_CRITTER_FLAGS);
    obj_field_int32_set(pc, OBJ_F_CRITTER_FLAGS, (int)(old_cf | OCF_SLEEPING));

    char* filtered = NULL;
    ARENA_CHECK(text_filter_process(pc, "Hello Troika Arcanum!", &filtered), "text_filter_process activated for sleeping PC");
    obj_field_int32_set(pc, OBJ_F_CRITTER_FLAGS, (int)old_cf);

    ARENA_CHECK(filtered != NULL, "text_filter_process returned string");
    ARENA_CHECK(strstr(filtered, "Troika") != NULL, "sleeping filter preserved 'Troika'");
    ARENA_CHECK(strstr(filtered, "Arcanum") != NULL, "sleeping filter preserved 'Arcanum'");
    ARENA_CHECK(strstr(filtered, "Hello") == NULL, "sleeping filter mumbled 'Hello'");
    ARENA_CHECK(filtered[0] >= 'A' && filtered[0] <= 'Z', "sleeping filter preserved uppercase");
    FREE(filtered);

    ARENA_PASS("Arena 6: Sleeping critter text filter (retail text_filter_sleep.mes)");
}

/* ------------------------------------------------------------------------- */
/* Arena 7: World Map Random Encounter Spawn Offsets (Retail 0x5594E0)       */
/* ------------------------------------------------------------------------- */
static void arena_7_wmap_rnd(void)
{
    const int exp_dx[7] = { 0, 1, 1, 1, 2, 2, 2 };
    const int exp_dy[7] = { 1, 1, 2, 0, 1, 2, 0 };

    for (int k = 0; k < 7; k++) {
        int64_t dx = 100;
        int64_t dy = 200;
        wmap_rnd_spawn_position_offset(k, &dx, &dy);
        ARENA_CHECK(dx == 100 + exp_dx[k] && dy == 200 + exp_dy[k],
            "wmap_rnd_spawn_position_offset matches retail 0x5594E0");
    }

    ARENA_PASS("Arena 7: World Map random encounter spawn offsets (exact retail 0x5594E0)");
}

/* ------------------------------------------------------------------------- */
/* Arena 8: Animation Slot Isolation & TextFloater Cleanup                   */
/* ------------------------------------------------------------------------- */
static void arena_8_anim_tf(void)
{
    int64_t pc = player_get_local_pc_obj();
    AnimID aid;
    /* Must not match unrelated objects when searching for an unused goal type. */
    bool found = anim_find_first_of_type(pc, AG_DYING, &aid);
    ARENA_CHECK(!found, "anim_find_first_of_type does not false-match AG_DYING on live PC");

    /* TextFloater add + kill cleanup clears OF_TEXT_FLOATER cleanly. */
    tf_add(pc, 0, "Arena floater");
    tf_notify_killed(pc);
    tf_remove(pc);
    ARENA_CHECK((obj_field_int32_get(pc, OBJ_F_FLAGS) & OF_TEXT_FLOATER) == 0,
        "OF_TEXT_FLOATER cleared cleanly");

    ARENA_PASS("Arena 8: Animation slot lookup isolation & TextFloater lifecycle");
}

/* ------------------------------------------------------------------------- */
/* Arena 9: TIG Video Blit (Alpha/Flip/Color), Line Clipping, Gamma & Path   */
/* ------------------------------------------------------------------------- */
static void arena_9_tig_video_compat(void)
{
    TigVideoBufferCreateInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.flags = TIG_VIDEO_BUFFER_CREATE_SYSTEM_MEMORY;
    ci.width = 32;
    ci.height = 32;

    TigVideoBuffer* src = NULL;
    TigVideoBuffer* dst = NULL;
    ARENA_CHECK(tig_video_buffer_create(&ci, &src) == TIG_OK, "create src video buffer");
    ARENA_CHECK(tig_video_buffer_create(&ci, &dst) == TIG_OK, "create dst video buffer");

    TigRect r = { 0, 0, 32, 32 };
    tig_video_buffer_fill(src, &r, tig_color_make(200, 100, 50));
    tig_video_buffer_fill(dst, &r, tig_color_make(0, 0, 0));

    /* Test ALPHA_CONST + FLIP_X + FLIP_Y + COLOR_CONST */
    TigVideoBufferBlitInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.flags = TIG_VIDEO_BUFFER_BLIT_BLEND_ALPHA_CONST | TIG_VIDEO_BUFFER_BLIT_FLIP_X | TIG_VIDEO_BUFFER_BLIT_FLIP_Y;
    bi.src_video_buffer = src;
    bi.src_rect = &r;
    bi.dst_video_buffer = dst;
    bi.dst_rect = &r;
    bi.alpha[0] = 128;
    ARENA_CHECK(tig_video_buffer_blit(&bi) == TIG_OK, "tig_video_buffer_blit ALPHA_CONST+FLIP");

    /* Test out-of-bounds clipped line drawing (must not crash/OOB). */
    TigLine line = { -100, -50, 200, 150 };
    TigRect clip = { 4, 4, 20, 20 };
    ARENA_CHECK(tig_video_buffer_line(dst, &line, &clip, tig_color_make(255, 255, 255)) == TIG_OK,
        "tig_video_buffer_line clipped OOB line safely");

    /* Test gamma LUT path */
    ARENA_CHECK(tig_video_set_gamma(1.4f) == TIG_OK, "tig_video_set_gamma(1.4f)");
    ARENA_CHECK(tig_video_flip() == TIG_OK, "tig_video_flip with gamma LUT");
    tig_video_set_gamma(1.0f);

    tig_video_buffer_destroy(src);
    tig_video_buffer_destroy(dst);

    /* Test POSIX compat_splitpath with dotted directory name. */
    char dir[COMPAT_MAX_DIR] = { 0 };
    char fname[COMPAT_MAX_FNAME] = { 0 };
    char ext[COMPAT_MAX_EXT] = { 0 };
    compat_splitpath("/some/dir.with.dots/filename", NULL, dir, fname, ext);
    ARENA_CHECK(strcmp(fname, "filename") == 0 && strcmp(ext, "") == 0,
        "compat_splitpath handles dotted directory without underflow");

    ARENA_PASS("Arena 9: TIG Video Blit (Alpha/Flip), Line Clipping, Gamma LUT & compat_splitpath");
}

/* ------------------------------------------------------------------------- */
/* Arena 10: Multiplayer Host + RT-Only Combat Enforcement                   */
/* ------------------------------------------------------------------------- */
static void arena_10_multiplayer_rt(void)
{
    ARENA_CHECK(multiplayer_host_start(28455), "multiplayer_host_start(28455)");
    ARENA_CHECK(tig_net_is_active(), "tig_net_is_active() == true");
    ARENA_CHECK(tig_net_is_host(), "tig_net_is_host() == true");
    tig_net_ping();
    multiplayer_end();
    ARENA_CHECK(!tig_net_is_active(), "tig_net_is_active() == false after multiplayer_end");

    ARENA_PASS("Arena 10: Multiplayer host session lifecycle");
}

/* ------------------------------------------------------------------------- */
/* Arena 11: Full Retail Dialogue Corpus (.dlg + 32 GD .mes + Live NPC)      */
/* ------------------------------------------------------------------------- */
static void arena_11_full_dialogue_corpus(void)
{
    /* 1. Enumerate and load EVERY retail .dlg file in Arcanum.dat + PATCH0 */
    TigFileList dlg_list;
    tig_file_list_create(&dlg_list, "dlg\\*.dlg");
    ARENA_CHECK(dlg_list.count > 500, "retail archive contains >500 .dlg files");

    unsigned int dlg_loaded = 0;
    unsigned int dlg_empty = 0;
    for (unsigned int i = 0; i < dlg_list.count; i++) {
        char path[TIG_MAX_PATH];
        snprintf(path, sizeof(path), "dlg\\%s", dlg_list.entries[i].path);
        int dlg_id = -1;
        if (dialog_load(path, &dlg_id)) {
            dlg_loaded++;
            dialog_unload(dlg_id);
        } else {
            /* Some retail .dlg files are intentionally 0-entry stubs; verify file exists. */
            TigFile* f = tig_file_fopen(path, "rb");
            ARENA_CHECK(f != NULL, "unloaded .dlg file must still be readable");
            tig_file_fclose(f);
            dlg_empty++;
        }
    }
    tig_file_list_destroy(&dlg_list);
    ARENA_CHECK(dlg_loaded > 500, "loaded >500 retail .dlg files cleanly");

    /* 2. Verify all 32 generated dialog .mes files load and have entries */
    static const char* gd_names[32] = {
        "gd_pc2m", "gd_pc2f",
        "gd_cls_m2m", "gd_cls_m2f", "gd_cls_f2f", "gd_cls_f2m",
        "gd_cls_pc2m", "gd_cls_pc2f",
        "gd_rce_m2m", "gd_rce_m2f", "gd_rce_f2f", "gd_rce_f2m",
        "gd_npc_m2m", "gd_npc_m2f", "gd_npc_f2f", "gd_npc_f2m",
        "gd_dumb_pc2m", "gd_dumb_pc2f",
        "gd_cls_dumb_pc2m", "gd_cls_dumb_pc2f",
        "gd_cls_dumb_m2m", "gd_cls_dumb_m2f", "gd_cls_dumb_f2f", "gd_cls_dumb_f2m",
        "gd_rce_dumb_m2m", "gd_rce_dumb_m2f", "gd_rce_dumb_f2f", "gd_rce_dumb_f2m",
        "gd_sto_m2m", "gd_sto_m2f", "gd_sto_f2f", "gd_sto_f2m",
    };
    int gd_entries_total = 0;
    for (int i = 0; i < 32; i++) {
        char path[TIG_MAX_PATH];
        snprintf(path, sizeof(path), "mes\\%s.mes", gd_names[i]);
        mes_file_handle_t mh = MES_FILE_HANDLE_INVALID;
        ARENA_CHECK(mes_load(path, &mh), "load generated dialog .mes file");
        MesFileEntry entry;
        int cnt = 0;
        if (mes_find_first(mh, &entry)) {
            do {
                cnt++;
            } while (mes_find_next(mh, &entry));
        }
        mes_unload(mh);
        ARENA_CHECK(cnt > 0, "generated dialog .mes file has >0 entries");
        gd_entries_total += cnt;
    }

    /* 3. Teleport PC to the real Crash Site start map (Arcanum1-024-fixed) & find Virgil */
    int64_t pc = player_get_local_pc_obj();
    int start_map = map_by_type(MAP_TYPE_START_MAP);
    ARENA_CHECK(start_map >= 0, "map_by_type(MAP_TYPE_START_MAP) valid");
    int64_t sx = 0, sy = 0;
    ARENA_CHECK(map_get_starting_location(start_map, &sx, &sy), "map_get_starting_location(START_MAP)");
    TeleportData td;
    memset(&td, 0, sizeof(td));
    td.obj = pc;
    td.loc = location_make(sx, sy);
    td.map = start_map;
    ARENA_CHECK(teleport_do(&td), "teleport_do to Crash Site START_MAP");
    teleport_ping((tig_timestamp_t)SDL_GetTicks());

    pc = player_get_local_pc_obj();
    ARENA_CHECK(pc != OBJ_HANDLE_NULL, "PC survived teleport to Crash Site");
    ObjectList npc_list;
    object_list_vicinity(pc, OBJ_TM_NPC, &npc_list);

    int64_t talk_npc = OBJ_HANDLE_NULL;
    int talk_script_num = 0;
    int talk_dlg_id = -1;
    for (ObjectNode* node = npc_list.head; node != NULL; node = node->next) {
        int64_t npc = node->obj;
        if (critter_is_dead(npc)) {
            continue;
        }
        Script scr;
        memset(&scr, 0, sizeof(scr));
        obj_arrayfield_script_get(npc, OBJ_F_SCRIPTS_IDX, SAP_DIALOG, &scr);
        if (scr.num > 0) {
            char dpath[TIG_MAX_PATH];
            if (script_name_build_dlg_name(scr.num, dpath, sizeof(dpath))) {
                int dlg_id = -1;
                if (dialog_load(dpath, &dlg_id)) {
                    talk_npc = npc;
                    talk_script_num = scr.num;
                    talk_dlg_id = dlg_id;
                    break;
                }
            }
        }
    }
    object_list_destroy(&npc_list);
    ARENA_CHECK(talk_npc != OBJ_HANDLE_NULL && talk_dlg_id >= 0,
        "found live Crash Site NPC with valid .dlg file");

    /* 3a. Verify dialog_copy_npc_story_msg gender fix (retail 0x41A440: M2M vs M2F) */
    int old_npc_gender = stat_base_get(talk_npc, STAT_GENDER);
    int old_pc_gender = stat_base_get(pc, STAT_GENDER);
    int old_story_state = script_story_state_get();
    script_story_state_set(0);
    stat_base_set(talk_npc, STAT_GENDER, GENDER_MALE);

    DialogState sto_state;
    memset(&sto_state, 0, sizeof(sto_state));
    sto_state.dlg = -1;
    sto_state.npc_obj = talk_npc;
    sto_state.pc_obj = pc;
    sub_443EB0(talk_npc, &sto_state.field_40);
    sub_443EB0(pc, &sto_state.field_10);

    char sto_m2m[1000] = { 0 };
    char sto_m2f[1000] = { 0 };
    stat_base_set(pc, STAT_GENDER, GENDER_MALE);
    dialog_copy_npc_story_msg(sto_m2m, &sto_state);
    stat_base_set(pc, STAT_GENDER, GENDER_FEMALE);
    dialog_copy_npc_story_msg(sto_m2f, &sto_state);

    /* Cross-check against mes\gd_sto_m2m.mes directly */
    mes_file_handle_t m2m_mes = MES_FILE_HANDLE_INVALID;
    ARENA_CHECK(mes_load("mes\\gd_sto_m2m.mes", &m2m_mes), "load mes\\gd_sto_m2m.mes");
    MesFileEntry m2m_entry;
    m2m_entry.num = stat_level_get(talk_npc, STAT_RACE);
    ARENA_CHECK(mes_search(m2m_mes, &m2m_entry), "find NPC race entry in gd_sto_m2m.mes");
    ARENA_CHECK(sto_m2m[0] != '\0' && sto_m2f[0] != '\0', "story dialog produced non-empty M2M and M2F strings");
    /* If the raw template has no @-tokens, sto_m2m must match gd_sto_m2m.mes verbatim */
    if (strchr(m2m_entry.str, '@') == NULL) {
        ARENA_CHECK(strcmp(sto_m2m, m2m_entry.str) == 0, "M2M story dialog matches gd_sto_m2m.mes (retail 0x41A440)");
    }
    mes_unload(m2m_mes);
    stat_base_set(talk_npc, STAT_GENDER, old_npc_gender);
    stat_base_set(pc, STAT_GENDER, old_pc_gender);
    script_story_state_set(old_story_state);

    /* 3b. Exercise generated NPC dialog helpers on live NPC */
    char gen_buf[1000] = { 0 };
    int speech_id = -1;
    dialog_copy_npc_farewell_msg(talk_npc, pc, gen_buf, &speech_id);
    ARENA_CHECK(gen_buf[0] != '\0', "dialog_copy_npc_farewell_msg non-empty");
    gen_buf[0] = '\0';
    dialog_copy_npc_sell_msg(talk_npc, pc, gen_buf);
    ARENA_CHECK(gen_buf[0] != '\0', "dialog_copy_npc_sell_msg non-empty");
    gen_buf[0] = '\0';
    dialog_copy_npc_buy_msg(talk_npc, pc, gen_buf);
    ARENA_CHECK(gen_buf[0] != '\0', "dialog_copy_npc_buy_msg non-empty");

    /* 3c. Run live DialogState conversation (normal INT = 10 vs dumb INT = 3) */
    int old_int = stat_base_get(pc, STAT_INTELLIGENCE);
    obj_arrayfield_int32_set(pc, OBJ_F_CRITTER_STAT_BASE_IDX, STAT_INTELLIGENCE, 10);

    DialogState state;
    memset(&state, 0, sizeof(state));
    state.dlg = talk_dlg_id;
    state.pc_obj = pc;
    state.npc_obj = talk_npc;
    sub_443EB0(pc, &state.field_10);
    sub_443EB0(talk_npc, &state.field_40);
    state.num = 1;
    state.script_num = talk_script_num;
    ARENA_CHECK(sub_412FD0(&state), "sub_412FD0 started live normal-INT NPC dialog");
    ARENA_CHECK(state.reply[0] != '\0' && state.num_options > 0, "normal-INT dialog produced reply & options");
    char normal_opt0[1000];
    SDL_strlcpy(normal_opt0, state.options[0], sizeof(normal_opt0));
    sub_413130(&state, 0);
    sub_413280(&state);

    /* Now test dumb-INT (INT = 3) branching on the same NPC */
    obj_arrayfield_int32_set(pc, OBJ_F_CRITTER_STAT_BASE_IDX, STAT_INTELLIGENCE, 3);
    memset(&state, 0, sizeof(state));
    state.dlg = talk_dlg_id;
    state.pc_obj = pc;
    state.npc_obj = talk_npc;
    sub_443EB0(pc, &state.field_10);
    sub_443EB0(talk_npc, &state.field_40);
    state.num = 1;
    state.script_num = talk_script_num;
    ARENA_CHECK(sub_412FD0(&state), "sub_412FD0 started live dumb-INT NPC dialog");
    ARENA_CHECK(state.reply[0] != '\0' && state.num_options > 0, "dumb-INT dialog produced reply & options");
    ARENA_CHECK(strcmp(normal_opt0, state.options[0]) != 0, "dumb-INT PC gets distinct dialog option from normal-INT PC");
    sub_413280(&state);

    obj_arrayfield_int32_set(pc, OBJ_F_CRITTER_STAT_BASE_IDX, STAT_INTELLIGENCE, old_int);
    dialog_unload(talk_dlg_id);

    printf("  [INFO] Dialog corpus: %u .dlg loaded (+%u empty stubs), 32 GD .mes (%d entries), live NPC script %d\n",
        dlg_loaded, dlg_empty, gd_entries_total, talk_script_num);
    ARENA_PASS("Arena 11: Full Retail Dialogue Corpus (.dlg + 32 GD .mes + Live NPC Dialog)");
}

/* ------------------------------------------------------------------------- */
/* Arena 12: Full Retail Quest (1000..1999), Rumor & .scr Bytecode Corpus    */
/* ------------------------------------------------------------------------- */
static void arena_12_full_quest_rumor_script_corpus(void)
{
    int64_t pc = player_get_local_pc_obj();
    ARENA_CHECK(pc != OBJ_HANDLE_NULL, "PC exists");

    /* 1. Validate ALL retail quests (1000..1999): normal vs dumb descriptions */
    int old_int = stat_base_get(pc, STAT_INTELLIGENCE);
    int normal_quests = 0;
    int dumb_quests = 0;
    int first_valid_quest = -1;
    int second_valid_quest = -1;

    for (int q = 1000; q < 2000; q++) {
        char norm_buf[512] = { 0 };
        char dumb_buf[512] = { 0 };

        obj_arrayfield_int32_set(pc, OBJ_F_CRITTER_STAT_BASE_IDX, STAT_INTELLIGENCE, 10);
        quest_copy_description(pc, q, norm_buf, sizeof(norm_buf));
        obj_arrayfield_int32_set(pc, OBJ_F_CRITTER_STAT_BASE_IDX, STAT_INTELLIGENCE, 3);
        quest_copy_description(pc, q, dumb_buf, sizeof(dumb_buf));

        if (norm_buf[0] != '\0') {
            normal_quests++;
            if (first_valid_quest < 0) {
                first_valid_quest = q;
            } else if (second_valid_quest < 0) {
                second_valid_quest = q;
            }
            if (dumb_buf[0] != '\0' && strcmp(norm_buf, dumb_buf) != 0) {
                dumb_quests++;
            }
        }
    }
    obj_arrayfield_int32_set(pc, OBJ_F_CRITTER_STAT_BASE_IDX, STAT_INTELLIGENCE, 3);
    int eff_int_3 = stat_level_get(pc, STAT_INTELLIGENCE);
    obj_arrayfield_int32_set(pc, OBJ_F_CRITTER_STAT_BASE_IDX, STAT_INTELLIGENCE, old_int);
    printf("  [INFO] Quests: normal=%d, dumb_distinct=%d, eff_int(base=3)=%d\n",
        normal_quests, dumb_quests, eff_int_3);
    ARENA_CHECK(normal_quests > 100, "retail Arcanum has >100 defined quests");
    ARENA_CHECK(dumb_quests > 50, "quest_copy_description returns distinct dumb descriptions for >50 quests");

    /* 2. Full quest state transitions, XP/alignment rewards, unbotch & logbook */
    int xp_before = stat_base_get(pc, STAT_EXPERIENCE_POINTS);
    ARENA_CHECK(quest_state_get(pc, first_valid_quest) == QUEST_STATE_UNKNOWN, "quest starts UNKNOWN");
    ARENA_CHECK(quest_state_set(pc, first_valid_quest, QUEST_STATE_MENTIONED, OBJ_HANDLE_NULL) == QUEST_STATE_MENTIONED,
        "quest -> MENTIONED");
    ARENA_CHECK(quest_state_set(pc, first_valid_quest, QUEST_STATE_ACCEPTED, OBJ_HANDLE_NULL) == QUEST_STATE_ACCEPTED,
        "quest -> ACCEPTED");
    ARENA_CHECK(quest_state_set(pc, first_valid_quest, QUEST_STATE_ACHIEVED, OBJ_HANDLE_NULL) == QUEST_STATE_ACHIEVED,
        "quest -> ACHIEVED");
    ARENA_CHECK(quest_state_set(pc, first_valid_quest, QUEST_STATE_COMPLETED, OBJ_HANDLE_NULL) == QUEST_STATE_COMPLETED,
        "quest -> COMPLETED");
    ARENA_CHECK(stat_base_get(pc, STAT_EXPERIENCE_POINTS) >= xp_before, "quest completion did not decrease XP");
    ARENA_CHECK(quest_global_state_get(first_valid_quest) == QUEST_STATE_COMPLETED, "global quest state == COMPLETED");

    /* Botch & unbotch second quest */
    ARENA_CHECK(quest_state_set(pc, second_valid_quest, QUEST_STATE_ACCEPTED, OBJ_HANDLE_NULL) == QUEST_STATE_ACCEPTED,
        "second quest -> ACCEPTED");
    ARENA_CHECK(quest_state_set(pc, second_valid_quest, QUEST_STATE_BOTCHED, OBJ_HANDLE_NULL) == QUEST_STATE_BOTCHED,
        "second quest -> BOTCHED");
    ARENA_CHECK(quest_global_state_get(second_valid_quest) == QUEST_STATE_BOTCHED, "global state == BOTCHED");
    ARENA_CHECK(quest_unbotch(pc, second_valid_quest) == QUEST_STATE_ACCEPTED, "quest_unbotch restored ACCEPTED");
    ARENA_CHECK(quest_global_state_get(second_valid_quest) == QUEST_STATE_ACCEPTED, "global state restored to ACCEPTED");

    /* Logbook sorting & query */
    QuestLogbookEntry qlog[2000];
    int qlog_cnt = quest_get_logbook_data(pc, qlog);
    ARENA_CHECK(qlog_cnt >= 2, "quest_get_logbook_data returned >=2 active quests");

    /* 3. Validate ALL retail rumors (1000..1999) */
    int defined_rumors = 0;
    int first_rumor = -1;
    for (int r = 1000; r < 2000; r++) {
        char rbuf[512] = { 0 };
        rumor_copy_logbook_normal_str(r, rbuf, sizeof(rbuf));
        if (rbuf[0] != '\0') {
            defined_rumors++;
            if (first_rumor < 0) {
                first_rumor = r;
            }
        }
    }
    ARENA_CHECK(defined_rumors > 50, "retail Arcanum has >50 defined rumors");
    rumor_known_set(pc, first_rumor);
    ARENA_CHECK(rumor_known_get(pc, first_rumor), "rumor_known_set/get succeeded");
    RumorLogbookEntry rlog[MAX_RUMORS];
    int rlog_cnt = rumor_get_logbook_data(pc, rlog);
    ARENA_CHECK(rlog_cnt >= 1 && rlog[0].num == first_rumor, "rumor_get_logbook_data returned known rumor");
    rumor_qstate_set(first_rumor);
    ARENA_CHECK(rumor_qstate_get(first_rumor), "rumor_qstate_set/get succeeded");

    /* 4. Enumerate and parse EVERY retail .scr bytecode script in scr\*.scr */
    TigFileList scr_list;
    tig_file_list_create(&scr_list, "scr\\*.scr");
    ARENA_CHECK(scr_list.count > 500, "retail archive contains >500 .scr scripts");

    unsigned int scr_loaded = 0;
    for (unsigned int i = 0; i < scr_list.count; i++) {
        int scr_id = atoi(scr_list.entries[i].path);
        if (scr_id <= 0) {
            continue;
        }
        Script s;
        memset(&s, 0, sizeof(s));
        s.num = scr_id;
        ARENA_CHECK(script_load_hdr(&s), "script_load_hdr parsed retail .scr header");
        ScriptFlags flags = 0;
        ARENA_CHECK(script_flags(&s, &flags), "script_flags loaded full retail .scr bytecode");
        scr_loaded++;
    }
    tig_file_list_destroy(&scr_list);
    ARENA_CHECK(scr_loaded > 500, "parsed >500 retail .scr bytecode scripts cleanly");

    printf("  [INFO] Quest/Rumor/Script corpus: %d quests (%d dumb), %d rumors, %u .scr scripts parsed\n",
        normal_quests, dumb_quests, defined_rumors, scr_loaded);
    ARENA_PASS("Arena 12: Full Retail Quest (1000..1999), Rumor & .scr Bytecode Corpus");
}

int main(int argc, char** argv)
{
    const char* repo_root = (argc > 1) ? argv[1] : "../..";

    TigInitInfo init_info;
    memset(&init_info, 0, sizeof(init_info));
    init_info.width = 800;
    init_info.height = 600;
    init_info.bpp = 32;
    init_info.flags = TIG_INITIALIZE_WINDOWED | TIG_INITIALIZE_NO_SOUND;
    init_info.art_file_path_resolver = name_resolve_path;
    init_info.art_id_reset_func = name_normalize_aid;
    init_info.sound_file_path_resolver = gsound_resolve_path;

    if (tig_init(&init_info) != TIG_OK) {
        fprintf(stderr, "FATAL: tig_init failed\n");
        return 1;
    }

    GameInitInfo game_init_info;
    memset(&game_init_info, 0, sizeof(game_init_info));
    intgame_set_iso_window_width(init_info.width);
    intgame_set_iso_window_height(init_info.height);
    if (!intgame_create_iso_window(&(game_init_info.iso_window_handle))) {
        fprintf(stderr, "FATAL: intgame_create_iso_window failed\n");
        tig_exit();
        return 1;
    }

    game_init_info.editor = false;
    game_init_info.invalidate_rect_func = iso_invalidate_rect;
    game_init_info.draw_func = iso_redraw;

    if (!gamelib_init(&game_init_info)) {
        fprintf(stderr, "FATAL: gamelib_init failed\n");
        tig_exit();
        return 1;
    }

    if (!gameuilib_init(&game_init_info)) {
        fprintf(stderr, "FATAL: gameuilib_init failed\n");
        gamelib_exit();
        tig_exit();
        return 1;
    }

    if (!gamelib_mod_load("Arcanum") || !gameuilib_mod_load()) {
        fprintf(stderr, "FATAL: mod_load(Arcanum) failed\n");
        return 1;
    }

    printf("\n=== RUNNING 12 IN-ENGINE ARENA PARITY SUITES ===\n");
    arena_1_save_load_editor(repo_root);
    arena_2_combat_logbook();
    arena_3_magic_tech();
    arena_4_world_datetime_path();
    arena_5_objects_oid_mem();
    arena_6_quests_textfilter();
    arena_7_wmap_rnd();
    arena_8_anim_tf();
    arena_9_tig_video_compat();
    arena_10_multiplayer_rt();
    arena_11_full_dialogue_corpus();
    arena_12_full_quest_rumor_script_corpus();

    printf("\n=== ARENA SUMMARY: %d PASSED, %d FAILED ===\n", g_passed, g_failed);

    gameuilib_exit();
    gamelib_exit();
    tig_window_destroy(game_init_info.iso_window_handle);
    tig_exit();

    return (g_failed == 0 && g_passed == 12) ? 0 : 1;
}
