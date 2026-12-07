/* rr_noclip.c - No-clip movement, status reporting and menu integration. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

#include "rr_noclip.h"
#include "rr_game.h"
#include "rr_mem.h"
#include "menu_bridge.h"
#include "robrun_offsets.h"
#include "robrun_sdk_offsets.h"

#ifndef PL
#define PL(p) (((uint64_t)(p)) >= 0x10000ULL && ((uint64_t)(p)) <= 0x00007FFFFFFEFFFFULL)
#endif

#ifndef RR_OFF_BATTLE_CAM_MODEL
#define RR_OFF_BATTLE_CAM_MODEL 0x358u
#endif

#ifndef RR_OFF_CHAR_TRANSFORM
#define RR_OFF_CHAR_TRANSFORM 0x58u
#endif

/* TransformModel._x/_y/_z sono IPrimitiveData<float>: il campo e' un puntatore,
 * il valore float sta a +0x18 dal puntatore. */
#ifndef RR_OFF_CTM_X
#define RR_OFF_CTM_X 0x10u
#endif

#ifndef RR_OFF_CTM_Y
#define RR_OFF_CTM_Y 0x18u
#endif

#ifndef RR_OFF_CTM_Z
#define RR_OFF_CTM_Z 0x20u
#endif

#ifndef RR_OFF_PRIM_VALUE
#define RR_OFF_PRIM_VALUE 0x18u
#endif

#ifndef RR_OFF_CAM_FWD
#define RR_OFF_CAM_FWD 0x3Cu
#endif

#ifndef RR_OFF_CAM_RIGHT
#define RR_OFF_CAM_RIGHT 0x48u
#endif

#ifndef RR_OFF_CAM_UP
#define RR_OFF_CAM_UP 0x54u
#endif

/* Limite di passo per tick. */
#define RR_NOCLIP_MAX_STEP 2.0f

/* Finestra in cui, dopo il rilascio, continuiamo a riaffermare la posizione. */
#define RR_NOCLIP_SETTLE_S 1.0

/* Sotto questa distanza la posizione in memoria e' la nostra: il gioco l'ha
 * accettata. Sopra, il gioco ci ha spostati e adottiamo il suo movimento. */
#define RR_NOCLIP_ACCEPT_M 0.05f
#define RR_NOCLIP_ADOPT_M  0.50f

/* Quanti tick consecutivi "fermi" servono per chiudere il settle. */
#define RR_NOCLIP_QUIET_TICKS 6

/* Differenza minima perche' valga la pena riscrivere. */
#define RR_NOCLIP_WRITE_EPS 0.0005f

/* TTL delle cache (ms). */
#define RR_NOCLIP_ID_TTL  250
#define RR_NOCLIP_CAM_TTL 500

extern uint32_t g_rr_pid;

typedef struct {
    bool enabled;
    bool working;
    bool hold_mode;
    bool release_hold;
    double release_until;
    float speed;
    float fast_mult;
    bool prev_f6;
    int last_sync_cfg;
    bool has_anchor;
    RR_V3 anchor_pos;
    RR_V3 release_pos;
    RR_V3 last_written;
    int settle_ok;
    char status[96];
    LARGE_INTEGER prev_counter;
    LARGE_INTEGER freq;
    bool has_timer;
} RR_NoclipCtx;

static RR_NoclipCtx g_nc = {
    .enabled = false,
    .working = false,
    .hold_mode = false,
    .release_hold = false,
    .release_until = 0.0,
    .speed = 6.0f,
    .fast_mult = 2.0f,
    .prev_f6 = false,
    .last_sync_cfg = -1,
    .has_anchor = false,
    .anchor_pos = { 0.0f, 0.0f, 0.0f },
    .release_pos = { 0.0f, 0.0f, 0.0f },
    .last_written = { 0.0f, 0.0f, 0.0f },
    .settle_ok = 0,
    .status = "No clip off",
    .prev_counter = { 0 },
    .freq = { 0 },
    .has_timer = false
};

static CRITICAL_SECTION g_nc_lock;
static bool g_nc_lock_init = false;

static void nc_ensure_lock(void) {
    if (!g_nc_lock_init) {
        InitializeCriticalSection(&g_nc_lock);
        g_nc_lock_init = true;
    }
}

/* Diagnostica su %TEMP%\noclip_debug.txt, indipendente da rr_diag. */
static void nc_log(const char* fmt, ...) {
    char path[MAX_PATH];
    DWORD n = GetTempPathA(MAX_PATH, path);
    if (!n || n >= MAX_PATH) return;
    if (strcat_s(path, MAX_PATH, "noclip_debug.txt") != 0) return;
    FILE* f = NULL;
    if (fopen_s(&f, path, "a") != 0 || !f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "%02d:%02d:%02d ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void nc_set_status(bool working, const char* text) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    g_nc.working = working;
    if (text) {
        strncpy(g_nc.status, text, sizeof(g_nc.status) - 1);
        g_nc.status[sizeof(g_nc.status) - 1] = '\0';
    }
    LeaveCriticalSection(&g_nc_lock);
}

static RR_V3 nc_add(RR_V3 a, RR_V3 b) {
    RR_V3 r = { a.x + b.x, a.y + b.y, a.z + b.z };
    return r;
}

static RR_V3 nc_scale(RR_V3 v, float s) {
    RR_V3 r = { v.x * s, v.y * s, v.z * s };
    return r;
}

static float nc_dist(RR_V3 a, RR_V3 b) {
    float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return sqrtf(x * x + y * y + z * z);
}

static bool v3_finite(RR_V3 v) {
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static bool v3_sane_world(RR_V3 v) {
    return v3_finite(v) &&
           fabsf(v.x) <= 500000.0f &&
           fabsf(v.y) <= 500000.0f &&
           fabsf(v.z) <= 500000.0f;
}

static bool v3_normalize_safe(RR_V3 v, RR_V3 fallback, RR_V3* out) {
    if (!out) return false;
    float len = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len > 1e-6f && isfinite(len)) {
        out->x = v.x / len;
        out->y = v.y / len;
        out->z = v.z / len;
        return true;
    }
    *out = fallback;
    return false;
}

static bool game_is_focused(void) {
    HWND fg = GetForegroundWindow();
    if (!fg || !g_rr_pid) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return (g_rr_pid != 0 && pid == g_rr_pid);
}

static float compute_dt(void) {
    if (!g_nc.has_timer) {
        g_nc.has_timer = QueryPerformanceFrequency(&g_nc.freq) != FALSE && g_nc.freq.QuadPart != 0;
        QueryPerformanceCounter(&g_nc.prev_counter);
        return 0.016f;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double elapsed = (double)(now.QuadPart - g_nc.prev_counter.QuadPart) / (double)g_nc.freq.QuadPart;
    g_nc.prev_counter = now;
    if (elapsed <= 0.0) return 0.001f;
    if (elapsed > 0.05) return 0.05f;
    return (float)elapsed;
}

static double qpc_seconds(void) {
    LARGE_INTEGER now, freq;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart == 0) return 0.0;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
}

/* BattleModel: prima il getter pubblico, poi la catena documentata
 * BattleEntitiesUpdater+0x70 -> BattleModel. */
static uint64_t nc_battle_model(void) {
    uint64_t b = game_battle_model();
    if (PL(b)) return b;
    uint64_t battle = 0, updater = 0;
    if (!game_skin_roots(&battle, &updater) || !PL(updater)) return 0;
    uint64_t model = 0;
    if (!rr_read(updater + 0x70, &model, sizeof(model)) || !PL(model)) return 0;
    return model;
}

/* Puntatore camera, con cache: la scansione di game_entry_probe e' la parte
 * costosa, i tre vettori li rileggiamo comunque ad ogni tick. */
static uint64_t g_nc_cam_ptr = 0;
static DWORD g_nc_cam_at = 0;

static uint64_t nc_camera_ptr(uint64_t battle_model) {
    DWORD now = GetTickCount();
    if (PL(g_nc_cam_ptr) && (DWORD)(now - g_nc_cam_at) < RR_NOCLIP_CAM_TTL) {
        return g_nc_cam_ptr;
    }
    uint64_t cam = 0;
    if (game_entry_probe(NULL, NULL, &cam) && PL(cam)) {
        g_nc_cam_ptr = cam;
        g_nc_cam_at = now;
        return cam;
    }
    if (PL(battle_model) &&
        rr_read(battle_model + RR_OFF_BATTLE_CAM_MODEL, &cam, sizeof(cam)) && PL(cam)) {
        g_nc_cam_ptr = cam;
        g_nc_cam_at = now;
        return cam;
    }
    g_nc_cam_ptr = 0;
    return 0;
}

static int nc_read_camera(RR_CAMERA* cam, uint64_t battle_model) {
    memset(cam, 0, sizeof(*cam));
    uint64_t camera = nc_camera_ptr(battle_model);
    if (!PL(camera)) return 0;
    RR_V3 fwd, right, up;
    if (!rr_read(camera + RR_OFF_CAM_FWD, &fwd, sizeof(fwd)) ||
        !rr_read(camera + RR_OFF_CAM_RIGHT, &right, sizeof(right)) ||
        !rr_read(camera + RR_OFF_CAM_UP, &up, sizeof(up))) {
        g_nc_cam_ptr = 0;
        return 0;
    }
    if (!v3_finite(fwd) || !v3_finite(right) || !v3_finite(up)) {
        g_nc_cam_ptr = 0;
        return 0;
    }
    cam->fwd = fwd;
    cam->right = right;
    cam->up = up;
    cam->fov = 60.0f;
    cam->valid = 1;
    return 1;
}

/* I tre campi sono puntatori a IPrimitiveData<float>. */
static int nc_prim_ptrs(uint64_t ctm, uint64_t* px, uint64_t* py, uint64_t* pz) {
    if (!rr_read(ctm + RR_OFF_CTM_X, px, sizeof(*px)) || !PL(*px)) return 0;
    if (!rr_read(ctm + RR_OFF_CTM_Y, py, sizeof(*py)) || !PL(*py)) return 0;
    if (!rr_read(ctm + RR_OFF_CTM_Z, pz, sizeof(*pz)) || !PL(*pz)) return 0;
    return 1;
}

static int nc_prim_read(uint64_t px, uint64_t py, uint64_t pz, RR_V3* out) {
    if (!rr_read(px + RR_OFF_PRIM_VALUE, &out->x, sizeof(float))) return 0;
    if (!rr_read(py + RR_OFF_PRIM_VALUE, &out->y, sizeof(float))) return 0;
    if (!rr_read(pz + RR_OFF_PRIM_VALUE, &out->z, sizeof(float))) return 0;
    return 1;
}

/* Scrive solo gli assi che differiscono dalla memoria: niente spam di scritture
 * identiche, che e' la principale fonte di scatti. */
static int nc_prim_write(uint64_t px, uint64_t py, uint64_t pz, RR_V3 pos, RR_V3 mem) {
    if (fabsf(pos.x - mem.x) > RR_NOCLIP_WRITE_EPS) {
        if (!rr_write(px + RR_OFF_PRIM_VALUE, &pos.x, sizeof(float))) return 0;
    }
    if (fabsf(pos.y - mem.y) > RR_NOCLIP_WRITE_EPS) {
        if (!rr_write(py + RR_OFF_PRIM_VALUE, &pos.y, sizeof(float))) return 0;
    }
    if (fabsf(pos.z - mem.z) > RR_NOCLIP_WRITE_EPS) {
        if (!rr_write(pz + RR_OFF_PRIM_VALUE, &pos.z, sizeof(float))) return 0;
    }
    return 1;
}

static void sync_from_config(void) {
    BR_Config* cfg = br_get();
    if (!cfg) return;

    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
#ifdef RR_HAS_NOCLIP_CFG
    if (g_nc.hold_mode) {
        if (cfg->noclip_speed > 0) {
            g_nc.speed = (float)cfg->noclip_speed;
        }
        LeaveCriticalSection(&g_nc_lock);
        return;
    }
    int cfg_on = cfg->noclip_on ? 1 : 0;
    if (g_nc.last_sync_cfg != cfg_on) {
        g_nc.last_sync_cfg = cfg_on;
        g_nc.enabled = cfg_on != 0;
        if (!cfg_on) {
            g_nc.has_anchor = false;
        }
    }
    if (cfg->noclip_speed > 0) {
        g_nc.speed = (float)cfg->noclip_speed;
    }
#else
    (void)cfg;
#endif
    LeaveCriticalSection(&g_nc_lock);
}

/* Helper per liste IL2CPP (items a +0x10, count a +0x18). */
static bool read_il2cpp_list(uint64_t list_ptr, uint64_t* out_items, int32_t* out_count) {
    if (!PL(list_ptr) || !out_items || !out_count) return false;
    uint64_t items = 0;
    int32_t count = 0;
    if (!rr_read(list_ptr + 0x10u, &items, sizeof(items)) ||
        !rr_read(list_ptr + 0x18u, &count, sizeof(count))) {
        return false;
    }
    if (!PL(items) || count <= 0 || count > 4096) return false;
    *out_items = items;
    *out_count = count;
    return true;
}

/* Se il carattere e' in un veicolo, ne risolve il TransformModel. */
static bool resolve_active_vehicle_transform(uint64_t local_char_model, uint64_t battle_model, uint64_t* out_veh_tm) {
    if (!out_veh_tm) return false;
    *out_veh_tm = 0;

    if (!PL(local_char_model) || !PL(battle_model)) return false;

    uint64_t in_veh = 0;
    if (!rr_read(local_char_model + RR_OFF_CHAR_INVEH, &in_veh, sizeof(in_veh)) || !PL(in_veh)) {
        return false;
    }

    uint64_t target_entity_id = 0;
    int32_t veh_type = 0;
    if (!rr_read(in_veh + RR_OFF_INVEH_ID, &target_entity_id, sizeof(target_entity_id)) ||
        target_entity_id == 0) {
        return false;
    }
    (void)rr_read(in_veh + RR_OFF_INVEH_TYPE, &veh_type, sizeof(veh_type));

    uint64_t battle_entities = 0;
    uint64_t wem = 0;
    if (!rr_read(battle_model + RR_OFF_BATTLE_ENTITIES, &battle_entities, sizeof(battle_entities)) || !PL(battle_entities)) {
        return false;
    }
    if (!rr_read(battle_entities + RR_OFF_BATTLE_WORLD, &wem, sizeof(wem)) || !PL(wem)) {
        return false;
    }

    /* 1. Auto (_cars -> CarModel -> Id, Transform) */
    uint64_t cars_list = 0, items = 0;
    int32_t count = 0;
    if (rr_read(wem + RR_OFF_WEM_CARS, &cars_list, sizeof(cars_list)) &&
        read_il2cpp_list(cars_list, &items, &count)) {
        for (int32_t i = 0; i < count; ++i) {
            uint64_t car = 0, car_id = 0, tm = 0;
            if (!rr_read(items + 0x20u + (uint64_t)i * 8u, &car, sizeof(car)) || !PL(car)) continue;
            if (!rr_read(car + RR_OFF_CAR_ID, &car_id, sizeof(car_id)) || car_id != target_entity_id) continue;
            if (rr_read(car + RR_OFF_CAR_TRANSFORM, &tm, sizeof(tm)) && PL(tm)) {
                *out_veh_tm = tm;
                return true;
            }
        }
    }

    /* 2. Elicotteri (_helicopters -> HelicopterModel -> Id, Transform) */
    uint64_t helis_list = 0;
    if (rr_read(wem + RR_OFF_WEM_HELICOPTERS, &helis_list, sizeof(helis_list)) &&
        read_il2cpp_list(helis_list, &items, &count)) {
        for (int32_t i = 0; i < count; ++i) {
            uint64_t heli = 0, heli_id = 0, tm = 0;
            if (!rr_read(items + 0x20u + (uint64_t)i * 8u, &heli, sizeof(heli)) || !PL(heli)) continue;
            if (!rr_read(heli + RR_OFF_HELI_ID, &heli_id, sizeof(heli_id)) || heli_id != target_entity_id) continue;
            if (rr_read(heli + RR_OFF_HELI_TRANSFORM, &tm, sizeof(tm)) && PL(tm)) {
                *out_veh_tm = tm;
                return true;
            }
        }
    }

    return false;
}

/* Aggiorna la posizione del ReplicatedTransform. */
static void sync_replicated_transform_pos(uint64_t local_char_model, RR_V3 pos) {
    if (!PL(local_char_model) || !v3_sane_world(pos)) return;
    uint64_t repl_tm = 0;
    if (!rr_read(local_char_model + RR_OFF_CHAR_REPL_TRANSFORM, &repl_tm, sizeof(repl_tm)) || !PL(repl_tm)) {
        return;
    }
    RR_V3 cur_pos = { 0.0f, 0.0f, 0.0f };
    if (!rr_read(repl_tm + RR_OFF_RTRANSFORM_POS, &cur_pos, sizeof(cur_pos)) || !v3_sane_world(cur_pos)) {
        return;
    }
    (void)rr_write(repl_tm + RR_OFF_RTRANSFORM_POS, &pos, sizeof(pos));
}

/* Aggiorna la posizione del TransformModel del veicolo attivo. */
static void sync_vehicle_transform_pos(uint64_t veh_tm, RR_V3 pos) {
    if (!PL(veh_tm) || !v3_sane_world(pos)) return;
    double dx = (double)pos.x;
    double dy = (double)pos.y;
    double dz = (double)pos.z;
    double cur_x = 0.0, cur_y = 0.0, cur_z = 0.0;
    if (rr_read(veh_tm + RR_OFF_TRANSFORM_X, &cur_x, sizeof(cur_x)) &&
        rr_read(veh_tm + RR_OFF_TRANSFORM_Y, &cur_y, sizeof(cur_y)) &&
        rr_read(veh_tm + RR_OFF_TRANSFORM_Z, &cur_z, sizeof(cur_z)) &&
        isfinite(cur_x) && isfinite(cur_y) && isfinite(cur_z) &&
        fabs(cur_x) <= 500000.0 && fabs(cur_y) <= 500000.0 && fabs(cur_z) <= 500000.0) {
        (void)rr_write(veh_tm + RR_OFF_TRANSFORM_X, &dx, sizeof(dx));
        (void)rr_write(veh_tm + RR_OFF_TRANSFORM_Y, &dy, sizeof(dy));
        (void)rr_write(veh_tm + RR_OFF_TRANSFORM_Z, &dz, sizeof(dz));
    }
}

void rr_noclip_set_enabled(bool enabled) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    g_nc.enabled = enabled;
    g_nc.last_sync_cfg = enabled ? 1 : 0;
    g_nc.settle_ok = 0;
    g_nc.release_hold = false;
    if (!enabled) {
        g_nc.has_anchor = false;
    }
    LeaveCriticalSection(&g_nc_lock);

    BR_Config* cfg = br_get();
#ifdef RR_HAS_NOCLIP_CFG
    if (cfg) cfg->noclip_on = enabled ? 1 : 0;
#else
    (void)cfg;
#endif

    if (!enabled) {
        nc_set_status(false, "No clip off");
    }
}

bool rr_noclip_is_enabled(void) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    bool en = g_nc.enabled;
    LeaveCriticalSection(&g_nc_lock);
    return en;
}

bool rr_noclip_is_working(void) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    bool w = g_nc.working;
    LeaveCriticalSection(&g_nc_lock);
    return w;
}

void rr_noclip_get_status(char* out, size_t n) {
    if (!out || n == 0) return;
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    strncpy(out, g_nc.status, n - 1);
    out[n - 1] = '\0';
    LeaveCriticalSection(&g_nc_lock);
}

void rr_noclip_set_speed(float speed, float fast_mult) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    if (speed > 0.0f && isfinite(speed)) g_nc.speed = speed;
    if (fast_mult > 0.0f && isfinite(fast_mult)) g_nc.fast_mult = fast_mult;
    LeaveCriticalSection(&g_nc_lock);
}

void rr_noclip_set_hold(bool on) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    g_nc.hold_mode = true;
    if (on) {
        g_nc.enabled = true;
        g_nc.release_hold = false;
        g_nc.settle_ok = 0;
        g_nc.has_anchor = false;
    } else {
        if (g_nc.enabled && g_nc.has_anchor) {
            /* Rilascio: riaffermiamo l'ultima posizione per un attimo, ma
             * adottando il movimento del giocatore invece di inchiodarlo. */
            g_nc.release_pos = g_nc.anchor_pos;
            g_nc.last_written = g_nc.anchor_pos;
            g_nc.release_until = qpc_seconds() + RR_NOCLIP_SETTLE_S;
            g_nc.release_hold = true;
            g_nc.settle_ok = 0;
        }
        g_nc.enabled = false;
        g_nc.has_anchor = false;
    }
    LeaveCriticalSection(&g_nc_lock);
}

static int nc_settling(void) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    int s = g_nc.release_hold ? 1 : 0;
    LeaveCriticalSection(&g_nc_lock);
    return s;
}

static void nc_end_settle(const char* text) {
    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    g_nc.release_hold = false;
    g_nc.has_anchor = false;
    g_nc.settle_ok = 0;
    LeaveCriticalSection(&g_nc_lock);
    if (text) nc_set_status(false, text);
}

void rr_noclip_tick(uint64_t local_char_model, const RR_CAMERA* cam, uint64_t battle_model) {
    float dt = compute_dt();
    sync_from_config();

    bool focused = game_is_focused();
    bool f6_down = focused && ((GetAsyncKeyState(VK_F6) & 0x8000) != 0);
    if (f6_down && !g_nc.prev_f6) {
        rr_noclip_set_enabled(!rr_noclip_is_enabled());
    }
    g_nc.prev_f6 = f6_down;

    nc_ensure_lock();
    EnterCriticalSection(&g_nc_lock);
    bool releasing = g_nc.release_hold;
    bool enabled = g_nc.enabled;
    RR_V3 rel_pos = g_nc.release_pos;
    RR_V3 rel_last = g_nc.last_written;
    double rel_until = g_nc.release_until;
    int settle_ok = g_nc.settle_ok;
    LeaveCriticalSection(&g_nc_lock);

    if (!enabled && !releasing) {
        nc_set_status(false, "No clip off");
        return;
    }

    if (!rr_drv_ready() || !g_rr_pid) {
        nc_set_status(false, "No clip not work (driver/game)");
        return;
    }

    if (!PL(local_char_model)) {
        nc_set_status(false, "No clip not work (no local player)");
        return;
    }

    uint64_t ctm = 0;
    if (!rr_read(local_char_model + RR_OFF_CHAR_TRANSFORM, &ctm, sizeof(ctm)) || !PL(ctm)) {
        nc_set_status(false, "No clip not work (no transform)");
        return;
    }

    uint64_t px = 0, py = 0, pz = 0;
    if (!nc_prim_ptrs(ctm, &px, &py, &pz)) {
        nc_set_status(false, "No clip not work (no prim)");
        return;
    }

    RR_V3 mem_pos = { 0.0f, 0.0f, 0.0f };
    if (!nc_prim_read(px, py, pz, &mem_pos) || !v3_sane_world(mem_pos)) {
        nc_set_status(false, "No clip not work (bad pos)");
        return;
    }

    RR_V3 pos = mem_pos;

    if (releasing) {
        float moved = nc_dist(mem_pos, rel_last);

        if (moved < RR_NOCLIP_ADOPT_M) {
            /* Movimento del giocatore: lo adottiamo invece di contrastarlo. */
            RR_V3 delta = { mem_pos.x - rel_last.x, mem_pos.y - rel_last.y, mem_pos.z - rel_last.z };
            rel_pos = nc_add(rel_pos, delta);
        }
        pos = rel_pos;

        if (moved < RR_NOCLIP_ACCEPT_M) {
            settle_ok += 1;
        } else {
            settle_ok = 0;
        }

        if (qpc_seconds() > rel_until || settle_ok >= RR_NOCLIP_QUIET_TICKS) {
            if (!nc_prim_write(px, py, pz, pos, mem_pos)) {
                nc_set_status(false, "No clip not work (write failed)");
                return;
            }
            sync_replicated_transform_pos(local_char_model, pos);
            uint64_t veh_tm = 0;
            if (resolve_active_vehicle_transform(local_char_model, battle_model, &veh_tm)) {
                sync_vehicle_transform_pos(veh_tm, pos);
            }
            nc_end_settle("No clip off");
            return;
        }

        nc_ensure_lock();
        EnterCriticalSection(&g_nc_lock);
        g_nc.release_pos = pos;
        g_nc.last_written = pos;
        g_nc.settle_ok = settle_ok;
        LeaveCriticalSection(&g_nc_lock);
    } else {
        nc_ensure_lock();
        EnterCriticalSection(&g_nc_lock);
        if (!g_nc.has_anchor) {
            g_nc.anchor_pos = mem_pos;
            g_nc.has_anchor = true;
        }
        pos = g_nc.anchor_pos;
        float base_speed = g_nc.speed;
        float fast_mult = g_nc.fast_mult;
        LeaveCriticalSection(&g_nc_lock);

        RR_V3 fwd_fb = { 0.0f, 0.0f, 1.0f };
        RR_V3 right_fb = { 1.0f, 0.0f, 0.0f };
        RR_V3 up_fb = { 0.0f, 1.0f, 0.0f };
        RR_V3 fwd = fwd_fb;
        RR_V3 right = right_fb;
        RR_V3 up = up_fb;
        bool got_dir = false;

        RR_CAMERA local_cam;
        const RR_CAMERA* use_cam = cam;
        if (!use_cam || !use_cam->valid) {
            if (nc_read_camera(&local_cam, battle_model)) use_cam = &local_cam;
        }

        if (use_cam && use_cam->valid) {
            bool ok_f = v3_normalize_safe(use_cam->fwd, fwd_fb, &fwd);
            bool ok_r = v3_normalize_safe(use_cam->right, right_fb, &right);
            bool ok_u = v3_normalize_safe(use_cam->up, up_fb, &up);
            got_dir = (ok_f && ok_r && ok_u);
        }

        RR_V3 move = { 0.0f, 0.0f, 0.0f };
        if (got_dir) {
            if (GetAsyncKeyState('W') & 0x8000)        move = nc_add(move, fwd);
            if (GetAsyncKeyState('S') & 0x8000)        move = nc_add(move, nc_scale(fwd, -1.0f));
            if (GetAsyncKeyState('D') & 0x8000)        move = nc_add(move, right);
            if (GetAsyncKeyState('A') & 0x8000)        move = nc_add(move, nc_scale(right, -1.0f));
            if (GetAsyncKeyState(VK_SPACE) & 0x8000)   move = nc_add(move, up);
            if (GetAsyncKeyState(VK_CONTROL) & 0x8000) move = nc_add(move, nc_scale(up, -1.0f));
        }

        RR_V3 move_dir = { 0.0f, 0.0f, 0.0f };
        if (v3_normalize_safe(move, move_dir, &move_dir)) {
            float spd = base_speed;
            if (focused && (GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
                spd *= fast_mult;
            }
            float step = spd * dt;
            if (step > RR_NOCLIP_MAX_STEP) step = RR_NOCLIP_MAX_STEP;
            RR_V3 next_pos = nc_add(pos, nc_scale(move_dir, step));
            if (v3_sane_world(next_pos)) pos = next_pos;
        }

        nc_ensure_lock();
        EnterCriticalSection(&g_nc_lock);
        g_nc.anchor_pos = pos;
        g_nc.last_written = pos;
        g_nc.has_anchor = true;
        LeaveCriticalSection(&g_nc_lock);
    }

    if (!nc_prim_write(px, py, pz, pos, mem_pos)) {
        nc_set_status(false, "No clip not work (write failed)");
        return;
    }

    sync_replicated_transform_pos(local_char_model, pos);

    uint64_t veh_tm = 0;
    if (resolve_active_vehicle_transform(local_char_model, battle_model, &veh_tm)) {
        sync_vehicle_transform_pos(veh_tm, pos);
    }

    nc_set_status(true, releasing ? "No clip settle" : "No clip work");
}

/* ---------------------------------------------------------------------------
 * Worker del bind: thread proprio, nessuna dipendenza dal renderer.
 * ------------------------------------------------------------------------- */

static volatile LONG g_nc_started = 0;
static volatile LONG g_nc_quit = 0;

static uint64_t g_nc_lp = 0;
static uint64_t g_nc_bm = 0;
static DWORD g_nc_ids_at = 0;

static void nc_refresh_ids(void) {
    DWORD now = GetTickCount();
    if (PL(g_nc_lp) && (DWORD)(now - g_nc_ids_at) < RR_NOCLIP_ID_TTL) return;
    g_nc_lp = rr_local_player();
    g_nc_bm = nc_battle_model();
    g_nc_ids_at = now;
}

static DWORD WINAPI nc_worker(LPVOID p) {
    (void)p;

    for (int i = 0; i < 600; ++i) {
        if (br_get() && rr_drv_ready()) break;
        Sleep(50);
    }

    nc_log("worker avviato");

    DWORD last_diag = 0;
    int first_fly = 1;

    for (;;) {
        if (InterlockedCompareExchange(&g_nc_quit, 0, 0)) break;

        BR_Config* cfg = br_get();
        if (!cfg) {
            Sleep(50);
            continue;
        }

        int held = (GetAsyncKeyState(cfg->noclip_key) & 0x8000) != 0;
        int focused = game_is_focused() ? 1 : 0;
        int ready = cfg->noclip_on && !cfg->menu_open && focused;
        int settling = nc_settling();

        if (held && ready) {
            rr_noclip_set_hold(true);
        } else {
            rr_noclip_set_hold(false);
        }

        if ((held && ready) || settling) {
            nc_refresh_ids();
            if (PL(g_nc_lp)) {
                RR_CAMERA cam;
                int cam_ok = nc_read_camera(&cam, g_nc_bm);
                rr_noclip_set_speed((float)cfg->noclip_speed, 2.0f);
                rr_noclip_tick(g_nc_lp, cam_ok ? &cam : NULL, g_nc_bm);
                if (held && first_fly) {
                    first_fly = 0;
                    nc_log("primo volo: lp=%llX bm=%llX cam=%d",
                           (unsigned long long)g_nc_lp,
                           (unsigned long long)g_nc_bm, cam_ok);
                }
            }
        }

        DWORD now = GetTickCount();
        if (now - last_diag >= 1000) {
            last_diag = now;
            char st[96];
            rr_noclip_get_status(st, sizeof(st));
            nc_log("on=%d menu=%d focus=%d key=0x%X held=%d drv=%d pid=%lu lp=%llX bm=%llX en=%d wk=%d st=%s",
                   cfg->noclip_on, cfg->menu_open, focused, cfg->noclip_key, held,
                   rr_drv_ready() ? 1 : 0, (unsigned long)g_rr_pid,
                   (unsigned long long)g_nc_lp, (unsigned long long)g_nc_bm,
                   rr_noclip_is_enabled() ? 1 : 0,
                   rr_noclip_is_working() ? 1 : 0, st);
        }

        Sleep(held ? 8 : (settling ? 12 : 20));
    }

    nc_log("worker terminato");
    return 0;
}

void rr_noclip_start(void) {
    if (InterlockedCompareExchange(&g_nc_started, 1, 0) != 0) return;
    nc_ensure_lock();
    InterlockedExchange(&g_nc_quit, 0);
    HANDLE thread = CreateThread(NULL, 0, nc_worker, NULL, 0, NULL);
    if (thread) CloseHandle(thread);
    nc_log("start richiesto");
}

static void __cdecl nc_crt_init(void) {
    rr_noclip_start();
}

#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) static void (__cdecl* nc_crt_init_ptr)(void) = nc_crt_init;