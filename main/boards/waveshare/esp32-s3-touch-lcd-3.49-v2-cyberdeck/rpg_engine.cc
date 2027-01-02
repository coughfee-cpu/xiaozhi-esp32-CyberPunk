#include "rpg_engine.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "rpg_index.h"

namespace rpg {

namespace {

constexpr int Dt(int per_s) { return static_cast<int>(static_cast<int64_t>(per_s) * kStepMs / 1000); }
inline int Dec(int v) { return v > kStepMs ? v - kStepMs : 0; }
constexpr int Sign(Facing f) { return f == Facing::kLeft ? -1 : 1; }

int FindHuntN(const v2::MapZoneDef& z) {
    for (int n = 1; n <= 4; n++) {
        if (v2::HuntMap(z.region_id, n) == &z) return n;
    }
    return 0;
}

int IndexOf(const v2::MapZoneDef* z) { return z == nullptr ? -1 : static_cast<int>(z - v2::kZoneDefs); }

}  // namespace

// ================================================================== free helpers

EquipWhy CanEquipWhy(const PlayerState& p, v2::ItemId item) {
    if (!v2::ItemValid(item)) return EquipWhy::kInvalid;
    if (!v2::IsWeapon(item.cls)) return EquipWhy::kOk;  // consumables: used, always allowed
    if (p.tier == 0 || p.cls == PlayerClass::kNovice) {
        return v2::RarityOfNum(item.num) == v2::Rarity::kCommon ? EquipWhy::kOk : EquipWhy::kNoviceRarity;
    }
    return ClassForWeapon(item.cls) == p.cls ? EquipWhy::kOk : EquipWhy::kWrongClass;
}

EquipWhy EquipLockWhy(const PlayerState& p, v2::ItemId item) {
    const EquipWhy why = CanEquipWhy(p, item);
    if (why != EquipWhy::kOk) return why;
    switch (progress::WeaponLockOf(p.level, p.tier, item)) {
        case progress::WeaponLock::kJobTier: return EquipWhy::kJobTier;
        case progress::WeaponLock::kLevel: return EquipWhy::kLevel;
        default: return EquipWhy::kOk;
    }
}

const char* EquipWhyText(EquipWhy why) {
    switch (why) {
        case EquipWhy::kOk: return "ok";
        case EquipWhy::kInvalid: return "not an item";
        case EquipWhy::kNoviceRarity: return "Novices can only use Common weapons (advance at Lv 10)";
        case EquipWhy::kWrongClass: return "another class's weapon";
        case EquipWhy::kLevel: return "level too low for this weapon";
        case EquipWhy::kJobTier: return "needs a higher job tier";
    }
    return "?";
}

const char* AdvanceWhyText(AdvanceWhy why) {
    switch (why) {
        case AdvanceWhy::kOk: return "ok";
        case AdvanceWhy::kMaxTier: return "top tier reached";
        case AdvanceWhy::kLevel: return "level too low";
        case AdvanceWhy::kNeedClass: return "pick a class";
        case AdvanceWhy::kNotHub: return "talk to the Class Trainer in Neon Crossroads";
        case AdvanceWhy::kNotSafe: return "advance in a safe zone (hub or camp)";
        case AdvanceWhy::kBadClass: return "stay in your class";
        case AdvanceWhy::kCombat: return "not during a fight";
        case AdvanceWhy::kQuest: return "finish the class quest first";
        case AdvanceWhy::kStats: return "raise your class stats (STATS tab)";
    }
    return "?";
}

// PR #72: weapon art points up-right (45 degrees up); +45 levels a gun / bow.
constexpr int kRangedLevelDeg = 45;

HeroRenderDesc GetHeroRenderDesc(const PlayerState& p) {
    HeroRenderDesc d;
    // A class look needs tier >= 1 AND level >= 10 (a save with a class byte
    // below Lv 10 still draws the Novice, h_novice.bin).
    d.novice_look = index::NoviceLook(p.cls, p.tier, p.level);
    const PlayerClass cls = d.novice_look ? PlayerClass::kNovice : p.cls;
    const int tier = d.novice_look ? 0 : std::clamp<int>(p.tier, 0, kJobTiers - 1);
    index::HeroSpritePath(cls, tier, p.level, d.hero_sprite_path, sizeof(d.hero_sprite_path));
    d.facing_left = p.facing == Facing::kLeft;
    const v2::ItemId w = v2::ItemFromKey(p.weapon);
    d.armed = p.weapon != kNoItem && v2::ItemValid(w) && v2::IsWeapon(w.cls);
    d.attacking = p.attack_ms > 0;
    d.walk_frame = p.walking && !p.airborne ? static_cast<uint8_t>(1 + (p.tick_ms / 120) % 4) : 0;
    d.walk_step = d.walk_frame > 0 ? static_cast<uint8_t>(d.walk_frame - 1) : 0;
    if (p.hurt) {
        d.hero_act = index::HeroAct::kHurt;
    } else if (d.attacking) {
        d.hero_act = p.attack_ms > kAttackAnimMs / 2 ? index::HeroAct::kAttackWindup : index::HeroAct::kAttackStrike;
    } else if (d.walk_frame > 0 || p.climbing) {
        d.hero_act = index::HeroAct::kWalk;
        if (p.climbing) d.walk_step = static_cast<uint8_t>((p.tick_ms / 160) % 4);
    }
    const ClassInfo& ci = ClassOf(cls);
    const Anchor a = ci.anchor[tier];
    const int mirror = d.facing_left ? -1 : 1;
    d.weapon_anchor_x = static_cast<int16_t>(a.x * mirror);
    d.weapon_anchor_y = a.y;
    if (!d.armed) return d;
    d.weapon_key = p.weapon;
    v2::ItemPath(w, d.weapon_sprite_path, sizeof(d.weapon_sprite_path));
    const bool ranged = kWeaponReach[static_cast<int>(w.cls)] >= 100;
    d.weapon_layer_behind = ci.layer_behind && !d.attacking;
    if (d.attacking) {
        // 0 at the start of the swing, 1000 at its end.
        const int t = 1000 - std::clamp(p.attack_ms, 0, kAttackAnimMs) * 1000 / kAttackAnimMs;
        if (ranged) {
            d.weapon_swing_deg = kRangedLevelDeg;
            d.weapon_offset_x = static_cast<int16_t>(-3 * (1000 - t) / 1000 * mirror);  // recoil, easing back
        } else {
            d.weapon_swing_deg = static_cast<int16_t>(-70 + 150 * t / 1000);
            d.weapon_offset_x = static_cast<int16_t>((t < 500 ? 3 * t / 500 : 3 * (1000 - t) / 500) * mirror);
        }
    } else {
        // A blade rests tilted up-forward (the art's own 45 degrees), a gun
        // level: PR #72 turns the up-right icon +45 degrees to point ahead.
        d.weapon_swing_deg = ranged ? kRangedLevelDeg : -20;
        d.weapon_offset_y = static_cast<int16_t>(!p.walking && !p.airborne && (p.tick_ms / 400) % 2 ? -1 : 0);
        if (p.evade_ms > 0) d.weapon_offset_x = static_cast<int16_t>(-2 * mirror);
    }
    return d;
}

int ZoneIndex(const char* id) { return IndexOf(v2::ZoneById(id)); }

const char* ItemName(uint16_t key, char* out, size_t size) {
    if (out == nullptr || size == 0) return "";
    const v2::ItemId id = v2::ItemFromKey(key);
    if (key == kNoItem || !v2::ItemValid(id)) {
        snprintf(out, size, "%s", "none");
        return out;
    }
    const int r = static_cast<int>(v2::RarityOfNum(id.num));
    if (v2::IsWeapon(id.cls)) {
        char name[32];
        snprintf(out, size, "%s #%03d", progress::WeaponName(id, name, sizeof(name)), id.num);
    } else {
        snprintf(out, size, "%s", RestoresMp(id.num) ? kMpItemNames[r] : kHpItemNames[r]);
    }
    return out;
}

// ================================================================== layout

void BuildLayout(int zone, MapLayout& out) {
    out = MapLayout{};
    zone = std::clamp(zone, 0, v2::kZones - 1);
    out.zone = zone;
    const v2::MapZoneDef& z = v2::kZoneDefs[zone];
    uint32_t h = static_cast<uint32_t>(zone + 1) * 2654435761u;
    auto roll = [&h](int lo, int hi) {
        h ^= h << 13;
        h ^= h >> 17;
        h ^= h << 5;
        return lo + static_cast<int>(h % static_cast<uint32_t>(hi - lo + 1));
    };
    if (z.is_safe_zone) {
        const bool hub = zone == v2::kHubIndex;
        out.width = hub ? 960 : 640;
        out.plat[out.n_plat++] = {0, static_cast<int16_t>(out.width - 1), kGroundY, false};
        if (hub) {  // a balcony with a ladder (the NPCs stay on the street)
            out.plat[out.n_plat++] = {600, 780, kGroundY - 46, true};
            out.ladder[out.n_ladder++] = {620, kGroundY - 46, kGroundY, false};
        }
        int roles = 0;
        for (const NpcRoleInfo& r : kNpcRoleTable) roles += (z.npc_roles & r.role) != 0 ? 1 : 0;
        const int first = 110, span = out.width - 2 * first;
        int i = 0;
        for (int k = 0; k < kNpcRoles && out.n_npc < kMaxNpcSpots; k++) {
            if ((z.npc_roles & kNpcRoleTable[k].role) == 0) continue;
            const int x = roles > 1 ? first + span * i / (roles - 1) : out.width / 2;
            out.npc[out.n_npc++] = {static_cast<int16_t>(x), static_cast<uint8_t>(k)};
            i++;
        }
        if (hub) {
            out.portal[0] = {24, -1};
            out.portal[1] = {static_cast<int16_t>(out.width - 24), static_cast<int8_t>(IndexOf(v2::CampOf(1)))};
        } else {
            out.portal[0] = {24, static_cast<int8_t>(v2::kHubIndex)};
            out.portal[1] = {static_cast<int16_t>(out.width - 24),
                             static_cast<int8_t>(IndexOf(v2::HuntMap(z.region_id, 1)))};
        }
        return;
    }
    // Hunting ground: the street, 2-4 one-way ledges with a ladder or rope
    // each, 4 street spawns + up to 2 ledge spawns, portals at both ends.
    out.width = static_cast<int16_t>(1200 + roll(0, 4) * 100);
    out.plat[out.n_plat++] = {0, static_cast<int16_t>(out.width - 1), kGroundY, false};
    const int ledges = 2 + roll(0, 2);
    const int seg = (out.width - 240) / ledges;
    for (int i = 0; i < ledges; i++) {
        const int len = roll(120, std::min(220, seg - 40));
        const int x0 = 120 + i * seg + roll(10, std::max(10, seg - len - 10));
        const int y = kGroundY - (i % 2 == 0 ? 44 : 52);
        out.plat[out.n_plat++] = {static_cast<int16_t>(x0), static_cast<int16_t>(x0 + len), static_cast<int16_t>(y),
                                  true};
        out.ladder[out.n_ladder++] = {static_cast<int16_t>(x0 + 14), static_cast<int16_t>(y), kGroundY, i % 2 == 1};
    }
    for (int i = 0; i < 4; i++) {
        const int x0 = 110 + i * (out.width - 220) / 4;
        out.spawn[out.n_spawn++] = {static_cast<int16_t>(x0 + 20), static_cast<int16_t>(x0 + 180), 0};
    }
    for (int p = 1; p < out.n_plat && out.n_spawn < kMaxSpawns; p += 2) {
        out.spawn[out.n_spawn++] = {static_cast<int16_t>(out.plat[p].x0 + 30), static_cast<int16_t>(out.plat[p].x1 - 10),
                                    static_cast<uint8_t>(p)};
    }
    const int n = FindHuntN(z);
    const v2::MapZoneDef* prev = n > 1 ? v2::HuntMap(z.region_id, n - 1) : v2::CampOf(z.region_id);
    const v2::MapZoneDef* next = v2::HuntMap(z.region_id, n + 1);
    out.portal[0] = {24, static_cast<int8_t>(IndexOf(prev))};
    out.portal[1] = {static_cast<int16_t>(out.width - 24),
                     static_cast<int8_t>(IndexOf(next != nullptr ? next : v2::CampOf(z.region_id)))};
}

// ================================================================== engine

Engine::Engine() {
    s_ = NewSave();
    hp_ = max_hp();
    mp_ = max_mp();
    EnterZone(v2::kHubIndex, -1);
    save_wanted_ = false;
    ev_count_ = 0;
}

void Engine::Load(const SaveData& s) {
    s_ = s;
    {
        progress::Block b = progress::Get(s_);  // PR D: reserved bytes (zero in older saves)
        progress::ClampBlock(b);
        progress::Put(s_, b);
    }
    talk_role_ = -1;
    int zone = ZoneIndex(s_.map_id);
    if (zone < 0) zone = v2::kHubIndex;
    // An equipped weapon the rules no longer allow goes back into the bag.
    if (s_.weapon != kNoItem && !CanEquipItem(player_state(), v2::ItemFromKey(s_.weapon))) {
        const uint16_t key = s_.weapon;
        s_.weapon = kNoItem;
        if (AddItem(key) < 0) s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + 1));
    }
    CompactConsumables();
    hp_ = s_.hp == 0 ? max_hp() : std::clamp<int>(s_.hp, 1, max_hp());
    mp_ = s_.mp == 0 ? max_mp() : std::clamp<int>(s_.mp, 0, max_mp());
    facing_ = s_.facing == 1 ? Facing::kLeft : Facing::kRight;
    EnterZone(zone, -1);
    ev_count_ = 0;
    msg_[0] = 0;
    save_wanted_ = false;
    save_routine_ = false;
}

// Audit: older saves hold consumables under any of the 100 numbers. Map each
// stack onto its canonical key and merge equal keys (up to kMaxStack per slot;
// the rest stays in its own slot). Same save layout, same item counts.
void Engine::CompactConsumables() {
    for (int i = 0; i < kInvSlots; i++) {
        InvSlot& it = s_.inv[i];
        if (it.key == kNoItem) continue;
        const v2::ItemId id = v2::ItemFromKey(it.key);
        if (!v2::ItemValid(id) || v2::IsWeapon(id.cls)) continue;
        it.key = static_cast<uint16_t>(v2::ItemKey(v2::CanonicalItem(id)));
    }
    for (int i = 0; i < kInvSlots; i++) {
        InvSlot& dst = s_.inv[i];
        if (dst.key == kNoItem || v2::IsWeapon(v2::ItemFromKey(dst.key).cls)) continue;
        for (int j = i + 1; j < kInvSlots && dst.count < kMaxStack; j++) {
            InvSlot& src = s_.inv[j];
            if (src.key != dst.key) continue;
            const int move = std::min<int>(src.count, kMaxStack - dst.count);
            dst.count = static_cast<uint8_t>(dst.count + move);
            src.count = static_cast<uint8_t>(src.count - move);
            if (src.count == 0) src = InvSlot{kNoItem, 0, 0};
        }
    }
}

void Engine::Update(uint32_t ms) {
    acc_ms_ += static_cast<int>(std::min<uint32_t>(ms, kMaxFrameMs));
    while (acc_ms_ >= kStepMs) {
        acc_ms_ -= kStepMs;
        Step();
    }
}

// PR #73: a dead-zone camera. PR #72's eased look-ahead (the view 2/5 ahead
// facing right, 3/5 facing left) moved its target 128 px on every turn and
// panned there ~10x faster than the hero walks, so after a LEFT press the
// whole world scrolled right and the hero slid right across the screen for
// ~0.4 s while walking left: that was "LEFT keeps going right" (no release was
// lost). Now the view moves only when the hero pushes past the window, and
// only as far as the hero moved: it never moves against the walk.
constexpr int kCamWinL = 240, kCamWinR = 400;
int Engine::CameraTarget() const {
    const int hx = px_ / 1000, cam = cam_mpx_ / 1000;
    int target = cam;
    if (hx - cam < kCamWinL) target = hx - kCamWinL;
    if (hx - cam > kCamWinR) target = hx - kCamWinR;
    return std::clamp(target, 0, std::max(0, map_.width - 640)) * 1000;
}
void Engine::StepCamera(bool snap) {
    if (snap) {  // a new map: the hero in the middle of the window
        cam_mpx_ = std::clamp(px_ / 1000 - (kCamWinL + kCamWinR) / 2, 0, std::max(0, map_.width - 640)) * 1000;
        return;
    }
    cam_mpx_ = CameraTarget();
}

int Engine::shots_active() const {
    int n = 0;
    for (const Shot& s : shots_) n += s.on ? 1 : 0;
    return n;
}

void Engine::Step() {
    tick_ms_ += kStepMs;
    const uint8_t presses = presses_;
    presses_ = 0;
    StepPlayer(presses);
    StepCamera(false);
    {
        // PR #73 diagnostics: the hero's screen x must follow the held key.
        const int hd = ((hold_ & kHoldRight) ? 1 : 0) - ((hold_ & kHoldLeft) ? 1 : 0);
        const int sx = px_ / 1000 - cam_mpx_ / 1000;
        // PR #74: knock-back / the EVADE dash move the hero on purpose; only
        // steps driven by the walk (or a carry) count.
        if (prev_sx_ > -100000 && hd != 0 && !forced_move_ && (sx - prev_sx_) * hd < 0) move_.screen_against++;
        prev_sx_ = sx;
    }
    StepShots();
    StepMobs();
    StepDrops();
    StepAnims();
    regen_acc_ += kStepMs;
    if (regen_acc_ >= 1000) {
        regen_acc_ -= 1000;
        if (in_safe_zone()) {
            hp_ = std::min(max_hp(), hp_ + std::max(1, max_hp() / 20));
            mp_ = std::min(max_mp(), mp_ + std::max(1, max_mp() / 20));
        } else {
            mp_ = std::min(max_mp(), mp_ + 1 + max_mp() / 50);
        }
    }
    s_.hp = static_cast<uint16_t>(hp_);
    s_.mp = static_cast<uint16_t>(mp_);
    s_.facing = facing_ == Facing::kLeft ? 1 : 0;
}

// ------------------------------------------------------------------ physics

bool Engine::Supports(int plat, int x) const {
    if (plat <= 0) return true;  // the ground spans the whole map
    if (plat >= map_.n_plat) return false;
    return x >= map_.plat[plat].x0 - 2 && x <= map_.plat[plat].x1 + 2;
}

int Engine::SurfaceBelow(int x, int y_from, int y_to, bool skip_one_way) const {
    int best = -1;
    for (int i = 0; i < map_.n_plat; i++) {
        const Platform& p = map_.plat[i];
        if (i > 0 && (x < p.x0 || x > p.x1)) continue;
        if (i > 0 && skip_one_way && p.one_way) continue;
        const int surf = p.y * 1000;
        if (y_from > surf || y_to < surf) continue;  // must cross it going down
        if (best < 0 || p.y < map_.plat[best].y) best = i;
    }
    return best;
}

void Engine::StepPlayer(uint8_t presses) {
    auto pressed = [presses](Press p) { return (presses & (1u << static_cast<int>(p))) != 0; };
    coyote_ms_ = Dec(coyote_ms_);
    jump_buf_ms_ = Dec(jump_buf_ms_);
    drop_ms_ = Dec(drop_ms_);
    evade_ms_ = Dec(evade_ms_);
    evade_cd_ = Dec(evade_cd_);
    hurt_ms_ = Dec(hurt_ms_);
    attack_cd_ = Dec(attack_cd_);
    attack_buf_ms_ = Dec(attack_buf_ms_);
    attack_anim_ = Dec(attack_anim_);
    skill_cd_ = Dec(skill_cd_);
    const bool left = (hold_ & kHoldLeft) != 0, right = (hold_ & kHoldRight) != 0;
    const bool up = (hold_ & kHoldUp) != 0, down = (hold_ & kHoldDown) != 0;
    const bool jump_now = pressed(Press::kJump);
    if (jump_now) jump_buf_ms_ = kJumpBufferMs;
    const int hx = px_ / 1000;

    if (pressed(Press::kEvade) && evade_cd_ == 0 && !climbing_) {
        evade_ms_ = kEvadeIframeMs;
        evade_cd_ = evade_cooldown_max();
        knock_cut_ = true;  // PR #75: EVADE right after a hit dashes out (no stun)
    }

    // ---- ladders / ropes (DOWN + JUMP on a ledge drops through instead)
    if (!climbing_ && (up || down) && !(down && jump_buf_ms_ > 0)) {
        for (int i = 0; i < map_.n_ladder; i++) {
            const Ladder& l = map_.ladder[i];
            if (std::abs(hx - l.x) > kLadderGrab) continue;
            const bool below_top = py_ > l.top * 1000 && py_ <= l.bottom * 1000;
            const bool on_top = on_ground_ && py_ == l.top * 1000;
            if ((up && below_top) || (down && on_top)) {
                climbing_ = true;
                ladder_ = i;
                on_ground_ = false;
                air_carry_ = 0;  // PR #74: a jump's carry ends on the ladder
                px_ = l.x * 1000;
                vx_ = vy_ = 0;
                if (down && on_top) py_ += 1000;
                break;
            }
        }
    }
    if (climbing_) {
        const Ladder& l = map_.ladder[ladder_];
        vx_ = vy_ = 0;
        if (jump_buf_ms_ > 0 && (left || right)) {  // jump off sideways
            climbing_ = false;
            ladder_ = -1;
            jump_buf_ms_ = 0;
            facing_ = right ? Facing::kRight : Facing::kLeft;
            vy_ = -kJumpSpeed * 6 / 10;
            vx_ = Sign(facing_) * kWalkSpeed;
        } else {
            if (up) py_ -= Dt(kClimbSpeed);
            if (down) py_ += Dt(kClimbSpeed);
            if (py_ <= l.top * 1000 || py_ >= l.bottom * 1000) {
                py_ = std::clamp<int>(py_, l.top * 1000, l.bottom * 1000);
                climbing_ = false;
                ladder_ = -1;
                on_ground_ = true;
                const int p = SurfaceBelow(hx, py_, py_, false);
                plat_ = p < 0 ? 0 : p;
                double_used_ = false;
            }
            return;  // no attacks or walking on a ladder
        }
    }

    // ---- horizontal intent
    const int dir = (right ? 1 : 0) - (left ? 1 : 0);
    if (dir != 0) facing_ = dir > 0 ? Facing::kRight : Facing::kLeft;
    if (dir != 0) {
        if (last_dir_ != 0 && dir != last_dir_) move_.turns++;
        if (dir < 0) move_.left_steps++; else move_.right_steps++;
        last_dir_ = dir;
        since_dir_ms_ = 0;
    } else {
        since_dir_ms_ = std::min(since_dir_ms_ + kStepMs, 100000);
    }
    // PR #73: one finger can't hold LEFT / RIGHT and tap JUMP. A jump keeps
    // the direction held at take-off, or one released at most kJumpCarryMs
    // before it, for the whole arc (air_carry_); pressing the other way in the
    // air takes over. Landing ends it.
    // PR #74: the carry is set only by a jump's take-off (PR #75: no longer by
    // walking off a ledge). A key held in the air steers only while held: pressing the other
    // way cancels the carry, so a release in the air stops (PR #73 latched
    // any key held in the air, so the hop after a hit kept sliding the hero
    // after the finger lifted: "moves with no direction held").
    // PR #75: walking off a ledge no longer carries (a lift mid-fall drops
    // straight down); only a jump's take-off does.
    if (on_ground_) air_carry_ = 0;
    else if (dir != 0 && dir != air_carry_) air_carry_ = 0;
    // PR #75: a held LEFT / RIGHT ends the hit's push-back after kKnockSteerMs,
    // so the hero can walk away from the mob at once (no chain stun).
    if (dir != 0 && hurt_ms_ > 0 && kHurtIframeMs - hurt_ms_ >= kKnockSteerMs) knock_cut_ = true;
    const int move_dir = dir != 0 ? dir : (on_ground_ ? 0 : air_carry_);
    int target = move_dir * kWalkSpeed;
    if (!on_ground_) target = target * kAirControlPct / 100;
    const bool evading = evade_ms_ > kEvadeIframeMs - kEvadeDashMs;
    const bool knocked = this->knocked();
    if (evading) target = Sign(facing_) * kEvadeSpeed;
    if (knocked) target = knock_dir_ * kKnockback;
    vx_ = target;
    forced_move_ = evading || knocked;
    if (knocked) move_.knock_steps++;
    if (dir != 0 && vx_ * dir < 0) move_.vx_against++;
    if (dir == 0 && vx_ != 0) {
        if (knocked) move_.idle_knock++;
        else if (evading) move_.idle_evade++;
        else if (!on_ground_ && air_carry_ != 0) {
            move_.idle_carry++;
            if (!carry_used_) {  // PR #75: count the arc once, whatever started the carry
                carry_used_ = true;
                move_.carried_jumps++;
            }
        }
        else move_.idle_other++;
        move_.last_idle_vx = static_cast<int16_t>(vx_ / 1000);
    }

    // ---- PR C: the page's quick DOWN tap drops through a one-way ledge
    if (pressed(Press::kDrop) && on_ground_ && plat_ > 0 && map_.plat[plat_].one_way) {
        drop_ms_ = kDropThroughMs;
        on_ground_ = false;
        py_ += 1000;
        vy_ = 0;
        jump_buf_ms_ = 0;
    }

    // ---- jump, drop-through, double jump
    if (jump_buf_ms_ > 0) {
        if (on_ground_ || coyote_ms_ > 0) {
            if (down) {
                if (on_ground_ && plat_ > 0 && map_.plat[plat_].one_way) {
                    drop_ms_ = kDropThroughMs;
                    on_ground_ = false;
                    py_ += 1000;
                    vy_ = 0;
                }
                jump_buf_ms_ = 0;  // DOWN + JUMP on solid ground: nothing
            } else {
                vy_ = -kJumpSpeed;
                on_ground_ = false;
                coyote_ms_ = 0;
                jump_buf_ms_ = 0;
                // PR #73: carry the held / just-released direction.
                air_carry_ = dir != 0 ? dir : (since_dir_ms_ <= kJumpCarryMs ? last_dir_ : 0);
                carry_used_ = false;
                if (dir == 0 && air_carry_ != 0) {
                    facing_ = air_carry_ > 0 ? Facing::kRight : Facing::kLeft;
                    if (evade_ms_ <= kEvadeIframeMs - kEvadeDashMs && !knocked) {
                        vx_ = air_carry_ * kWalkSpeed * kAirControlPct / 100;
                    }
                }
                Push(EventType::kJump, 1);
            }
        } else if (jump_now && !double_used_ && double_jump_unlocked()) {
            vy_ = -kDoubleJumpSpeed;
            double_used_ = true;
            jump_buf_ms_ = 0;
            Push(EventType::kJump, 2);
        }
    }

    // ---- vertical
    if (!on_ground_) {
        vy_ = std::min(vy_ + Dt(kGravity), kMaxFall);
        const int old_y = py_;
        py_ += Dt(vy_);
        if (vy_ >= 0) {
            const int p = SurfaceBelow(px_ / 1000, old_y, py_, drop_ms_ > 0);
            if (p >= 0) {
                py_ = map_.plat[p].y * 1000;
                vy_ = 0;
                on_ground_ = true;
                plat_ = p;
                double_used_ = false;
            }
        }
        if (py_ > kGroundY * 1000) {  // never below the street
            py_ = kGroundY * 1000;
            vy_ = 0;
            on_ground_ = true;
            plat_ = 0;
            double_used_ = false;
        }
    }

    // ---- horizontal
    px_ = std::clamp<int>(px_ + Dt(vx_), kMapMargin * 1000, (map_.width - kMapMargin) * 1000);
    if (on_ground_ && !Supports(plat_, px_ / 1000)) {  // walked off a ledge
        on_ground_ = false;
        coyote_ms_ = kCoyoteMs;
        vy_ = 0;
        air_carry_ = 0;  // PR #75: no ledge carry (was `dir`: the lift kept sliding to the landing)
    }

    // ---- actions
    // PR C: a tap during the cooldown is buffered (never a silent tap); a held
    // ATTACK re-presses every step, so it keeps swinging.
    // PR #72: a tap early in the 420 ms cooldown used to expire (200 ms
    // buffer) before the cooldown ended: it now waits for the cooldown.
    if (pressed(Press::kAttack)) attack_buf_ms_ = std::max(kAttackBufferMs, attack_cd_ + kStepMs);
    if (attack_buf_ms_ > 0 && attack_cd_ == 0) {
        attack_buf_ms_ = 0;
        attack_cd_ = kAttackCooldownMs;
        attack_anim_ = kAttackAnimMs;
        if (ranged_weapon()) {
            FireShot();  // PR #73: a real projectile, damage on impact
        } else {
            Attack(100, reach(), false, false);
        }
    }
    if (pressed(Press::kSkill)) {
        // D.2: every SKILL tap answers: a cast (name + burst, even with no
        // target), "ready in" while recharging, or the MP it needs. Before, a
        // tap during the cooldown was silently ignored and a cast that hit
        // nothing only showed the attack's swish, so the slot looked dead.
        const SkillInfo sk = active_skill();  // PR D: the equipped skill-tree active
        const SkillTap tap = SkillTapOf(skill_cd_, mp_, sk.mp);
        if (tap == SkillTap::kRecharging) {
            Push(EventType::kSkill, kSkillEvWait, skill_cd_);
            Say("%s ready in %d.%ds", sk.name, skill_cd_ / 1000, (skill_cd_ % 1000) / 100);
        } else if (tap == SkillTap::kNoMp) {
            Push(EventType::kSkill, kSkillEvNoMp, sk.mp);
            Say("%s needs %d MP", sk.name, sk.mp);
        } else {
            mp_ -= sk.mp;
            skill_cd_ = sk.cooldown_ms;
            attack_anim_ = kAttackAnimMs;
            Push(EventType::kSkill, kSkillEvCast, sk.aoe ? 1 : 0);
            Say("%s!", sk.name);
            Attack(sk.mult_pct * kTierSkillPct[tier()] / 100, sk.range, sk.aoe, true);
        }
    }
    if (pressed(Press::kInteract)) Interact();
}

// ------------------------------------------------------------------ combat

void Engine::Attack(int mult_pct, int range, bool aoe, bool skill) {
    if (!v2::CanSpawnMob(zone_def())) {  // nothing to hit in a safe zone
        if (!skill) Push(EventType::kMiss);
        return;
    }
    const int hx = px_ / 1000, hy = py_ / 1000;
    int best = -1, best_d = 1 << 20, hits = 0;
    // PR C: the facing side first; if nothing is there, a mob in reach behind
    // the hero turns it around (a slight facing mismatch never wastes a tap).
    // PR #73: never while LEFT / RIGHT is held (the player chose the facing).
    const int passes = (hold_ & (kHoldLeft | kHoldRight)) != 0 ? 1 : 2;
    for (int pass = 0; pass < passes && best < 0 && hits == 0; pass++) {
        const int dir = Sign(facing_) * (pass == 0 ? 1 : -1);
        for (int i = 0; i < kMaxMobs; i++) {
            const Mob& m = mobs_[i];
            if (!m.active || !m.alive) continue;
            const MobInfo& info = kMobTable[zone_def().region_id - 1][m.kind];
            const int dx = m.x / 1000 - hx;
            if (dx * dir < -8 || std::abs(dx) > range + info.half_w) continue;
            if (std::abs(m.y - hy) > 24) continue;
            if (aoe) {
                const int base = atk() * mult_pct / 100;
                const bool crit = static_cast<int>(Rand() % 100) < crit_pct();
                const int dmg = std::max(1, base * RandRange(90, 110) / 100 * (crit ? 3 : 2) / 2);
                DamageMob(i, dmg, crit);
                hits++;
            } else if (std::abs(dx) < best_d) {
                best_d = std::abs(dx);
                best = i;
            }
        }
        if (pass == 1 && (best >= 0 || hits > 0)) facing_ = facing_ == Facing::kLeft ? Facing::kRight : Facing::kLeft;
    }
    if (best < 0 && hits == 0 && !skill) Push(EventType::kMiss);  // a skill shows its own burst (D.2)
    if (best >= 0) {
        const int base = atk() * mult_pct / 100;
        const bool crit = static_cast<int>(Rand() % 100) < crit_pct();
        const int dmg = std::max(1, base * RandRange(90, 110) / 100 * (crit ? 3 : 2) / 2);
        DamageMob(best, dmg, crit);
    }
}

bool Engine::MobInReach(int dir, int range) const {
    const int hx = px_ / 1000, hy = py_ / 1000;
    for (int i = 0; i < kMaxMobs; i++) {
        const Mob& m = mobs_[i];
        if (!m.active || !m.alive) continue;
        const MobInfo& info = kMobTable[zone_def().region_id - 1][m.kind];
        const int dx = m.x / 1000 - hx;
        if (dx * dir < -8 || std::abs(dx) > range + info.half_w) continue;
        if (std::abs(m.y - hy) > kShotHitY) continue;
        return true;
    }
    return false;
}

void Engine::FireShot() {
    int dir = Sign(facing_);
    const int range = reach();
    const bool hunting = v2::CanSpawnMob(zone_def());
    // Like the melee swing: nothing ahead but a mob in range behind (and no
    // direction held) turns the hero around before firing.
    if (hunting && (hold_ & (kHoldLeft | kHoldRight)) == 0 && !MobInReach(dir, range) && MobInReach(-dir, range)) {
        facing_ = facing_ == Facing::kLeft ? Facing::kRight : Facing::kLeft;
        dir = -dir;
    }
    int slot = 0;
    for (int i = 0; i < kMaxShots; i++) {
        if (!shots_[i].on) {
            slot = i;
            break;
        }
        if (shots_[i].serial < shots_[slot].serial) slot = i;  // full: the oldest
    }
    Shot& s = shots_[slot];
    s = Shot{};
    s.on = true;
    s.dir = static_cast<int8_t>(dir);
    s.x = px_ + dir * kShotMuzzleX * 1000;
    s.y = static_cast<int16_t>(py_ / 1000);
    s.left = static_cast<int16_t>(range + kShotRangeExtra);
    const v2::ItemId w = v2::ItemFromKey(s_.weapon);
    s.wcls = static_cast<uint8_t>(v2::IsWeapon(w.cls) ? static_cast<int>(w.cls) : 0);
    const int base = atk();
    s.crit = static_cast<int>(Rand() % 100) < crit_pct();
    s.dmg = static_cast<int16_t>(std::max(1, base * RandRange(90, 110) / 100 * (s.crit ? 3 : 2) / 2));
    s.serial = ++shot_serial_;
    if (shot_serial_ == 0xFFFF) {  // renumber, keeping the order
        for (Shot& o : shots_) o.serial = static_cast<uint16_t>(o.serial / 2);
        shot_serial_ = 0x8000;
    }
    Push(EventType::kShot, s.wcls, dir);
}

void Engine::StepShots() {
    const int step = Dt(kShotSpeed);  // milli-px
    for (Shot& s : shots_) {
        if (!s.on) continue;
        const int x0 = s.x, x1 = s.x + s.dir * step;
        const int lo = std::min(x0, x1) / 1000, hi = std::max(x0, x1) / 1000;
        int best = -1, best_d = 1 << 20;
        if (v2::CanSpawnMob(zone_def())) {
            for (int i = 0; i < kMaxMobs; i++) {
                const Mob& m = mobs_[i];
                if (!m.active || !m.alive || std::abs(m.y - s.y) > kShotHitY) continue;
                const int hw = kMobTable[zone_def().region_id - 1][m.kind].half_w;
                const int mx = m.x / 1000;
                if (mx + hw < lo || mx - hw > hi) continue;  // swept: the whole step's span
                const int d = std::abs(mx - x0 / 1000);
                if (d < best_d) {
                    best_d = d;
                    best = i;
                }
            }
        }
        if (best >= 0) {
            s.on = false;
            DamageMob(best, s.dmg, s.crit, true);
            continue;
        }
        s.x = x1;
        s.left = static_cast<int16_t>(s.left - step / 1000);
        if (s.left <= 0 || s.x < 0 || s.x > map_.width * 1000) s.on = false;
    }
}

void Engine::DamageMob(int i, int dmg, bool crit, bool shot) {
    Mob& m = mobs_[i];
    m.hp -= dmg;
    m.anim.hit_flash_ms = kHitFlashMs;
    Push(crit ? EventType::kCrit : EventType::kHit, dmg, shot ? (i | kEvShotBit) : i);
    if (m.hp <= 0) KillMob(i);
}

void Engine::KillMob(int i) {
    Mob& m = mobs_[i];
    m.hp = 0;
    m.alive = false;
    m.death_ms = kMobDeathMs;
    m.respawn_ms = RandRange(kMobRespawnMinMs, kMobRespawnMaxMs);
    s_.kills++;
    int exp = m.exp;
    if (care_buff_) exp += exp * kCareExpBonusPct / 100;
    pending_coins_ += m.coins;
    Push(EventType::kKill, exp, i);
    GainExp(exp);
    QuestFeed(progress::QEvent::kKill, zone_def().region_id, m.kind);
    const int key = RollKillDrop();
    if (key >= 0) SpawnDrop(static_cast<uint16_t>(key), m.x / 1000, m.y);
    save_routine_ = true;  // audit: routine progress, written at most every 30 s (SaveThrottle)
}

int Engine::RollKillDrop() {
    const int tier = v2::LootTierOf(zone_def());
    if (tier == 0) return -1;  // safe zones never drop
    const int chance = kDropPct + (care_buff_ ? kCareDropBonusPct : 0);
    if (static_cast<int>(Rand() % 100) >= chance) return -1;
    v2::ItemClass wc = static_cast<v2::ItemClass>(Rand() % v2::kWeaponClasses);
    if (s_.job_tier >= 1 && Rand() % 100 < 60) wc = ClassOf(cls()).weapon;  // mostly the player's own class
    auto rng = [this]() { return Rand(); };
    const v2::KillDrop d = v2::RollKillDrop(tier, wc, rng);
    if (d.kind == v2::DropKind::kScrap) {
        // Audit balance: a fifth of the drops is scrap, straight into the pouch.
        const int n = ScrapPerDrop(tier);
        s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + n));
        Push(EventType::kScrap, n);
        QuestFeed(progress::QEvent::kScrap, 0, 0, n);
        return -1;
    }
    return v2::ItemKey(d.id);
}

void Engine::SpawnDrop(uint16_t key, int x, int y) {
    int slot = -1;
    for (int i = 0; i < kMaxDrops && slot < 0; i++) {
        if (!drops_[i].active) slot = i;
    }
    if (slot < 0) {  // full: replace the oldest drop lying on the ground
        int oldest = -1;
        for (int i = 0; i < kMaxDrops; i++) {
            if (drops_[i].state != kDropFly && drops_[i].age_ms > oldest) {
                oldest = drops_[i].age_ms;
                slot = i;
            }
        }
        if (slot < 0) return;
    }
    Drop& d = drops_[slot];
    d = Drop{};
    d.active = true;
    d.key = key;
    d.x = x * 1000;
    d.y = (y - 4) * 1000;
    d.vx = (Rand() & 1 ? 1 : -1) * 30000;
    d.vy = -220000;
    d.state = kDropBounce;
}

// PR #76: x of the living mob touching the hero closest to it (the knock-back
// pushes away from that one, never into a second mob behind), else fallback.
int Engine::NearestTouchingMobX(int fallback) const {
    const int hx = px_ / 1000, hy = py_ / 1000;
    int best = fallback, best_d = 1 << 30;
    bool found = false;
    for (const Mob& m : mobs_) {
        if (!m.active || !m.alive) continue;
        const MobInfo& info = kMobTable[zone_def().region_id - 1][m.kind];
        const int mx = m.x / 1000;
        const int d = std::abs(hx - mx);
        const bool touching = d <= info.half_w + kHeroHalfW && hy >= m.y - info.h && hy <= m.y + 4;
        if (touching && d < best_d) {
            best_d = d;
            best = mx;
            found = true;
        }
    }
    return found ? best : fallback;
}

void Engine::HurtPlayer(int dmg, int from_x) {
    hp_ -= dmg;
    hurt_ms_ = kHurtIframeMs;
    // PR #76: away from the mob that hit (the nearest one touching the hero,
    // passed in by the caller); straight on top = back from the facing.
    const int hx = px_ / 1000;
    knock_dir_ = hx < from_x ? -1 : hx > from_x ? 1 : -Sign(facing_);
    knock_cut_ = false;
    air_carry_ = 0;  // PR #74: the hit's hop is not a jump: it never carries a direction
    // PR #75: no chain stun. Every mob waits until the blink is over plus
    // kPostHitGraceMs before its next contact hit, so the player always gets a
    // clear window to walk / EVADE away (two mobs can't hit back to back).
    for (Mob& m : mobs_) {
        m.attack_cd = static_cast<int16_t>(std::max<int>(m.attack_cd, kHurtIframeMs + kPostHitGraceMs));
    }
    if (!climbing_) {
        vy_ = -kKnockHopVy;
        on_ground_ = false;
    }
    anim_.hit_flash_ms = kHitFlashMs;
    Push(EventType::kHurt, dmg);
    if (hp_ <= 0) Defeat();
}

void Engine::Defeat() {
    s_.defeats++;
    Push(EventType::kDefeat);
    const v2::MapZoneDef* camp = v2::CampOf(zone_def().region_id);
    hp_ = max_hp();
    mp_ = max_mp();
    hurt_ms_ = 0;
    EnterZone(camp != nullptr ? IndexOf(camp) : v2::kHubIndex, -1);
    Say("Knocked out: back at %s, nothing lost", zone_def().name);
    save_wanted_ = true;
    save_immediate_ = true;  // PR D.1: never held by the drawer debounce
}

void Engine::GainExp(int exp) {
    if (s_.level >= kMaxLevel) return;
    s_.exp += static_cast<uint32_t>(exp);
    while (s_.level < kMaxLevel && s_.exp >= ExpToNext(s_.level)) {
        s_.exp -= ExpToNext(s_.level);
        s_.level++;
        s_.ap = static_cast<uint16_t>(s_.ap + kApPerLevel);
        s_.sp = static_cast<uint16_t>(s_.sp + kSpPerLevel);
        hp_ = max_hp();
        mp_ = max_mp();
        Push(EventType::kLevelUp, s_.level);
        Say("Level %d! +%d AP", s_.level, kApPerLevel);
        save_routine_ = true;
    }
    if (s_.level >= kMaxLevel) s_.exp = 0;
}

// ------------------------------------------------------------------ mobs

void Engine::SpawnMob(int slot) {
    if (!v2::CanSpawnMob(zone_def()) || slot < 0 || slot >= map_.n_spawn) return;  // the only mob spawn gate
    const v2::MapZoneDef& z = zone_def();
    const SpawnSlot& sp = map_.spawn[slot];
    Mob& m = mobs_[slot];
    m = Mob{};
    m.active = true;
    m.alive = true;
    m.slot = static_cast<uint8_t>(slot);
    m.kind = static_cast<uint8_t>(Rand() % kMobsPerRegion);
    m.level = static_cast<uint8_t>(RandRange(z.min_lvl, z.max_lvl));
    const MobInfo& info = kMobTable[z.region_id - 1][m.kind];
    // Audit balance: stats follow the mob's level (rpg_data.h MobHp / MobAtk / MobExp).
    m.max_hp = MobHp(m.level, info.pct);
    m.hp = m.max_hp;
    m.atk = static_cast<int16_t>(MobAtk(m.level, info.pct));
    m.exp = static_cast<uint16_t>(MobExp(z.region_id, m.level, info.pct));
    m.coins = info.coins;
    m.x = RandRange(sp.x0, sp.x1) * 1000;
    m.y = map_.plat[sp.platform].y;
    m.facing = Rand() & 1 ? Facing::kLeft : Facing::kRight;
    m.attack_cd = kMobAttackCdMs / 2;
}

void Engine::StepMobs() {
    if (!v2::CanSpawnMob(zone_def())) {
        for (Mob& m : mobs_) m = Mob{};  // safe zones never hold a mob
        return;
    }
    const int hx = px_ / 1000, hy = py_ / 1000;
    for (int i = 0; i < kMaxMobs; i++) {
        Mob& m = mobs_[i];
        if (!m.active) continue;
        if (!m.alive) {
            if (m.death_ms > 0) {
                m.death_ms = static_cast<int16_t>(Dec(m.death_ms));
                m.anim.fade_alpha = static_cast<uint8_t>(255 * m.death_ms / kMobDeathMs);
            } else {
                m.anim.fade_alpha = 0;
                m.respawn_ms -= kStepMs;
                if (m.respawn_ms <= 0) SpawnMob(m.slot);
            }
            continue;
        }
        m.attack_cd = static_cast<int16_t>(Dec(m.attack_cd));
        const MobInfo& info = kMobTable[zone_def().region_id - 1][m.kind];
        const SpawnSlot& sp = map_.spawn[m.slot];
        const int mx = m.x / 1000;
        const int dx = hx - mx;
        const bool level_with = std::abs(hy - m.y) <= 20;
        const bool touching = std::abs(dx) <= info.half_w + kHeroHalfW && hy >= m.y - info.h && hy <= m.y + 4;
        if (level_with && std::abs(dx) < 130 && !touching) {
            m.facing = dx < 0 ? Facing::kLeft : Facing::kRight;  // chase inside its span
        } else if (mx <= sp.x0) {
            m.facing = Facing::kRight;
        } else if (mx >= sp.x1) {
            m.facing = Facing::kLeft;
        }
        if (!touching && m.anim.hit_flash_ms == 0) {
            m.x = std::clamp<int>(m.x + Sign(m.facing) * Dt(info.speed * 1000), sp.x0 * 1000, sp.x1 * 1000);
        }
        if (touching && m.attack_cd == 0) {
            m.attack_cd = kMobAttackCdMs;
            m.anim.lunge_x = static_cast<int8_t>(Sign(m.facing) * 6);
            if (evade_ms_ > 0) {
                Push(EventType::kDodge, 0, i);  // the evade's i-frames eat it
            } else if (hurt_ms_ == 0) {
                HurtPlayer(std::max(1, m.atk - defense()), NearestTouchingMobX(mx));
                if (zone_def().is_safe_zone) return;  // knocked out into a camp
            }
        }
    }
}

// ------------------------------------------------------------------ loot

void Engine::StepDrops() {
    const int hx = px_, hy = py_ - 12000;  // the hero's middle
    for (Drop& d : drops_) {
        if (!d.active) continue;
        d.age_ms += kStepMs;
        if (d.state == kDropBounce) {
            d.vy = std::min(d.vy + Dt(kGravity), kMaxFall);
            const int old_y = d.y;
            d.y += Dt(d.vy);
            d.x = std::clamp<int>(d.x + Dt(d.vx), kMapMargin * 1000, (map_.width - kMapMargin) * 1000);
            if (d.vy >= 0) {
                const int p = SurfaceBelow(d.x / 1000, old_y, d.y, false);
                if (p >= 0) {
                    d.y = map_.plat[p].y * 1000;
                    if (d.bounces == 0 && d.vy > 120000) {
                        d.vy = -d.vy * 35 / 100;
                        d.bounces++;
                    } else {
                        d.vy = d.vx = 0;
                        d.state = kDropRest;
                    }
                }
            }
            if (d.y > kGroundY * 1000) {
                d.y = kGroundY * 1000;
                d.vy = d.vx = 0;
                d.state = kDropRest;
            }
        }
        if (d.state != kDropFly) {
            const bool room = bag_has_room(d.key);
            if (!room) {
                if (!d.full_noted) {
                    d.full_noted = true;
                    Push(EventType::kBagFull, d.key);
                    Say("Bag full: the drop waits on the ground");
                }
                if (d.age_ms >= kLootDespawnMs) d.active = false;
                continue;
            }
            const int dist = static_cast<int>(std::max(std::abs(d.x - hx), std::abs(d.y - hy)) / 1000);
            if (d.age_ms >= kLootBounceMs && (dist <= kMagnetPx || d.age_ms >= kLootSweepMs)) d.state = kDropFly;
            continue;
        }
        // Flying to the player.
        const int64_t dx = hx - d.x, dy = hy - d.y;
        const int64_t l1 = std::llabs(dx) + std::llabs(dy);
        const int64_t step = Dt(kLootFlySpeed);
        if (l1 <= std::max<int64_t>(step, kCollectPx * 1000)) {
            const int slot = AddItem(d.key);
            if (slot < 0) {
                d.state = kDropRest;  // the bag filled up meanwhile
                continue;
            }
            d.active = false;
            s_.drops++;
            const int rarity = static_cast<int>(v2::RarityOfNum(v2::ItemFromKey(d.key).num));
            Push(EventType::kLoot, d.key, rarity);
            QuestFeed(progress::QEvent::kPickup);
            char name[40];
            Say("+ %s", ItemName(d.key, name, sizeof(name)));
            save_routine_ = true;
        } else {
            d.x += static_cast<int>(dx * step / l1);
            d.y += static_cast<int>(dy * step / l1);
        }
    }
}

// ------------------------------------------------------------------ anims

void Engine::StepAnims() {
    const uint32_t t = tick_ms_;
    // Hero.
    anim_.hit_flash_ms = static_cast<uint16_t>(Dec(anim_.hit_flash_ms));
    anim_.bob_y = static_cast<int8_t>(on_ground_ && !walking() && attack_anim_ == 0 && (t / 400) % 2 ? -1 : 0);
    anim_.hop_y = 0;  // the hero's height is real physics
    anim_.lunge_x = static_cast<int8_t>(attack_anim_ > 0 && reach() < 100
                                            ? Sign(facing_) * (attack_anim_ > kAttackAnimMs / 2 ? 4 : 2)
                                            : 0);
    anim_.shake_x = static_cast<int8_t>(anim_.hit_flash_ms > 0 ? ((t / 20) % 2 ? 2 : -2) : 0);
    anim_.fade_alpha = static_cast<uint8_t>(hurt_ms_ > 0 && (hurt_ms_ / 60) % 2 ? 120 : 255);
    // Mobs.
    for (int i = 0; i < kMaxMobs; i++) {
        Mob& m = mobs_[i];
        if (!m.active) continue;
        m.anim.hit_flash_ms = static_cast<uint16_t>(Dec(m.anim.hit_flash_ms));
        m.anim.shake_x = static_cast<int8_t>(m.anim.hit_flash_ms > 0 ? ((t / 20) % 2 ? 3 : -3) : 0);
        if (m.anim.lunge_x > 0) m.anim.lunge_x--;
        if (m.anim.lunge_x < 0) m.anim.lunge_x++;
        m.anim.bob_y = static_cast<int8_t>(m.alive && ((t / 500) + i) % 2 ? -1 : 0);
        m.anim.hop_y = static_cast<int8_t>(m.alive && m.anim.hit_flash_ms == 0 && ((t / 160) + i) % 3 == 0 ? -2 : 0);
        if (m.alive) m.anim.fade_alpha = 255;
    }
    // NPCs.
    const int near = near_npc();
    for (int i = 0; i < kMaxNpcSpots; i++) {
        NpcActor& n = npcs_[i];
        if (!n.active) continue;
        n.anim.bob_y = static_cast<int8_t>(((t / 600) + i) % 2 ? -1 : 0);
        n.npc_prompt_bob = static_cast<int8_t>(i == near && (t / 300) % 2 ? -2 : 0);
    }
}

// ------------------------------------------------------------------ world

void Engine::EnterZone(int zone, int spawn_x) {
    zone_ = std::clamp(zone, 0, v2::kZones - 1);
    BuildLayout(zone_, map_);
    for (Mob& m : mobs_) m = Mob{};
    for (NpcActor& n : npcs_) n = NpcActor{};
    for (Drop& d : drops_) d = Drop{};
    for (Shot& s : shots_) s = Shot{};
    air_carry_ = 0;
    // PR #77: nothing from the old map keeps moving the hero on the new one:
    // no held direction (the page also cancels the touch; a new press is
    // needed), no just-released direction for a jump carry, no push-back.
    hold_ = 0;
    last_dir_ = 0;
    since_dir_ms_ = 100000;
    if (hurt_ms_ > 0) knock_cut_ = true;
    prev_sx_ = -100000;
    const v2::MapZoneDef& z = zone_def();
    if (v2::CanSpawnNpc(z)) {  // the only NPC spawn gate
        for (int i = 0; i < map_.n_npc; i++) {
            npcs_[i].active = true;
            npcs_[i].role = map_.npc[i].role;
            npcs_[i].x = map_.npc[i].x;
            npcs_[i].y = kGroundY;
        }
    }
    if (v2::CanSpawnMob(z)) {
        for (int i = 0; i < map_.n_spawn; i++) SpawnMob(i);
    }
    if (spawn_x < 0) spawn_x = z.is_safe_zone ? map_.width / 2 : 60;
    px_ = std::clamp(spawn_x, kMapMargin, map_.width - kMapMargin) * 1000;
    py_ = kGroundY * 1000;
    vx_ = vy_ = 0;
    on_ground_ = true;
    plat_ = 0;
    climbing_ = false;
    ladder_ = -1;
    double_used_ = false;
    coyote_ms_ = jump_buf_ms_ = drop_ms_ = 0;
    StepCamera(true);
    memset(s_.map_id, 0, sizeof(s_.map_id));
    strncpy(s_.map_id, z.id, sizeof(s_.map_id) - 1);
    Push(EventType::kZone, zone_);
    Say("%s", z.name);
    save_wanted_ = true;
    save_immediate_ = true;  // PR D.1: never held by the drawer debounce
    QuestFeed(progress::QEvent::kZone);  // PR D: "reach <zone>" quests
}

int Engine::near_npc() const {
    const int hx = px_ / 1000;
    int best = -1, best_d = kTalkPx + 1;
    for (int i = 0; i < kMaxNpcSpots; i++) {
        if (!npcs_[i].active) continue;
        const int d = std::abs(npcs_[i].x - hx);
        if (d < best_d && on_ground_ && py_ == kGroundY * 1000) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

int Engine::near_portal() const {
    const int hx = px_ / 1000;
    for (int i = 0; i < kMaxPortals; i++) {
        if (map_.portal[i].dest >= 0 && std::abs(map_.portal[i].x - hx) <= kTalkPx && py_ == kGroundY * 1000) return i;
    }
    return -1;
}

void Engine::Interact() {
    const int portal = near_portal();
    if (portal >= 0) {
        const int dest = map_.portal[portal].dest;
        EnterZone(dest, portal == 0 ? 0x7FFF : 48);  // arrive at the far side (clamped)
        if (portal == 0) px_ = (map_.width - 48) * 1000;
        return;
    }
    const int n = near_npc();
    if (n < 0) return;
    const NpcRoleInfo& r = kNpcRoleTable[npcs_[n].role];
    talk_role_ = npcs_[n].role;
    // PR D: an NPC with a quest to hand in (?) or to offer (!) opens the quest
    // log on its quests; the Class Trainer opens the CLASS checklist.
    const progress::Marker mk = NpcMarker(npcs_[n].role);
    if (r.role != v2::kNpcClassTrainer && (mk == progress::Marker::kReady || mk == progress::Marker::kAvailable)) {
        ui_request_ = UiRequest::kQuest;
        Say("%s: %s", r.name, mk == progress::Marker::kReady ? "good work, runner!" : "got a job for you");
        return;
    }
    switch (r.role) {
        case v2::kNpcClassTrainer:
            ui_request_ = UiRequest::kJob;
            Say("%s: ready to advance?", r.name);
            break;
        case v2::kNpcMerchant:
        case v2::kNpcRegionMerchant:
        case v2::kNpcBlacksmith:
        case v2::kNpcStorage:
            ui_request_ = UiRequest::kGear;
            Say("%s: let's see your bag", r.name);
            break;
        case v2::kNpcGateKeeper:
            ui_request_ = UiRequest::kZone;
            Say("%s: where to?", r.name);
            break;
        case v2::kNpcFieldMedic:
            Rest();
            break;
        default:
            Say("%s: stay sharp out there", r.name);
            break;
    }
}

bool Engine::CanTravel(int zone, char* why, size_t size) const {
    auto fail = [&](const char* fmt, int v) {
        if (why != nullptr && size > 0) snprintf(why, size, fmt, v);
        return false;
    };
    if (why != nullptr && size > 0) why[0] = 0;
    if (zone < 0 || zone >= v2::kZones) return fail("unknown zone", 0);
    if (zone == zone_) return fail("you are here", 0);
    const v2::MapZoneDef& dest = v2::kZoneDefs[zone];
    if (!in_safe_zone()) {
        const int camp = IndexOf(v2::CampOf(zone_def().region_id));
        if (zone != camp && zone != v2::kHubIndex) return fail("walk to a portal, or recall to camp", 0);
    }
    if (zone != v2::kHubIndex && s_.level < dest.min_lvl) return fail("Lv %d", dest.min_lvl);
    return true;
}

bool Engine::Travel(int zone) {
    char why[48];
    if (!CanTravel(zone, why, sizeof(why))) {
        Say("Can't travel: %s", why);
        return false;
    }
    EnterZone(zone, -1);
    return true;
}

// ------------------------------------------------------------------ class

AdvanceWhy Engine::CanAdvance(PlayerClass choice) const {
    const int t = s_.job_tier;
    if (t >= kJobTiers - 1) return AdvanceWhy::kMaxTier;
    if (s_.level < kTierLevel[t + 1]) return AdvanceWhy::kLevel;
    if (t == 0) {
        if (choice == PlayerClass::kNovice || static_cast<int>(choice) >= kPlayerClasses) return AdvanceWhy::kNeedClass;
        if (zone_ != v2::kHubIndex || !v2::CanSpawnNpc(zone_def())) return AdvanceWhy::kNotHub;
    } else {
        if (choice != PlayerClass::kNovice && choice != cls()) return AdvanceWhy::kBadClass;
        if (!in_safe_zone() || !v2::CanSpawnNpc(zone_def())) return AdvanceWhy::kNotSafe;
    }
    // PR D: the class quest, then the stat thresholds (stat() = what STATS shows).
    const PlayerClass c = t == 0 ? choice : cls();
    const int q = progress::AdvanceQuestOf(static_cast<int>(c), t + 1);
    if (q < 0 || !progress::Done(progress(), q)) return AdvanceWhy::kQuest;
    const progress::AdvanceReq& req = progress::kAdvanceReq[t + 1];
    if (stat(progress::PrimaryOf(c)) < req.primary) return AdvanceWhy::kStats;
    if (req.secondary > 0 && stat(progress::SecondaryOf(c)) < req.secondary) return AdvanceWhy::kStats;
    if (in_combat()) return AdvanceWhy::kCombat;
    return AdvanceWhy::kOk;
}

AdvanceChecklist Engine::Checklist(PlayerClass choice) const {
    AdvanceChecklist k;
    const int t = s_.job_tier;
    k.why = CanAdvance(choice);
    k.level = s_.level;
    k.combat = in_combat();
    if (t >= kJobTiers - 1) return k;
    k.tier_next = t + 1;
    k.cls = t == 0 ? choice : cls();
    k.level_need = kTierLevel[t + 1];
    k.hub_only = t == 0;
    k.zone_ok = v2::CanSpawnNpc(zone_def()) && (t == 0 ? zone_ == v2::kHubIndex : in_safe_zone());
    if (k.cls == PlayerClass::kNovice) return k;  // tier 1: pick a class first
    const progress::AdvanceReq& req = progress::kAdvanceReq[t + 1];
    k.primary = progress::PrimaryOf(k.cls);
    k.secondary = progress::SecondaryOf(k.cls);
    k.primary_val = stat(k.primary);
    k.primary_need = req.primary;
    k.secondary_val = stat(k.secondary);
    k.secondary_need = req.secondary;
    k.quest = progress::AdvanceQuestOf(static_cast<int>(k.cls), t + 1);
    k.quest_state = QuestState(k.quest);
    k.quest_prog = QuestProgress(k.quest);
    k.quest_count = k.quest >= 0 ? progress::kQuests[k.quest].count : 0;
    return k;
}

bool Engine::Advance(PlayerClass choice) {
    const AdvanceWhy why = CanAdvance(choice);
    if (why != AdvanceWhy::kOk) {
        Say("Can't advance: %s", AdvanceWhyText(why));
        return false;
    }
    if (s_.job_tier == 0) s_.player_class = static_cast<uint8_t>(choice);
    s_.job_tier++;
    hp_ = max_hp();
    mp_ = max_mp();
    // The hand keeps only what the new tier allows (a Novice's other-class Common).
    if (s_.weapon != kNoItem && !CanEquipItem(player_state(), v2::ItemFromKey(s_.weapon))) {
        const uint16_t key = s_.weapon;
        s_.weapon = kNoItem;
        if (AddItem(key) < 0) s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + 1));
        Push(EventType::kEquip, -1);
    }
    Push(EventType::kAdvance, s_.job_tier, s_.player_class);
    Say("Advanced: %s!", title());
    save_wanted_ = true;
    save_immediate_ = true;  // PR D.1: never held by the drawer debounce
    return true;
}

// ------------------------------------------------------------------ stats

int Engine::base_stat(Stat st) const {
    switch (st) {
        case Stat::kStr: return s_.str;
        case Stat::kDex: return s_.dex;
        case Stat::kInt: return s_.intel;
        case Stat::kLuk: return s_.luk;
        default: return 0;
    }
}

int Engine::stat(Stat st) const {
    return base_stat(st) + (st == ClassOf(cls()).main ? kTierMainStat[s_.job_tier] : 0);
}

bool Engine::AddStat(Stat st) {
    if (s_.ap == 0) {
        Say("No AP left (level up for +%d)", kApPerLevel);
        return false;
    }
    uint16_t* p = st == Stat::kStr ? &s_.str : st == Stat::kDex ? &s_.dex : st == Stat::kInt ? &s_.intel : &s_.luk;
    if (*p >= kMaxStat) return false;
    const int hp_before = max_hp(), mp_before = max_mp();
    (*p)++;
    s_.ap--;
    QuestFeed(progress::QEvent::kSpendAp);
    hp_ += max_hp() - hp_before;
    mp_ += max_mp() - mp_before;
    save_wanted_ = true;
    return true;
}

// PR D: skill-tree passives (0 with nothing learned, so older saves keep
// their numbers) and the weapon archetype's scaling bonus.
int Engine::max_hp() const {
    const int base = 50 + s_.level * 10 + stat(Stat::kStr) * 2 + kTierHp[s_.job_tier] +
                     static_cast<int>(std::min<uint32_t>(s_.athletics_xp / 100, 50));
    return base + base * progress::PassiveSum(progress(), cls(), s_.job_tier, progress::Passive::kHpPct) / 100;
}
int Engine::max_mp() const {
    const int base = 20 + s_.level * 3 + stat(Stat::kInt) * 3 + kTierMp[s_.job_tier];
    return base + base * progress::PassiveSum(progress(), cls(), s_.job_tier, progress::Passive::kMpPct) / 100;
}
int Engine::atk() const {
    const int main = stat(ClassOf(cls()).main);
    const v2::ItemId w = v2::ItemFromKey(s_.weapon);
    const progress::WeaponInfo wi = progress::WeaponInfoOf(w);
    const int base = 4 + s_.level * 2 + main * 3 / 2 + WeaponPower(w) * 2 +
                     (s_.weapon != kNoItem ? progress::ScaleBonus(wi, stat(wi.scale_stat)) : 0);
    return base + base * progress::PassiveSum(progress(), cls(), s_.job_tier, progress::Passive::kAtkPct) / 100;
}
int Engine::defense() const {
    return s_.level / 2 + stat(Stat::kDex) / 6 +
           progress::PassiveSum(progress(), cls(), s_.job_tier, progress::Passive::kDefPts);
}
int Engine::crit_pct() const {
    return std::min(60, 5 + stat(Stat::kLuk) / 5 + (care_buff_ ? kCareCritBonus : 0) +
                            progress::PassiveSum(progress(), cls(), s_.job_tier, progress::Passive::kCritPts));
}
int Engine::evade_cooldown_max() const {
    const int cut = std::min(40, progress::PassiveSum(progress(), cls(), s_.job_tier, progress::Passive::kEvadeCdPct));
    return kEvadeCooldownMs * (100 - cut) / 100;
}
int Engine::reach() const {
    const v2::ItemId w = v2::ItemFromKey(s_.weapon);
    if (s_.weapon != kNoItem && v2::ItemValid(w) && v2::IsWeapon(w.cls)) return kWeaponReach[static_cast<int>(w.cls)];
    return ClassOf(cls()).reach;
}

bool Engine::in_combat() const {
    const int hx = px_ / 1000, hy = py_ / 1000;
    for (const Mob& m : mobs_) {
        if (m.active && m.alive && std::abs(m.x / 1000 - hx) < 160 && std::abs(m.y - hy) < 40) return true;
    }
    return false;
}

int Engine::mobs_alive() const {
    int n = 0;
    for (const Mob& m : mobs_) n += m.active && m.alive ? 1 : 0;
    return n;
}
int Engine::npcs_active() const {
    int n = 0;
    for (const NpcActor& a : npcs_) n += a.active ? 1 : 0;
    return n;
}
int Engine::drops_active() const {
    int n = 0;
    for (const Drop& d : drops_) n += d.active ? 1 : 0;
    return n;
}

// ------------------------------------------------------------------ bag

PlayerState Engine::player_state() const {
    PlayerState p;
    p.cls = cls();
    p.tier = s_.job_tier;
    p.level = s_.level;
    p.weapon = s_.weapon;
    p.facing = facing_;
    p.attack_ms = attack_anim_;
    p.evade_ms = evade_ms_;
    p.walking = walking();
    p.airborne = !on_ground_ && !climbing_;
    p.climbing = climbing_;
    p.hurt = hurt_ms_ > kHurtIframeMs - 250;
    p.tick_ms = tick_ms_;
    return p;
}

bool Engine::bag_has_room(uint16_t key) const {
    const v2::ItemId id = v2::ItemFromKey(key);
    for (const InvSlot& it : s_.inv) {
        if (it.key == kNoItem) return true;
        if (!v2::IsWeapon(id.cls) && it.key == key && it.count < kMaxStack) return true;
    }
    return false;
}

int Engine::bag_used() const {
    int n = 0;
    for (const InvSlot& it : s_.inv) n += it.key != kNoItem ? 1 : 0;
    return n;
}

int Engine::AddItem(uint16_t key, int count) {
    // Audit: consumables stack on one key per rarity and HP / MP type.
    const v2::ItemId id = v2::CanonicalItem(v2::ItemFromKey(key));
    if (!v2::ItemValid(id) || count <= 0) return -1;
    key = static_cast<uint16_t>(v2::ItemKey(id));
    if (!v2::IsWeapon(id.cls)) {
        for (int i = 0; i < kInvSlots; i++) {
            if (s_.inv[i].key == key && s_.inv[i].count + count <= kMaxStack) {
                s_.inv[i].count = static_cast<uint8_t>(s_.inv[i].count + count);
                return i;
            }
        }
    }
    for (int i = 0; i < kInvSlots; i++) {
        if (s_.inv[i].key != kNoItem) continue;
        s_.inv[i] = InvSlot{key, static_cast<uint8_t>(v2::IsWeapon(id.cls) ? 1 : std::min(count, kMaxStack)), 0};
        return i;
    }
    return -1;
}

EquipWhy Engine::CanEquipSlot(int slot) const {
    if (slot < 0 || slot >= kInvSlots || s_.inv[slot].key == kNoItem) return EquipWhy::kInvalid;
    return EquipLockWhy(player_state(), v2::ItemFromKey(s_.inv[slot].key));
}

bool Engine::Equip(int slot) {
    const EquipWhy why = CanEquipSlot(slot);
    if (why != EquipWhy::kOk) {
        Say("Can't equip: %s", EquipWhyText(why));
        return false;
    }
    const uint16_t key = s_.inv[slot].key;
    if (!v2::IsWeapon(v2::ItemFromKey(key).cls)) return UseItem(slot);
    // Swap: the new weapon leaves the bag, the old one takes its slot.
    const uint16_t old = s_.weapon;
    s_.weapon = key;
    s_.inv[slot] = old != kNoItem ? InvSlot{old, 1, 0} : InvSlot{kNoItem, 0, 0};
    Push(EventType::kEquip, key);
    char name[40];
    Say("Equipped %s", ItemName(key, name, sizeof(name)));
    QuestFeed(progress::QEvent::kEquip);
    save_wanted_ = true;
    return true;
}

bool Engine::Unequip() {
    if (s_.weapon == kNoItem) return false;
    const uint16_t key = s_.weapon;
    if (AddItem(key) < 0) {
        Say("Bag full");
        return false;
    }
    s_.weapon = kNoItem;
    Push(EventType::kEquip, -1);
    save_wanted_ = true;
    return true;
}

int Engine::QuickPotion(bool mp) const {
    int best = -1, best_num = 1000;
    for (int i = 0; i < kInvSlots; i++) {
        const InvSlot& it = s_.inv[i];
        if (it.key == kNoItem || it.count == 0) continue;
        const v2::ItemId id = v2::ItemFromKey(it.key);
        if (!v2::ItemValid(id) || id.cls != v2::ItemClass::kConsumable || RestoresMp(id.num) != mp) continue;
        if (id.num < best_num) {
            best_num = id.num;
            best = i;
        }
    }
    return best;
}

int Engine::PotionCount(bool mp) const {
    int n = 0;
    for (int i = 0; i < kInvSlots; i++) {
        const InvSlot& it = s_.inv[i];
        if (it.key == kNoItem) continue;
        const v2::ItemId id = v2::ItemFromKey(it.key);
        if (v2::ItemValid(id) && id.cls == v2::ItemClass::kConsumable && RestoresMp(id.num) == mp) n += it.count;
    }
    return n;
}

bool Engine::UseItem(int slot) {
    if (slot < 0 || slot >= kInvSlots || s_.inv[slot].key == kNoItem) return false;
    const v2::ItemId id = v2::ItemFromKey(s_.inv[slot].key);
    if (v2::IsWeapon(id.cls)) return false;
    const int pct = kRestorePct[static_cast<int>(v2::RarityOfNum(id.num))];
    if (RestoresMp(id.num)) {
        mp_ = std::min(max_mp(), mp_ + max_mp() * pct / 100);
    } else {
        const int before = hp_;
        hp_ = std::min(max_hp(), hp_ + max_hp() * pct / 100);
        Push(EventType::kHeal, hp_ - before);
    }
    char name[40];
    Say("Used %s", ItemName(s_.inv[slot].key, name, sizeof(name)));
    if (--s_.inv[slot].count == 0) s_.inv[slot] = InvSlot{kNoItem, 0, 0};
    save_routine_ = true;
    return true;
}

bool Engine::GiveAnya(int slot) {
    if (slot < 0 || slot >= kInvSlots || s_.inv[slot].key == kNoItem) return false;
    if (v2::IsWeapon(v2::ItemFromKey(s_.inv[slot].key).cls)) return false;
    if (--s_.inv[slot].count == 0) s_.inv[slot] = InvSlot{kNoItem, 0, 0};
    pending_affection_ += kGiftAffection;
    s_.gifts_given++;
    Say("Anya loved it! +%d affection", kGiftAffection);
    save_wanted_ = true;
    return true;
}

int Engine::SalvageAll() {
    int n = 0, scrap = 0, coins = 0;
    for (InvSlot& it : s_.inv) {
        if (it.key == kNoItem) continue;
        const v2::ItemId id = v2::ItemFromKey(it.key);
        if (!v2::IsWeapon(id.cls)) continue;
        const v2::Rarity r = v2::RarityOfNum(id.num);
        if (!Salvageable(player_state(), id)) continue;
        scrap += r == v2::Rarity::kCommon ? 1 : r == v2::Rarity::kUncommon ? 3 : 6;
        coins += r == v2::Rarity::kCommon ? 2 : r == v2::Rarity::kUncommon ? 5 : 10;
        it = InvSlot{kNoItem, 0, 0};
        n++;
    }
    if (n == 0) {
        Say("Nothing to salvage");
        return 0;
    }
    s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + scrap));
    pending_coins_ += coins;
    Say("Salvaged %d: +%d scrap", n, scrap);
    if (scrap > 0) QuestFeed(progress::QEvent::kScrap, 0, 0, scrap);
    save_wanted_ = true;
    return n;
}

bool Engine::Rest() {
    if (!in_safe_zone()) {
        Say("Rest in a safe zone");
        return false;
    }
    hp_ = max_hp();
    mp_ = max_mp();
    Push(EventType::kHeal, 0);
    Say("Rested: HP and MP full");
    return true;
}

// ------------------------------------------------------------------ outside

int Engine::FeedSteps(uint32_t daily_steps, int day) {
    if (day != s_.steps_day) {
        s_.steps_day = day;
        s_.last_rpg_steps = 0;
    }
    if (daily_steps < s_.last_rpg_steps) {
        s_.last_rpg_steps = daily_steps;  // counter reset under us: pay nothing twice
        return 0;
    }
    const int xp = static_cast<int>(daily_steps / 100 - s_.last_rpg_steps / 100) * 10;
    s_.last_rpg_steps = daily_steps;
    if (xp > 0) {
        const int before = max_hp();
        s_.athletics_xp += static_cast<uint32_t>(xp);
        hp_ += max_hp() - before;
        save_routine_ = true;  // at most once per 100 steps
    }
    return xp;
}

int Engine::TakePendingCoins() {
    const int n = pending_coins_;
    pending_coins_ = 0;
    return n;
}

int Engine::TakePendingAffection() {
    const int n = pending_affection_;
    pending_affection_ = 0;
    return n;
}

UiRequest Engine::TakeUiRequest() {
    const UiRequest r = ui_request_;
    ui_request_ = UiRequest::kNone;
    return r;
}

void Engine::Push(EventType type, int a, int b) {
    Event& e = events_[(ev_head_ + ev_count_) % kEventQueue];
    if (ev_count_ == kEventQueue) {
        ev_head_ = (ev_head_ + 1) % kEventQueue;  // oldest dropped
    } else {
        ev_count_++;
    }
    e.type = type;
    e.a = static_cast<int16_t>(a);
    e.b = static_cast<int16_t>(b);
}

bool Engine::TakeEvent(Event& out) {
    if (ev_count_ == 0) return false;
    out = events_[ev_head_];
    ev_head_ = (ev_head_ + 1) % kEventQueue;
    ev_count_--;
    return true;
}

void Engine::Say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg_, sizeof(msg_), fmt, ap);
    va_end(ap);
    msg_seq_++;
}

uint32_t Engine::Rand() {
    uint32_t x = rng_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_ = x;
    return x;
}

int Engine::RandRange(int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(Rand() % static_cast<uint32_t>(hi - lo + 1));
}

// ================================================================== PR D progression

void Engine::QuestFeed(progress::QEvent e, int a, int b, int n) {
    progress::Block blk = progress::Get(s_);
    bool ready = false;
    if (!progress::Feed(blk, e, a, b, zone_, n, &ready)) return;
    progress::Put(s_, blk);
    save_routine_ = true;  // progress counts: throttled like kills
    if (ready) {
        for (int i = 0; i < progress::kMaxActive; i++) {
            const int q = blk.active_id[i] - 1;
            if (q < 0 || blk.active_prog[i] < progress::kQuests[q].count) continue;
            const progress::QuestDef& d = progress::kQuests[q];
            Say("Quest ready: %s (%s, %s)", d.title, kNpcRoleTable[d.giver].name, v2::kZoneDefs[d.zone].name);
            Push(EventType::kQuest, q, 2);
        }
        save_wanted_ = true;  // a finished objective is worth keeping now
    }
}

int Engine::tracked_quest() const {
    const progress::Block b = progress();
    const int q = b.tracked - 1;
    return q >= 0 && progress::ActiveSlot(b, q) >= 0 ? q : -1;
}

int Engine::active_quests() const {
    const progress::Block b = progress();
    int n = 0;
    for (uint8_t id : b.active_id) n += id != 0 ? 1 : 0;
    return n;
}

void Engine::TrackQuest(int q) {
    progress::Block b = progress::Get(s_);
    const uint8_t v = q >= 0 && q < progress::kQuestCount && progress::ActiveSlot(b, q) >= 0 ? q + 1 : 0;
    if (b.tracked == v) return;
    b.tracked = v;
    progress::Put(s_, b);
    save_routine_ = true;  // cosmetic
}

bool Engine::AcceptQuest(int q) {
    if (q < 0 || q >= progress::kQuestCount) return false;
    const progress::QuestDef& d = progress::kQuests[q];
    const progress::QState st = QuestState(q);
    if (st != progress::QState::kAvailable) {
        if (st == progress::QState::kLocked) {
            if (s_.level < d.min_level) {
                Say("%s: reach Lv %d first", d.title, d.min_level);
            } else if (d.prereq >= 0 && QuestState(d.prereq) != progress::QState::kDone) {
                Say("%s: finish \"%s\" first", d.title, progress::kQuests[d.prereq].title);
            } else {
                Say("%s: not on your path", d.title);
            }
        }
        return false;
    }
    if (zone_ != d.zone) {
        Say("Talk to the %s in %s", kNpcRoleTable[d.giver].name, v2::kZoneDefs[d.zone].name);
        return false;
    }
    progress::Block b = progress::Get(s_);
    int slot = -1;
    for (int i = 0; i < progress::kMaxActive && slot < 0; i++) {
        if (b.active_id[i] == 0) slot = i;
    }
    if (slot < 0) {
        Say("Quest log full (%d): turn in or abandon one", progress::kMaxActive);
        return false;
    }
    b.active_id[slot] = static_cast<uint8_t>(q + 1);
    b.active_prog[slot] = 0;
    // Already there / already armed: those goals count at once.
    if ((d.goal == progress::Goal::kReachZone && zone_ == d.a) ||
        (d.goal == progress::Goal::kEquip && s_.weapon != kNoItem)) {
        b.active_prog[slot] = d.count;
    }
    if (b.tracked == 0 || progress::ActiveSlot(b, b.tracked - 1) < 0) b.tracked = static_cast<uint8_t>(q + 1);
    progress::Put(s_, b);
    Push(EventType::kQuest, q, 1);
    Say("Quest accepted: %s", d.title);
    save_wanted_ = true;
    return true;
}

bool Engine::TurnInQuest(int q) {
    if (q < 0 || q >= progress::kQuestCount) return false;
    const progress::QuestDef& d = progress::kQuests[q];
    if (QuestState(q) != progress::QState::kReady) {
        Say("%s: not finished yet (%d/%d)", d.title, QuestProgress(q), d.count);
        return false;
    }
    if (zone_ != d.zone) {
        Say("Return to the %s in %s", kNpcRoleTable[d.giver].name, v2::kZoneDefs[d.zone].name);
        return false;
    }
    progress::Block b = progress::Get(s_);
    const int slot = progress::ActiveSlot(b, q);
    b.active_id[slot] = 0;
    b.active_prog[slot] = 0;
    if (d.kind == progress::QuestKind::kRepeat) {
        const int r = q - (progress::kQuestCount - 6);
        if (r >= 0 && r < 6 && b.repeats[r] < 255) b.repeats[r]++;
    } else {
        progress::SetDone(b, q);
    }
    if (b.tracked == q + 1) {
        b.tracked = 0;
        for (uint8_t id : b.active_id) {
            if (id != 0 && b.tracked == 0) b.tracked = id;  // follow the next active quest
        }
    }
    progress::Put(s_, b);
    // Rewards: EXP, scrap, a consumable stack, coins (the shared wallet's cap applies).
    const uint32_t exp = progress::RewardExp(q);
    if (d.scrap > 0) s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + d.scrap));
    if (d.item_num > 0) {
        const uint16_t key = static_cast<uint16_t>(v2::ItemKey(v2::ItemId{v2::ItemClass::kConsumable, d.item_num}));
        if (AddItem(key, d.item_count) < 0) s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + d.item_count));
    }
    pending_coins_ += d.coins;
    Push(EventType::kQuest, q, 3);
    Say("Quest done: %s  +%lu EXP", d.title, static_cast<unsigned long>(exp));
    if (exp > 0) GainExp(static_cast<int>(std::min<uint32_t>(exp, 1u << 30)));
    save_wanted_ = true;
    save_immediate_ = true;  // PR D.1: never held by the drawer debounce
    return true;
}

bool Engine::AbandonQuest(int q) {
    progress::Block b = progress::Get(s_);
    const int slot = progress::ActiveSlot(b, q);
    if (slot < 0) return false;
    b.active_id[slot] = 0;
    b.active_prog[slot] = 0;
    if (b.tracked == q + 1) b.tracked = 0;
    progress::Put(s_, b);
    Say("Quest abandoned: %s", progress::kQuests[q].title);
    save_wanted_ = true;
    return true;
}

progress::LearnWhy Engine::CanLearnSkill(int node) const {
    return progress::CanLearn(progress(), cls(), s_.job_tier, s_.level, s_.sp, node);
}

bool Engine::LearnSkill(int node) {
    const progress::LearnWhy why = CanLearnSkill(node);
    const progress::SkillNode* n = progress::NodeOf(cls(), node);
    if (why != progress::LearnWhy::kOk) {
        switch (why) {
            case progress::LearnWhy::kTier: Say("%s: job tier %d first", n->name, n->tier); break;
            case progress::LearnWhy::kLevel: Say("%s: reach Lv %d", n->name, n->level); break;
            case progress::LearnWhy::kPrereq: Say("%s: learn %s first", n->name, progress::NodeOf(cls(), n->prereq)->name); break;
            case progress::LearnWhy::kMaxRank: Say("%s: max rank", n->name); break;
            case progress::LearnWhy::kNoSp: Say("No SP left (+%d per level)", kSpPerLevel); break;
            default: break;
        }
        return false;
    }
    progress::Block b = progress::Get(s_);
    b.rank[node]++;
    progress::Put(s_, b);
    s_.sp--;
    hp_ = std::min(hp_, max_hp());
    mp_ = std::min(mp_, max_mp());
    Say("%s rank %d", n->name, SkillRank(node));
    QuestFeed(progress::QEvent::kLearnSkill);
    save_wanted_ = true;
    return true;
}

bool Engine::EquipSkill(int node) {
    // PR D.1: every refusal is named (the bind button used to fail silently,
    // so it looked dead), and tapping the bound skill again unbinds it back
    // to the innate default.
    const progress::SkillNode* n = progress::NodeOf(cls(), node);
    switch (progress::BindStateOf(progress(), cls(), s_.job_tier, node)) {
        case progress::BindState::kNotActive:
            if (n != nullptr) Say("%s is passive: always on", n->name);
            return false;
        case progress::BindState::kLearnFirst:
            Say("Learn %s first (LEARN, 1 SP)", n->name);
            return false;
        case progress::BindState::kEquipped: {
            progress::Block b = progress::Get(s_);
            if (b.skill_equip == 0 || node == progress::ActiveNode(progress::Block{}, cls(), s_.job_tier)) {
                Say("%s is on the SKILL button", n->name);
                return false;
            }
            b.skill_equip = 0;
            progress::Put(s_, b);
            const progress::SkillNode* d = progress::NodeOf(cls(), active_skill_node());
            Say("SKILL button: back to %s", d != nullptr ? d->name : "-");
            save_wanted_ = true;
            return true;
        }
        case progress::BindState::kSet: break;
    }
    progress::Block b = progress::Get(s_);
    b.skill_equip = static_cast<uint8_t>(node + 1);
    progress::Put(s_, b);
    Say("SKILL button: %s", n->name);
    save_wanted_ = true;
    return true;
}

int Engine::ResetSkills() {
    if (in_combat()) {
        Say("Not during a fight");
        return 0;
    }
    progress::Block b = progress::Get(s_);
    int refund = 0;
    for (uint8_t& r : b.rank) {
        refund += r;
        r = 0;
    }
    b.skill_equip = 0;
    progress::Put(s_, b);
    s_.sp = static_cast<uint16_t>(std::min(0xFFFF, s_.sp + refund));
    hp_ = std::min(hp_, max_hp());
    mp_ = std::min(mp_, max_mp());
    Say("Skills reset: +%d SP", refund);
    save_wanted_ = true;
    return refund;
}

int Engine::ap_spent() const {
    int n = 0;
    for (int i = 0; i < kStats; i++) n += std::max(0, base_stat(static_cast<Stat>(i)) - kBaseStat);
    return n;
}

bool Engine::ResetAp() {
    if (in_combat()) {
        Say("Not during a fight");
        return false;
    }
    const int spent = ap_spent();
    if (spent == 0) {
        Say("Nothing to reset");
        return false;
    }
    const int cost = respec_cost();
    if (s_.scrap < cost) {
        Say("RESET AP costs %d scrap (you have %u)", cost, static_cast<unsigned>(s_.scrap));
        return false;
    }
    s_.scrap = static_cast<uint16_t>(s_.scrap - cost);
    s_.str = s_.dex = s_.intel = s_.luk = kBaseStat;
    s_.ap = static_cast<uint16_t>(std::min(0xFFFF, s_.ap + spent));
    progress::Block b = progress::Get(s_);
    if (b.respecs < 255) b.respecs++;
    progress::Put(s_, b);
    hp_ = std::min(hp_, max_hp());
    mp_ = std::min(mp_, max_mp());
    Say(cost == 0 ? "AP reset (free): +%d AP" : "AP reset: +%d AP", spent);
    save_wanted_ = true;
    return true;
}

}  // namespace rpg
