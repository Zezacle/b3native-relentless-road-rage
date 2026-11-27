/* Relentless Road Rage 1.1: in a career Road Rage, reaching the Gold takedown count changes the clock, by the
 * "Relentless Road Rage" setting:
 *   Off:                 the game's own clock, untouched.
 *   +5s / +10s / +15s / Takedown: from the takedown that earns Gold on, every takedown adds that much to the time
 *                        limit. A timer that is hidden (no time limit) is never touched.
 *   Remove Timer:        the time limit is removed and the event runs until the player's car is wrecked.
 *
 * How the game runs a Road Rage (gen/native/units):
 *   - CB3OfflineRoadRageLogic::OnWorldPrepared (0x0038C3F0) sets up the event. In the career it gives each player car
 *     the medal targets (car +0x1140: a pointer to three ints, bronze / silver / gold takedowns) and a time limit of
 *     180 s (car +0x1390 = its CB3Score +0x2D0), and one life (car +0x16B8).
 *   - CB3Score::OnTakeDown (0x001553F0) counts takedowns (car +0x1128) and raises the medal (car +0x1134:
 *     4 none, 0 bronze, 1 silver, 2 gold) as each target is reached.
 *   - CB3Score::Update (Update__8CB3ScoreFv) ends the event when the race time (car +0x10CC = CB3Score +0xC) reaches
 *     the time limit, but only while the limit is 0 or more: a negative limit means "no time limit" to the game, and
 *     the HUD timer (CB3HUDTimer::PrepareTimerObject) hides itself for it. The HUD shows limit - race time, so
 *     raising the limit by 10 adds 10 s to the clock on screen.
 *   - CB3OfflineRoadRageLogic::RaceCarKilled (0x0038C120) ends the event when the player's car is wrecked with no
 *     lives left, with the finish state for "has a medal".
 *
 * What this mod does: it notes the Road Rage logic object when OnWorldPrepared runs, and at every VBlank while that
 * logic is the game's current stage logic (*(0x0051BA88) +0x1B4) it looks at the player's car (medal targets set):
 *   - Remove Timer: medal = Gold and limit 0 or more -> limit = -1.
 *   - Add Time: the takedowns since the last VBlank are counted all event long; those made with the medal at Gold
 *     (the Gold-earning one included) each add TIME ADDED seconds, only while the limit is 0 or more.
 * Takedowns, scoring, damage and the wreck that ends the event stay the game's.
 *
 * Determinism: guest memory only, on virtual VBlanks; replays made with the mod play back exactly. */
#include "b3mod_api.h"

#include <stdint.h>
#include <stdio.h>

#define RR_WORLD_PREPARED 0x0038C3F0u /* CB3OfflineRoadRageLogic::OnWorldPrepared(this) */
#define G_GAME_STATE      0x0051BA88u /* u32: pointer to the game state; +0x1B4 = the current stage logic */
#define OFF_STAGE_LOGIC   0x1B4u
#define G_PLAYERS         0x0064D3A0u /* int: number of players */
#define PLAYER_CAR_0      (0x00522660u + 0x12AD50u)   /* player 0's car (player j: + j * 0x27D0) */

#define CAR_TARGETS       0x1140u     /* u32: medal targets (3 ints: bronze, silver, gold), 0 = none */
#define CAR_MEDAL         0x1134u     /* int: 4 none, 0 bronze, 1 silver, 2 gold */
#define CAR_TAKEDOWNS     0x1128u     /* int: takedowns this event */
#define CAR_RACE_TIME     0x10CCu     /* float: seconds since the start */
#define CAR_TIME_LIMIT    0x1390u     /* float: the time limit in seconds; negative = none (timer hidden) */
#define MEDAL_GOLD        2

/* the "relentless" setting: 0 Off, 1-3 +5 / +10 / +15 s a takedown, 4 Remove Timer */
enum { TIMER_OFF = 0, TIMER_ADD_5 = 1, TIMER_ADD_10 = 2, TIMER_ADD_15 = 3, TIMER_REMOVE = 4 };
static const int kSecondsAdded[] = {0, 5, 10, 15};

static const B3ModApi* api;
static B3ModSelf* self;
static uint32_t rr_logic;             /* the Road Rage logic object seen in OnWorldPrepared, 0 before */
static int32_t last_takedowns = -1;   /* the player's takedowns at the last VBlank; -1: not read yet this event */

static void logf_line(const char* text) {
    if (api->get_setting(self, "log") == 1) api->log(self, B3MOD_LOG_INFO, text);
}

static void world_prepared(B3ModHookCtx* ctx, const B3ModRegs* regs, B3ModResult* result, void* user) {
    (void)user;
    api->next(ctx, regs, result);
    rr_logic = (uint32_t)regs->gpr[0];
    last_takedowns = -1;              /* a new event or a restart: count from here */
}

static int road_rage_running(void) {
    uint32_t state, logic;
    if (rr_logic == 0) return 0;
    if (!api->read(self, G_GAME_STATE, &state, 4) || state == 0) return 0;
    if (!api->read(self, state + OFF_STAGE_LOGIC, &logic, 4)) return 0;
    return logic == rr_logic;
}

static void every_vblank(void* user) {
    const uint32_t car = PLAYER_CAR_0;
    int32_t players, medal, takedowns, gained;
    int mode;
    uint32_t targets;
    float limit, race_time;
    char line[96];
    (void)user;

    if (!road_rage_running()) return;
    if (!api->read(self, G_PLAYERS, &players, 4) || players != 1) return;   /* the career is one player */
    if (!api->read(self, car + CAR_TARGETS, &targets, 4) || targets == 0) return;   /* no medals here */
    if (!api->read(self, car + CAR_MEDAL, &medal, 4) || !api->read(self, car + CAR_TAKEDOWNS, &takedowns, 4) ||
        !api->read(self, car + CAR_TIME_LIMIT, &limit, 4))
        return;

    gained = last_takedowns < 0 ? 0 : takedowns - last_takedowns;
    last_takedowns = takedowns;
    mode = api->get_setting(self, "relentless");
    if (mode <= TIMER_OFF || mode > TIMER_REMOVE || medal != MEDAL_GOLD) return;
    if (limit < 0.0f) return;         /* no time limit (timer hidden): nothing to do in either mode */

    if (mode != TIMER_REMOVE) {
        int seconds = kSecondsAdded[mode];
        if (gained <= 0) return;
        limit += (float)(seconds * gained);
        if (api->write(self, car + CAR_TIME_LIMIT, &limit, 4)) {
            int left = 0;
            if (api->read(self, car + CAR_RACE_TIME, &race_time, 4) && limit > race_time) left = (int)(limit - race_time);
            snprintf(line, sizeof line, "takedown %d: +%ds, %d:%02d left", (int)takedowns, seconds * (int)gained,
                     left / 60, left % 60);
            logf_line(line);
        }
    } else {
        limit = -1.0f;
        if (api->write(self, car + CAR_TIME_LIMIT, &limit, 4)) {
            snprintf(line, sizeof line, "Gold reached: time limit removed at %d takedowns", (int)takedowns);
            logf_line(line);
        }
    }
}

B3MOD_DECLARE_VERSION()

B3MOD_EXPORT int b3mod_main(const B3ModApi* a, B3ModSelf* s) {
    static const char* const timer_values[] = {"Off", "+5s / Takedown", "+10s / Takedown", "+15s / Takedown",
                                               "Remove Timer"};
    B3ModSetting timer = {sizeof(B3ModSetting), B3MOD_SETTING_CHOICE, "relentless", "Relentless Road Rage",
                          "After scoring Gold in World Tour Road Rage events, either add time per Takedown or remove "
                          "the clock entirely.", timer_values, 5, TIMER_OFF};
    B3ModSetting log = {sizeof(B3ModSetting), B3MOD_SETTING_TOGGLE, "log", "Debug Mode",
                        "Writes a line to the game's log each time the mod changes the clock.", 0, 0, 0};
    api = a;
    self = s;
    if (!api->has_function(self, RR_WORLD_PREPARED)) {
        api->log(self, B3MOD_LOG_ERROR, "CB3OfflineRoadRageLogic::OnWorldPrepared is not native in this port version");
        return 1;
    }
    if (!api->add_setting(self, &timer)) return 2;
    if (!api->add_setting(self, &log)) return 4;
    if (!api->wrap(self, RR_WORLD_PREPARED, world_prepared, 0)) return 5;
    if (!api->on_vblank(self, every_vblank, 0)) return 6;
    return 0;
}
