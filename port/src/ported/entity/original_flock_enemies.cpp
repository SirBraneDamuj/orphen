#include "ported/entity/original_flock_enemies.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"

#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    using View = ActorEnvironment::BattleActorView;

    // ------------------------------------------------------------ constants
    //
    // Read out of SLUS_200.11. Every turn rate is the same 0.17453289 -- ten
    // degrees a frame at 32 ticks -- under its own name, because each is its
    // own word in the executable.
    inline constexpr float kTau = 6.283184051513672f; // fGpffff8fcc and its many twins
    inline constexpr float kTenDegrees = 0.17453289031982422f;
    // DAT_00352F34 / DAT_00352F38: the flinch, thirty degrees either way.
    inline constexpr float kDAT_00352f34_flinchLeft = 0.5235986709594727f;
    inline constexpr float kDAT_00352f38_flinchRight = 0.5235986709594727f;
    // DAT_00352F58: the height the dive has to clear before it splashes.
    inline constexpr float kDAT_00352f58_splashHeight = -0.800000011920929f;
    // DAT_00352F78: how far from the leader a follower is spawned.
    inline constexpr float kDAT_00352f78_followerSpread = 0.4000000059604645f;
    // fGpffff9024: 0x7D's grab reach.
    inline constexpr float kFGpffff9024_grabReach = 0.4000000059604645f;
    // fGpffff901c / DAT_00352FAC: a quarter turn, the strafe's sideways.
    inline constexpr float kQuarterTurn = 1.570796012878418f;
    // fGpffff9020: 0x7D's weave, two degrees a frame. DAT_00352FB0: its
    // strafe, one degree a frame.
    inline constexpr float kFGpffff9020_weaveRate = 0.034906577318906784f;
    inline constexpr float kDAT_00352fb0_strafeRate = 0.017453288659453392f;
    // DAT_00352F9C: the drops' arc eases off by up to 70% toward its end.
    inline constexpr float kDAT_00352f9c_dropEase = 0.699999988079071f;
    // The effect spawners' own: fGpffffaaa4 / aaa8 the debris' thirty-degree
    // splay, uGpffffaaac the splash's height, fGpffffaab4 the drops' 45-degree
    // step, fGpffffaa9c the debris' five-degree roll.
    inline constexpr float kFGpffffaaa4_debrisSplay = 0.5235986709594727f;
    inline constexpr float kFGpffffaaa8_debrisSplay = 0.5235986709594727f;
    inline constexpr float kUGpffffaaac_splashHeight = -0.699999988079071f;
    inline constexpr float kFGpffffaab4_dropStep = 0.785398006439209f;
    inline constexpr float kFGpffffaa9c_debrisRoll = 0.08726644515991211f;
    inline constexpr float kFGpffffaaa0_debrisRollTo = 3.141592025756836f;

    inline constexpr std::int16_t kFlockTypeId = 0x7C;
    inline constexpr std::int32_t kDebrisLeftTypeId = 0xAD;
    inline constexpr std::int32_t kDebrisRightTypeId = 0xAC;
    inline constexpr std::int32_t kSplashTypeId = 0x109;
    inline constexpr std::int32_t kDropTypeId = 0x10A;

    // The cues.
    inline constexpr std::uint16_t kFlockSplashCue = 0x1DA;
    inline constexpr std::uint16_t kFlockSkimCue = 0x1DB;
    inline constexpr std::uint16_t kFlockDeathCue = 0x1DC;
    inline constexpr std::uint16_t kFlockLandCue = 0x1DD;
    inline constexpr std::uint16_t kHoverMoveCue = 0x1DE;
    inline constexpr std::uint16_t kHoverGrabCue = 0x1DF;
    inline constexpr std::uint16_t kHoverDropCue = 0x1E0;
    inline constexpr std::uint16_t kHoverHitCue = 0x1E1;
    inline constexpr std::uint16_t kHoverDeathCue = 0x1E2;

    // -------------------------------------------------------------- helpers

    std::uint32_t roll(const ActorEnvironment &environment)
    {
      return environment.random ? environment.random() : 0u;
    }

    // `(short)FUN_00216868() % n` -- the few rolls compiled as a signed `div`
    // on the draw's low halfword rather than a `divu` on the whole word.
    std::int32_t signedRoll(const ActorEnvironment &environment, std::int32_t n)
    {
      return static_cast<std::int32_t>(static_cast<std::int16_t>(roll(environment))) % n;
    }

    // `(float)(rand %u n) * tau / 360`: n whole degrees, in radians.
    float randomDegrees(const ActorEnvironment &environment, std::uint32_t n)
    {
      return (static_cast<float>(roll(environment) % n) * kTau) / 360.0f;
    }

    void sound(const ActorEnvironment &environment, std::uint16_t cue, const OriginalEntity &at)
    {
      if (environment.FUN_00267d38_playSound)
      {
        environment.FUN_00267d38_playSound(cue, at);
      }
    }

    // An actor record read and written through, never cached: the flock's
    // leader, its followers and its corpse all write the same one.
    struct Record
    {
      const ActorEnvironment &environment;
      std::int32_t id;

      View read() const
      {
        View view;
        if (environment.DAT_00354eb4_battleActor)
        {
          environment.DAT_00354eb4_battleActor(id, view);
        }
        return view;
      }
      void write(const View &view) const
      {
        if (environment.DAT_00354eb4_setBattleActor && environment.DAT_00354eb4_battleActor)
        {
          View probe;
          if (environment.DAT_00354eb4_battleActor(id, probe))
          {
            environment.DAT_00354eb4_setBattleActor(id, view);
          }
        }
      }
      void busy(bool on) const
      {
        View view = read();
        view.flags38 = on ? (view.flags38 | 1u) : (view.flags38 & ~1u);
        write(view);
      }
      void setCurrent(std::uint8_t action) const
      {
        View view = read();
        view.currentAction0f = action;
        write(view);
      }
      void setPending(std::uint8_t action) const
      {
        View view = read();
        view.pendingAction0e = action;
        write(view);
      }
      // The spawn spot, world position times ten.
      float homeX() const { return static_cast<float>(read().spawnX14) / 10.0f; }
      float homeZ() const { return static_cast<float>(read().spawnZ16) / 10.0f; }
      float homeY() const { return static_cast<float>(read().spawnY18) / 10.0f; }
      // +0x1A: the per-record bonus every speed adds.
      float reach() const { return static_cast<float>(read().attackRange1a); }
    };

    OriginalEntity *slotOrNull(EntityPool &pool, std::int32_t slot)
    {
      if (slot < 0 || static_cast<std::size_t>(slot) >= pool.slotCount())
      {
        return nullptr;
      }
      return &pool.slot(static_cast<std::size_t>(slot));
    }

    // FUN_0023A958: the record's +0x2C as a pool slot, pool slot 0 when the
    // entity has no record or the record names nobody.
    std::size_t FUN_0023a958_target(const OriginalEntity &entity, const ActorEnvironment &environment)
    {
      View view;
      if (!environment.DAT_00354eb4_battleActor ||
          !environment.DAT_00354eb4_battleActor(entity.battleActorRecord198, view) ||
          view.target2c < 0 ||
          static_cast<std::size_t>(view.target2c) >= environment.entityPool->slotCount())
      {
        return 0;
      }
      return static_cast<std::size_t>(view.target2c);
    }

    float FUN_0023a4b8_bearing(const OriginalEntity &from, const OriginalEntity &to)
    {
      return std::atan2(to.positionZ24 - from.positionZ24, to.positionX20 - from.positionX20);
    }

    float FUN_0023a6a0_distance_to(const OriginalEntity &entity, float x, float z)
    {
      const float dx = x - entity.positionX20;
      const float dz = z - entity.positionZ24;
      return std::sqrt(dx * dx + dz * dz);
    }

    float FUN_0023a4e8_distance(const OriginalEntity &a, const OriginalEntity &b)
    {
      return FUN_0023a6a0_distance_to(a, b.positionX20, b.positionZ24);
    }

    // FUN_0023A6D0: ticks to cover the planar gap at `reach`, armed the way
    // every battle timer is -- n truncated to eleven bits, times 32.
    std::int16_t FUN_0023a6d0_travel_ticks(float reach, const OriginalEntity &entity, float x, float z)
    {
      const float distance = FUN_0023a6a0_distance_to(entity, x, z);
      const std::int32_t ticks = static_cast<std::int32_t>(distance / (reach / 1000.0f));
      return static_cast<std::int16_t>(static_cast<std::int32_t>(static_cast<std::uint32_t>(ticks) << 21) >> 16);
    }

    std::uint16_t countdown(std::uint16_t timer, const ActorEnvironment &environment)
    {
      return static_cast<std::uint16_t>(
          FUN_0023a678_countdown(static_cast<std::int16_t>(timer), environment.frameTicks));
    }

    // FUN_0023A320 toward +0x19C at `rate` radians per 32 ticks. Returns true
    // once the facing has arrived; otherwise steps it and returns false.
    bool turn(OriginalEntity &entity, float rate, const ActorEnvironment &environment)
    {
      const float delta = FUN_0023a320_approach_angle(
          entity.facingRadians5c, entity.battleDesiredFacing19c,
          static_cast<float>(environment.frameTicks) * rate * 0.03125f);
      if (delta == 0.0f)
      {
        return true;
      }
      entity.facingRadians5c += delta;
      return false;
    }

    // `speed * ticks / 32000` along +0x5C, added to the movement request.
    void moveForward(OriginalEntity &entity, float step)
    {
      entity.desiredDeltaX30 += step * std::cos(entity.facingRadians5c);
      entity.desiredDeltaZ34 += step * std::sin(entity.facingRadians5c);
    }

    float perTick(float speed, const ActorEnvironment &environment)
    {
      return (speed * static_cast<float>(environment.frameTicks)) / 32000.0f;
    }

    // FUN_0025BAE8(0, type) and the seven fields every enemy's state 0 copies
    // out of it (FUN_0023A518's set).
    void applyStats(OriginalEntity &entity, const ActorEnvironment &environment)
    {
      if (environment.uGpffffadf8_stats == nullptr)
      {
        return;
      }
      const auto record = environment.uGpffffadf8_stats->FUN_00229688_record(
          0, static_cast<std::int32_t>(entity.typeId00) - 0x7C);
      if (!record.has_value())
      {
        return;
      }
      const auto hitPoints = static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte06));
      entity.radius54 = record->radius0c;
      entity.height58 = record->height10;
      entity.staggerTimer12a = static_cast<std::uint16_t>(hitPoints);
      entity.attackPower12c = static_cast<std::uint16_t>(
          static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte07)));
      entity.defence12e = static_cast<std::uint16_t>(
          static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte08)));
      entity.hitVolumeRadius11c = record->radius0c;
      entity.hitVolumeHeight120 = record->height10;
      entity.maxHitPoints128 = static_cast<std::uint16_t>(hitPoints);
    }

    // FUN_00266240(x, y, z, facing, entity, 0, 0, 0): stand an entity at a
    // point and resample the floor under it.
    void FUN_00266240_place(OriginalEntity &entity,
                            float x,
                            float z,
                            float y,
                            float facing,
                            const ActorEnvironment &environment)
    {
      entity.positionX20 = x;
      entity.positionZ24 = z;
      entity.positionY28 = y;
      entity.groundHeight4c = y;
      entity.spawnParam94 = 0;
      entity.facingRadians5c = facing;
      entity.requiredTerrainMask78 = 0;
      entity.rejectTerrainMask74 = 0x04000000u;
      if (environment.terrainSurface)
      {
        const auto surface = environment.terrainSurface(
            entity.positionX20, entity.positionZ24, entity.positionY28, entity.height58,
            entity.radius54, entity.halfword04, entity.rejectTerrainMask74);
        if (surface.has_value())
        {
          entity.groundHeight4c = surface->height;
        }
      }
    }

    orphen::ported::psm2::Vec3 bonePoint(const OriginalEntity &entity,
                                         std::size_t slot,
                                         std::size_t bone,
                                         const orphen::ported::psm2::Vec3 &offset,
                                         const ActorEnvironment &environment)
    {
      if (environment.FUN_0020dc88_bone_point)
      {
        return environment.FUN_0020dc88_bone_point(slot, bone, offset);
      }
      return {entity.positionX20 + offset.x, entity.positionZ24 + offset.y,
              entity.positionY28 + offset.z};
    }

    std::size_t allocate(std::int32_t type, const ActorEnvironment &environment)
    {
      if (environment.descriptors == nullptr)
      {
        return kEntitySlotCount;
      }
      return environment.entityPool->FUN_00265e28_allocate_and_initialize(type,
                                                                          *environment.descriptors);
    }

    // ===================================================== type 0x7C

    struct Flock
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;

      bool leader() const { return (entity.flockFlags1ac & 1u) != 0; }
      Record own() const { return Record{environment, entity.battleActorRecord198}; }
      OriginalEntity *leaderEntity() const { return slotOrNull(pool, entity.flockLeader1a8); }
      // FUN_00275338: the record a follower borrows -- its leader's.
      Record shared() const
      {
        if (leader())
        {
          return own();
        }
        const OriginalEntity *head = leaderEntity();
        return Record{environment, head != nullptr ? head->battleActorRecord198 : -1};
      }
    };

    // FUN_002752F0: a speed plus the shared record's +0x1A.
    void FUN_002752f0_set_speed(Flock &s, float speed)
    {
      s.entity.flockSpeed1a0 = speed + s.shared().reach();
    }

    // FUN_00273B18, the leader's idle default.
    void FUN_00273b18_flock_idle(OriginalEntity &entity, const ActorEnvironment &environment)
    {
      entity.battleDesiredFacing19c = randomDegrees(environment, 0x168);
      entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 100u) + 0x32u) * 0x20u);
      if ((roll(environment) & 1u) == 0)
      {
        entity.flockSpeed1a0 = 10.0f;
        FUN_00225bf0_set_state_and_animation(entity, 4, 3);
      }
      else
      {
        entity.flockSpeed1a0 = 20.0f;
        FUN_00225bf0_set_state_and_animation(entity, 4, 2);
      }
      Record{environment, entity.battleActorRecord198}.setCurrent(6);
    }

    // FUN_00274400: start the dive.
    void FUN_00274400_flock_dive(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      if (s.leader())
      {
        s.own().setCurrent(2);
      }
      FUN_002752f0_set_speed(s, 60.0f);
      const std::size_t target = FUN_0023a958_target(entity, s.environment);
      entity.flockTarget1a4 = static_cast<std::int32_t>(target);
      entity.flockFlags1ac = static_cast<std::uint8_t>(entity.flockFlags1ac & 0xFBu);
      const OriginalEntity &victim = s.pool.slot(target);
      entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, victim);
      entity.fadeRamp62 = static_cast<std::uint16_t>(
          FUN_0023a6d0_travel_ticks(entity.flockSpeed1a0, entity, victim.positionX20,
                                    victim.positionZ24) +
          0xA00);
      FUN_00215e48_clear_hit_set(entity);
      FUN_00225bf0_set_state_and_animation(entity, 2, 5);
    }

    // FUN_00275070: go home.
    void FUN_00275070_flock_go_home(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const Record record = s.own();
      record.setCurrent(8);
      FUN_002752f0_set_speed(s, 50.0f);
      entity.battleDesiredFacing19c = std::atan2(record.homeZ() - entity.positionZ24,
                                                 record.homeX() - entity.positionX20);
      FUN_00225bf0_set_state_and_animation(entity, 5, 2);
    }

    // FUN_00273C10: a follower's timer ran out.
    void FUN_00273c10_flock_regroup(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      OriginalEntity *head = s.leaderEntity();
      if (head == nullptr)
      {
        return;
      }
      if (head->state60 == 2)
      {
        FUN_00274400_flock_dive(s);
        return;
      }
      if (1.0f < FUN_0023a4e8_distance(entity, *head))
      {
        const float bearing = FUN_0023a4b8_bearing(entity, *head);
        entity.battleDesiredFacing19c = bearing + randomDegrees(s.environment, 0x1E);
        FUN_002752f0_set_speed(s, 30.0f);
      }
      else
      {
        entity.battleDesiredFacing19c = head->facingRadians5c + randomDegrees(s.environment, 0x1E);
        entity.flockSpeed1a0 =
            head->flockSpeed1a0 + Record{s.environment, head->battleActorRecord198}.reach();
      }
      entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(s.environment) % 0x32u) + 10u) * 0x20u);
      FUN_00225bf0_set_state_and_animation(entity, 8, 3);
    }

    // FUN_00273DE0, the leader's action table.
    void FUN_00273de0_flock_action(Flock &s, std::int16_t action)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      switch (action)
      {
      case 1:
        FUN_00225bf0_set_state_and_animation(entity, 0, 0);
        s.own().setCurrent(1);
        return;
      case 0x11:
        FUN_00225bf0_set_state_and_animation(entity, 9, 0);
        s.own().setCurrent(0x11);
        return;
      case 6:
      {
        entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, s.pool.slot(0));
        entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 100u) + 100u) * 0x20u);
        FUN_00225bf0_set_state_and_animation(entity, 1, (roll(environment) & 1u) == 0 ? 1 : 0);
        s.own().setCurrent(6);
        return;
      }
      case 2:
        FUN_00274400_flock_dive(s);
        return;
      case 7:
      {
        if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
        {
          const float lead = FUN_0023a4b8_bearing(entity, s.pool.slot(0));
          if ((roll(environment) & 1u) == 0)
          {
            entity.battleDesiredFacing19c = lead - randomDegrees(environment, 0x2D);
          }
          else
          {
            entity.battleDesiredFacing19c = lead + randomDegrees(environment, 0x2D);
          }
          entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 100u) + 100u) * 0x20u);
        }
        else
        {
          entity.battleDesiredFacing19c = std::atan2(entity.velocityZ40 - entity.positionZ24,
                                                     entity.velocityX3c - entity.positionX20);
        }
        if ((roll(environment) & 1u) == 0)
        {
          entity.flockSpeed1a0 = 20.0f;
          FUN_00225bf0_set_state_and_animation(entity, 3, 3);
        }
        else
        {
          entity.flockSpeed1a0 = 10.0f;
          FUN_00225bf0_set_state_and_animation(entity, 3, 2);
        }
        s.own().setCurrent(7);
        return;
      }
      case 8:
        FUN_00275070_flock_go_home(s);
        return;
      default:
        return;
      }
    }

    // FUN_00273A10, the leader's action check. True is the original's 1:
    // out of the fight, skip the damage.
    bool FUN_00273a10_flock_action_check(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        return true;
      }
      const Record record = s.own();
      View view = record.read();
      if (view.pendingAction0e != 0)
      {
        view.flags38 |= 1u;
        record.write(view);
        const std::uint8_t action = view.pendingAction0e;
        switch (action)
        {
        case 1:
        case 2:
        case 6:
        case 7:
        case 8:
        case 0x11:
          FUN_00273de0_flock_action(s, action);
          break;
        case 0x0A:
          FUN_00225bf0_set_state_and_animation(entity, 1, 0);
          record.setCurrent(0x0A);
          return true;
        case 0x0B:
          record.setCurrent(0x0B);
          return false;
        default:
          // FUN_002681C0's "kind(%d) NOT SCR-COMMAND(%d)".
          break;
        }
        record.setPending(0);
        return false;
      }
      if ((view.flags38 & 1u) != 0)
      {
        return false;
      }
      FUN_00273b18_flock_idle(entity, s.environment);
      return false;
    }

    // FUN_002E9D50: one of the two halves a 0x7C breaks into.
    void FUN_002e9d50_spawn_debris(const OriginalEntity &entity,
                                   std::int32_t type,
                                   const orphen::ported::psm2::Vec3 &at,
                                   const ActorEnvironment &environment)
    {
      const std::size_t piece = allocate(type, environment);
      if (piece >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &debris = environment.entityPool->slot(piece);
      debris.groundHeight4c = entity.groundHeight4c;
      debris.previousGroundHeight50 = entity.previousGroundHeight50;
      debris.facingRadians5c = type == kDebrisLeftTypeId
                                   ? entity.facingRadians5c - kFGpffffaaa4_debrisSplay
                                   : entity.facingRadians5c + kFGpffffaaa8_debrisSplay;
      debris.scale14c = 1.0f;
      debris.scaleZ150 = 1.0f;
      debris.fadeRamp62 = 0x3C0;
      debris.halfword04 = static_cast<std::uint16_t>(debris.halfword04 | 0x11u);
      debris.positionX20 = at.x;
      debris.animationA0 = 0;
      debris.positionZ24 = at.y;
      debris.positionY28 = at.z;
    }

    // FUN_002E9E30: the splash a dive leaves on the water.
    void FUN_002e9e30_spawn_splash(float scale, const OriginalEntity &entity,
                                   const ActorEnvironment &environment)
    {
      const std::size_t piece = allocate(kSplashTypeId, environment);
      if (piece >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &splash = environment.entityPool->slot(piece);
      splash.groundHeight4c = entity.groundHeight4c;
      splash.animationA0 = 0;
      splash.scale14c = scale;
      splash.previousGroundHeight50 = entity.previousGroundHeight50;
      splash.scaleZ150 = scale;
      splash.positionX20 = entity.positionX20;
      splash.positionY28 = kUGpffffaaac_splashHeight;
      splash.positionZ24 = entity.positionZ24;
    }

    // FUN_00273610: the damage drain. True is the original's 1 -- "frozen,
    // skip the state this frame".
    bool FUN_00273610_flock_damage(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      if (FUN_0023a068_freeze_gate(entity, environment.frameTicks))
      {
        return true;
      }
      if (entity.pendingDamageBe == 0)
      {
        return false;
      }
      if (s.leader())
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFFEu);
      }
      const std::int32_t remaining = static_cast<std::int32_t>(entity.staggerTimer12a) -
                                     static_cast<std::int32_t>(entity.pendingDamageBe);
      entity.staggerTimer12a = static_cast<std::uint16_t>(remaining);

      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        if (signedRoll(environment, 0x0F) == 1)
        {
          sound(environment, kFlockDeathCue, entity);
        }
        entity.halfword04 = static_cast<std::uint16_t>((entity.halfword04 & 0xFFF7u) | 0x10u);
        if (entity.hitFlagsC2 == 0)
        {
          const auto at = bonePoint(entity, s.slot, 0, {0.0f, 0.0f, 0.0f}, environment);
          FUN_002e9d50_spawn_debris(entity, kDebrisLeftTypeId, at, environment);
          FUN_002e9d50_spawn_debris(entity, kDebrisRightTypeId, at, environment);
          entity.scale14c = 0.0f;
          entity.scaleZ150 = 0.0f;
        }
        FUN_00225bf0_set_state_and_animation(entity, 6, 6);

        if (s.leader())
        {
          // :58-108, the hand-over. Slots 10..255, in order; the first live
          // follower of this leader is promoted, the rest follow it.
          const Record record = s.own();
          OriginalEntity *promoted = nullptr;
          std::int32_t promotedSlot = -1;
          for (std::size_t other = 10; other < s.pool.slotCount() && other < 0x100; ++other)
          {
            OriginalEntity &candidate = s.pool.slot(other);
            if (candidate.typeId00 != kFlockTypeId || &candidate == &entity ||
                static_cast<std::int16_t>(candidate.staggerTimer12a) < 1 ||
                candidate.flockLeader1a8 != static_cast<std::int32_t>(s.slot))
            {
              continue;
            }
            if (promoted == nullptr)
            {
              candidate.byte95 = entity.byte95;
              candidate.flockFlags1ac = 1;
              candidate.flockLeader1a8 = static_cast<std::int32_t>(other);
              // 0x11 first, so FUN_0023F8B8 keeps the record's action bytes.
              record.setPending(0x11);
              if (environment.FUN_0023f8b8_bind_battle_actor)
              {
                candidate.battleActorRecord198 = environment.FUN_0023f8b8_bind_battle_actor(other);
              }
              FUN_00273b18_flock_idle(candidate, environment);
              record.setPending(0);
              FUN_00266240_place(candidate, record.homeX(), record.homeZ(), record.homeY(),
                                 entity.facingRadians5c, environment);
              if (environment.FUN_002d8948_attach_cursor)
              {
                environment.FUN_002d8948_attach_cursor(other);
              }
              promoted = &candidate;
              promotedSlot = static_cast<std::int32_t>(other);
            }
            else
            {
              candidate.flockLeader1a8 = promotedSlot;
              candidate.flockFlags1ac = 2;
              FUN_00225bf0_set_state_and_animation(candidate, 8, 3);
              FUN_00266240_place(candidate, promoted->positionX20, promoted->positionZ24,
                                 promoted->positionY28, entity.facingRadians5c, environment);
            }
          }
          record.busy(false);
        }
      }
      else if (environment.DAT_003551f8_sceneEntry == 0x0E || (roll(environment) & 1u) == 0)
      {
        // The flinch. Entry 0x0E never draws the coin and always turns right.
        entity.facingRadians5c -= kDAT_00352f38_flinchRight;
      }
      else
      {
        entity.facingRadians5c += kDAT_00352f34_flinchLeft;
      }
      entity.pendingDamageBe = 0;
      entity.hitFlagsC2 = 0;
      return false;
    }

    // FUN_002751A8: three followers, each at a fresh random angle 0.4 out.
    // The angle is written into the *leader's* own +0x5C each time, and the
    // follower copies it.
    void FUN_002751a8_spawn_followers(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      for (int index = 0; index < 3; ++index)
      {
        const std::size_t followerSlot = allocate(kFlockTypeId, s.environment);
        if (followerSlot >= kEntitySlotCount)
        {
          continue;
        }
        const float angle =
            (static_cast<float>(roll(s.environment) % 0x15Eu) * kTau) / 360.0f;
        entity.facingRadians5c = angle;
        OriginalEntity &follower = s.pool.slot(followerSlot);
        // FUN_002662E0.
        follower.positionX20 = std::cos(angle) * kDAT_00352f78_followerSpread + entity.positionX20;
        follower.positionZ24 = std::sin(angle) * kDAT_00352f78_followerSpread + entity.positionZ24;
        follower.positionY28 = entity.positionY28;
        follower.groundHeight4c = entity.positionY28;
        follower.flockFlags1ac = 2;
        follower.flockLeader1a8 = static_cast<std::int32_t>(s.slot);
        follower.facingRadians5c = entity.facingRadians5c;
      }
    }

    // State 0, FUN_002740C0.
    void FUN_002740c0_flock_init(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      entity.scale14c = 1.0f;
      entity.scaleZ150 = 1.0f;
      applyStats(entity, s.environment);
      entity.battleDesiredFacing19c = entity.facingRadians5c;
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 8u);
      FUN_00216078_fill_attack_records(kFlockTypeId, DAT_00573758_enemy7cAttacks(), s.environment);
      if (entity.flockLeader1a8 < 0)
      {
        entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 | 1u);
        if (s.environment.FUN_0023f8b8_bind_battle_actor)
        {
          entity.battleActorRecord198 = s.environment.FUN_0023f8b8_bind_battle_actor(s.slot);
        }
        FUN_002751a8_spawn_followers(s);
        entity.flockFlags1ac = 1;
        FUN_00225bf0_set_state_and_animation(entity, 1, 0);
      }
      else
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
        FUN_00225bf0_set_state_and_animation(entity, 8, 3);
      }
    }

    // State 1, FUN_00274350.
    void FUN_00274350_flock_hold(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const Record record = s.own();
      record.busy(true);
      entity.fadeRamp62 = countdown(entity.fadeRamp62, s.environment);
      if (entity.fadeRamp62 == 0)
      {
        record.busy(false);
        return;
      }
      turn(entity, kTenDegrees, s.environment); // DAT_00352F50
    }

    // State 2, FUN_002744A8: the dive.
    void FUN_002744a8_flock_dive(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      if (s.leader())
      {
        s.own().busy(true);
      }
      if (entity.animationA0 == 5)
      {
        turn(entity, kTenDegrees, environment); // DAT_00352F54
        if (entity.timelineCursorA8 == 2 && (entity.flags06 & 4u) != 0)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        }
        if ((entity.flags06 & 0x10u) != 0)
        {
          if (const OriginalEntity *victim = slotOrNull(s.pool, entity.flockTarget1a4);
              victim != nullptr &&
              victim->positionY28 + victim->height58 * 0.5f <= entity.positionY28)
          {
            entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
          }
          FUN_002752f0_set_speed(s, 40.0f);
          entity.desiredDeltaY38 += perTick(entity.flockSpeed1a0, environment);
          if ((entity.collisionFlags0c & 4u) != 0)
          {
            entity.desiredDeltaY38 += entity.height58;
          }
        }
        if ((entity.flags06 & 1u) != 0)
        {
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
          FUN_00225bc8_set_animation(entity, 4);
        }
        if (kDAT_00352f58_splashHeight <= entity.positionY28 && (entity.flockFlags1ac & 4u) == 0)
        {
          FUN_002e9e30_spawn_splash(1.0f, entity, environment);
          entity.flockFlags1ac = static_cast<std::uint8_t>(entity.flockFlags1ac | 4u);
          sound(environment, kFlockSplashCue, entity);
        }
        return;
      }
      if (entity.animationA0 != 4)
      {
        return;
      }
      if (signedRoll(environment, 0x14) == 1)
      {
        sound(environment, kFlockSkimCue, entity);
      }
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 == 0 || (entity.collisionFlags0c & 0x4066u) != 0)
      {
        const Record shared = s.shared();
        FUN_00266240_place(entity, shared.homeX(), shared.homeZ(), shared.homeY(),
                           entity.facingRadians5c, environment);
        if (!s.leader())
        {
          FUN_00225bf0_set_state_and_animation(entity, 8, 2);
        }
        else
        {
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFFEu);
          s.own().busy(false);
        }
        return;
      }
      FUN_002ef510_effect_hit_test(entity, s.slot, DAT_00573758_enemy7cAttacks().record[0],
                                   environment); // FUN_00275118
      FUN_002752f0_set_speed(s, 60.0f);
      moveForward(entity, perTick(entity.flockSpeed1a0, environment));
    }

    // State 3, FUN_00274820: action 7.
    void FUN_00274820_flock_wander(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      const Record record = s.own();
      float step = ((entity.flockSpeed1a0 + record.reach()) *
                    static_cast<float>(environment.frameTicks)) /
                   32000.0f;
      record.busy(true);
      if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
      {
        entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
        if (entity.fadeRamp62 == 0)
        {
          FUN_00275070_flock_go_home(s);
          return;
        }
      }
      else
      {
        const float distance = FUN_0023a6a0_distance_to(entity, entity.velocityX3c, entity.velocityZ40);
        if (distance <= entity.radius54)
        {
          entity.velocityX3c = 0.0f;
          entity.velocityZ40 = 0.0f;
          record.busy(false);
          return;
        }
        if (distance < step)
        {
          step = distance;
        }
      }
      if (!turn(entity, kTenDegrees, environment)) // fGpffff8fec
      {
        return;
      }
      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.battleDesiredFacing19c = entity.facingRadians5c + kTenDegrees;
      }
      if ((entity.flags06 & 2u) == 0)
      {
        moveForward(entity, step);
      }
    }

    // State 4, FUN_002749E8: the leader's idle drift.
    void FUN_002749e8_flock_drift(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      const Record record = s.own();
      record.busy(true);
      if (entity.fadeRamp62 == 0)
      {
        record.busy(false);
        return;
      }
      if (!turn(entity, kTenDegrees, environment)) // fGpffff8ff0
      {
        return;
      }
      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.battleDesiredFacing19c = entity.facingRadians5c + randomDegrees(environment, 10);
      }
      const float homeX = record.homeX();
      const float homeZ = record.homeZ();
      const float away = std::hypot(homeZ - entity.positionZ24, homeX - entity.positionX20);
      if (2.0f < away)
      {
        const float bearing = std::atan2(homeZ - entity.positionZ24, homeX - entity.positionX20);
        entity.flockSpeed1a0 = 20.0f;
        entity.battleDesiredFacing19c = bearing + randomDegrees(environment, 0x1E);
      }
      moveForward(entity, perTick(entity.flockSpeed1a0 + record.reach(), environment));
    }

    // State 5, FUN_00274C78: action 8, go home.
    void FUN_00274c78_flock_return(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      const Record record = s.own();
      record.busy(true);
      const float homeX = record.homeX();
      const float homeZ = record.homeZ();
      const float distance = FUN_0023a6a0_distance_to(entity, homeX, homeZ);
      if (distance <= entity.radius54)
      {
        entity.positionX20 = homeX;
        record.busy(false);
        entity.positionZ24 = homeZ;
        return;
      }
      if (!turn(entity, kTenDegrees, environment)) // fGpffff8ffc
      {
        return;
      }
      entity.battleDesiredFacing19c =
          (entity.collisionFlags0c & 0x62u) != 0
              ? entity.facingRadians5c + kTenDegrees
              : std::atan2(homeZ - entity.positionZ24, homeX - entity.positionX20);
      float step = perTick(entity.flockSpeed1a0, environment);
      if (distance < step)
      {
        step = distance;
      }
      moveForward(entity, step);
    }

    // State 6, FUN_00274E28: the death.
    void FUN_00274e28_flock_death(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      if (s.leader())
      {
        s.own().busy(true);
      }
      if ((entity.collisionFlags0c & 1u) == 0)
      {
        moveForward(entity, perTick(entity.flockSpeed1a0, environment));
        return;
      }
      if ((entity.flags06 & 1u) == 0)
      {
        return;
      }
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x0801u);
      if (s.leader())
      {
        sound(environment, kFlockLandCue, entity);
      }
      else if (signedRoll(environment, 0x0F) == 1)
      {
        sound(environment, kFlockLandCue, entity);
      }
    }

    // State 8, FUN_00274F60: a follower.
    void FUN_00274f60_flock_follow(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 == 0)
      {
        FUN_00273c10_flock_regroup(s);
        return;
      }
      if (!turn(entity, kTenDegrees, environment)) // fGpffff9000
      {
        return;
      }
      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.battleDesiredFacing19c = entity.facingRadians5c + kTenDegrees;
      }
      moveForward(entity, perTick(entity.flockSpeed1a0, environment));
    }

    // State 9, FUN_00274218: action 0x11, fade in.
    void FUN_00274218_flock_fade_in(Flock &s)
    {
      OriginalEntity &entity = s.entity;
      const ActorEnvironment &environment = s.environment;
      const Record record = s.own();
      record.busy(true);
      if ((entity.halfword08 & 1u) != 0)
      {
        entity.fadeRamp62 = 300;
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);
        entity.flockFlags1ae = static_cast<std::uint16_t>(entity.flockFlags1ae | 1u);
        const float bearing = FUN_0023a4b8_bearing(entity, s.pool.slot(0));
        entity.battleDesiredFacing19c = bearing;
        entity.facingRadians5c = bearing;
      }
      const std::uint32_t level =
          static_cast<std::uint32_t>(static_cast<std::int16_t>(entity.fadeRamp62) / 100);
      entity.fadeLevel134 = static_cast<std::uint8_t>(level);
      if (0x32u < (level & 0xFFu) && (entity.flockFlags1ae & 1u) != 0)
      {
        entity.flockFlags1ae = static_cast<std::uint16_t>(entity.flockFlags1ae & 0xFFFEu);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
      }
      entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 + environment.frameTicks * 2u);
      if (0x319C < static_cast<std::int16_t>(entity.fadeRamp62))
      {
        entity.fadeLevel134 = 0;
        if (environment.FUN_002d8948_attach_cursor)
        {
          environment.FUN_002d8948_attach_cursor(s.slot);
        }
        FUN_00225bf0_set_state_and_animation(entity, 1, 1);
        record.setCurrent(6);
        entity.fadeRamp62 = 0;
        record.busy(false);
      }
    }

    bool flock_dispatch(Flock &s)
    {
      switch (s.entity.state60)
      {
      case 0: FUN_002740c0_flock_init(s); return true;
      case 1: FUN_00274350_flock_hold(s); return true;
      case 2: FUN_002744a8_flock_dive(s); return true;
      case 3: FUN_00274820_flock_wander(s); return true;
      case 4: FUN_002749e8_flock_drift(s); return true;
      case 5: FUN_00274c78_flock_return(s); return true;
      case 6: FUN_00274e28_flock_death(s); return true;
      case 7: return true; // `jr ra`
      case 8: FUN_00274f60_flock_follow(s); return true;
      case 9: FUN_00274218_flock_fade_in(s); return true;
      default: return false;
      }
    }

    // ===================================================== type 0x7D

    struct Hover
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;

      Record own() const { return Record{environment, entity.battleActorRecord198}; }
    };

    // FUN_00276B08: lay a Bezier home and take state 6.
    void FUN_00276b08_hover_go_home(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const Record record = h.own();
      record.setCurrent(8);
      entity.flockSpeed1a0 = 50.0f;
      const float homeX = record.homeX();
      const float homeZ = record.homeZ();
      const float homeY = record.homeY();
      entity.battleDesiredFacing19c =
          std::atan2(homeZ - entity.positionZ24, homeX - entity.positionX20);
      entity.flockArcX1b0 = {{entity.positionX20, homeX, homeX}};
      entity.flockArcZ1bc = {{entity.positionZ24, homeZ, homeZ}};
      entity.flockArcY1c8 = {{entity.positionY28, entity.positionY28, homeY}};
      entity.fadeRamp62 = static_cast<std::uint16_t>(
          FUN_0023a6d0_travel_ticks(entity.flockSpeed1a0 + record.reach(), entity, homeX, homeZ));
      entity.flockArcProgress1d4 = 0.0f;
      FUN_00225bf0_set_state_and_animation(entity, 6, 3);
    }

    // FUN_002756E8, the action table.
    void FUN_002756e8_hover_action(Hover &h, std::int16_t action)
    {
      OriginalEntity &entity = h.entity;
      const ActorEnvironment &environment = h.environment;
      const Record record = h.own();
      if (action == 1)
      {
        FUN_00225bf0_set_state_and_animation(entity, 0, 0);
        record.setCurrent(1);
        return;
      }
      if (action == 6)
      {
        const std::size_t target = FUN_0023a958_target(entity, environment);
        entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, h.pool.slot(target));
        entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 100u) + 100u) * 0x20u);
        FUN_00225bf0_set_state_and_animation(entity, 1, 0);
        record.setCurrent(6);
        return;
      }
      if (action == 5)
      {
        action = (roll(environment) & 1u) == 0 ? 2 : 3;
      }
      if (action == 2 || action == 3)
      {
        const std::size_t target = FUN_0023a958_target(entity, environment);
        entity.flockTarget1a4 = static_cast<std::int32_t>(target);
        const OriginalEntity &victim = h.pool.slot(target);
        entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, victim);
        const float speed = action == 2 ? 40.0f : 80.0f;
        entity.flockSpeed1a0 = speed;
        entity.fadeRamp62 = static_cast<std::uint16_t>(FUN_0023a6d0_travel_ticks(
            record.reach() + speed, entity, victim.positionX20, victim.positionZ24));
        FUN_00225bf0_set_state_and_animation(entity, static_cast<std::uint16_t>(action), 3);
        entity.flockFlags1ac = 0;
        record.setCurrent(static_cast<std::uint8_t>(action));
        return;
      }
      if (action == 7)
      {
        entity.flockSpeed1a0 = 10.0f;
        if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
        {
          const float lead = FUN_0023a4b8_bearing(entity, h.pool.slot(0));
          if ((roll(environment) & 1u) == 0)
          {
            entity.battleDesiredFacing19c = lead - randomDegrees(environment, 0x2D);
          }
          else
          {
            entity.battleDesiredFacing19c = lead + randomDegrees(environment, 0x2D);
          }
          entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 100u) + 100u) * 0x20u);
        }
        else
        {
          entity.battleDesiredFacing19c = std::atan2(entity.velocityZ40 - entity.positionZ24,
                                                     entity.velocityX3c - entity.positionX20);
        }
        FUN_00225bf0_set_state_and_animation(entity, 4, 0);
        record.setCurrent(7);
        return;
      }
      if (action == 8)
      {
        FUN_00276b08_hover_go_home(h);
      }
    }

    // FUN_00275620, the idle default.
    void FUN_00275620_hover_idle(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const ActorEnvironment &environment = h.environment;
      if ((roll(environment) & 1u) != 0)
      {
        FUN_002756e8_hover_action(h, 6);
        return;
      }
      const std::size_t target = FUN_0023a958_target(entity, environment);
      entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, h.pool.slot(target));
      entity.flockSpeed1a0 = 10.0f;
      entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 100u) + 0x32u) * 0x20u);
      FUN_00225bf0_set_state_and_animation(entity, 5, (roll(environment) & 1u) == 0 ? 5 : 4);
      h.own().setCurrent(7);
    }

    // FUN_00275510, the action check.
    bool FUN_00275510_hover_action_check(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        return true;
      }
      const Record record = h.own();
      View view;
      if (!h.environment.DAT_00354eb4_battleActor ||
          !h.environment.DAT_00354eb4_battleActor(record.id, view))
      {
        return false;
      }
      if (view.pendingAction0e != 0)
      {
        view.flags38 |= 1u;
        record.write(view);
        const std::uint8_t action = view.pendingAction0e;
        switch (action)
        {
        case 1:
        case 2:
        case 3:
        case 5:
        case 6:
        case 7:
        case 8:
          FUN_002756e8_hover_action(h, action);
          break;
        case 0x0A:
          FUN_00225bf0_set_state_and_animation(entity, 1, 0);
          record.setCurrent(0x0A);
          return true;
        case 0x0B:
          record.setCurrent(0x0B);
          return false;
        default:
          break;
        }
        record.setPending(0);
        return false;
      }
      if ((view.flags38 & 1u) != 0)
      {
        return false;
      }
      FUN_00275620_hover_idle(h);
      return false;
    }

    // FUN_002E9FD8: eight drops from bone 2, each arcing to a point on a ring
    // round the victim's feet.
    void FUN_002e9fd8_spawn_drops(Hover &h, const OriginalEntity &victim)
    {
      const ActorEnvironment &environment = h.environment;
      const auto mouth = bonePoint(h.entity, h.slot, 2, {0.0f, -0.5f, 0.0f}, environment);
      const auto degrees = static_cast<float>((roll(environment) % 0x5Au) * 0x28u);
      float angle = (degrees * kTau) / 360.0f;
      const float radius = static_cast<float>((roll(environment) % 10u) * 5u) / 100.0f + 0.5f;
      for (int index = 0; index < 8; ++index)
      {
        const std::size_t dropSlot = allocate(kDropTypeId, environment);
        if (dropSlot >= kEntitySlotCount)
        {
          return;
        }
        OriginalEntity &drop = h.pool.slot(dropSlot);
        drop.animationA0 = 0;
        drop.groundHeight4c = h.entity.groundHeight4c;
        drop.previousGroundHeight50 = h.entity.previousGroundHeight50;
        drop.scaleZ150 = 1.0f;
        drop.scale14c = 1.0f;
        drop.positionX20 = mouth.x;
        drop.positionZ24 = mouth.y;
        drop.positionY28 = mouth.z;
        const float endX = victim.positionX20 + radius * std::cos(angle);
        const float endZ = victim.positionZ24 + radius * std::sin(angle);
        drop.dropArcX198 = {{mouth.x, endX, endX}};
        drop.dropArcZ1a4 = {{mouth.y, endZ, endZ}};
        drop.dropArcY1b0 = {{mouth.z, mouth.z + radius, victim.positionY28}};
        drop.dropProgress1c0 = 0.0f;
        drop.fadeRamp62 =
            static_cast<std::uint16_t>((((roll(environment) % 3u) * 10u) + 0x46u) * 0x20u);
        angle += kFGpffffaab4_dropStep;
      }
    }

    void walkArc(OriginalEntity &entity,
                 float t,
                 const std::array<float, 3> &x,
                 const std::array<float, 3> &z,
                 const std::array<float, 3> &y)
    {
      entity.desiredDeltaX30 += FUN_0023a990_bezier(t, x) - entity.positionX20;
      entity.desiredDeltaZ34 += FUN_0023a990_bezier(t, z) - entity.positionZ24;
      entity.desiredDeltaY38 += FUN_0023a990_bezier(t, y) - entity.positionY28;
    }

    // State 0, FUN_00275A48.
    void FUN_00275a48_hover_init(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      entity.scale14c = 1.0f;
      entity.scaleZ150 = 1.0f;
      applyStats(entity, h.environment);
      entity.battleDesiredFacing19c = entity.facingRadians5c;
      entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 | 1u);
      FUN_00225bf0_set_state_and_animation(entity, 1, 0);
      FUN_00216078_fill_attack_records(static_cast<std::int16_t>(entity.typeId00),
                                       DAT_00573768_enemy7dAttacks(), h.environment);
      if (h.environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = h.environment.FUN_0023f8b8_bind_battle_actor(h.slot);
      }
    }

    // State 1, FUN_00275B58.
    void FUN_00275b58_hover_hold(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const Record record = h.own();
      record.busy(true);
      if (!turn(entity, kTenDegrees, h.environment)) // fGpffff9014
      {
        return;
      }
      entity.fadeRamp62 = countdown(entity.fadeRamp62, h.environment);
      if (entity.fadeRamp62 == 0)
      {
        record.busy(false);
      }
    }

    // State 2, FUN_00275C00: the grab.
    void FUN_00275c00_hover_grab(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const ActorEnvironment &environment = h.environment;
      OriginalEntity *victim = slotOrNull(h.pool, entity.flockTarget1a4);
      if (victim == nullptr)
      {
        victim = &h.pool.slot(0);
      }
      const Record record = h.own();
      record.busy(true);
      const float ticks = static_cast<float>(environment.frameTicks);
      const std::uint8_t phase = entity.flockFlags1ac;

      if (phase == 0)
      {
        if (!turn(entity, kTenDegrees, environment)) // fGpffff9018
        {
          return;
        }
        entity.flockFlags1ac =
            0.0f <= (victim->positionY28 + victim->height58 * 0.5f) - entity.positionY28 ? 2 : 1;
        return;
      }

      if (phase == 1)
      {
        if (!(entity.positionY28 <= victim->positionY28 + victim->height58 * 0.5f))
        {
          entity.desiredDeltaY38 -= (ticks * 5.0f) / 32000.0f;
        }
      }
      else if (phase == 2)
      {
        if (!(victim->positionY28 + victim->height58 * 0.5f <= entity.positionY28))
        {
          entity.desiredDeltaY38 += (ticks * 5.0f) / 32000.0f;
        }
      }

      if (phase == 1 || phase == 2)
      {
        if (FUN_0023a4e8_distance(entity, *victim) < 3.0f)
        {
          // Close enough: lay the lunge, from here to the victim's bone 10,
          // peaking 2.0 above the higher end.
          const auto grip = bonePoint(*victim, static_cast<std::size_t>(entity.flockTarget1a4 < 0
                                                                            ? 0
                                                                            : entity.flockTarget1a4),
                                      10, {0.0f, 0.0f, 0.0f}, environment);
          const float startX = entity.positionX20;
          const float startZ = entity.positionZ24;
          const float startY = entity.positionY28;
          const float dx = grip.x - startX;
          const float dz = grip.y - startZ;
          const float heading = std::atan2(dz, dx);
          const float length = std::hypot(dx, dz);
          entity.flockArcX1b0 = {{startX, startX + length * 0.5f * std::cos(heading), grip.x}};
          entity.flockArcZ1bc = {{startZ, startZ + length * 0.5f * std::sin(heading), grip.y}};
          entity.flockArcY1c8 = {{startY, (startY <= grip.z ? grip.z : startY) + 2.0f, grip.z}};
          entity.flockArcProgress1d4 = 0.0f;
          FUN_00225bc8_set_animation(entity, 1);
          entity.flockFlags1ac = 3;
          return;
        }
        // Still far: weave toward it, the animation leaning with the weave.
        const float weave = std::sin(entity.flockPhase1a8) * 2.0f;
        if (0.0f < weave)
        {
          FUN_00225bc8_set_animation(entity, 4);
        }
        else if (weave < 0.0f)
        {
          FUN_00225bc8_set_animation(entity, 5);
        }
        else
        {
          FUN_00225bc8_set_animation(entity, 0);
          entity.flockPhase1a8 = 0.0f;
        }
        const float forward = ((entity.flockSpeed1a0 + record.reach()) * ticks) / 32000.0f;
        const float side = entity.facingRadians5c + kQuarterTurn; // fGpffff901c
        entity.desiredDeltaX30 += forward * std::cos(entity.facingRadians5c);
        entity.desiredDeltaZ34 += forward * std::sin(entity.facingRadians5c);
        const float sideways = ((record.reach() + 10.0f) * ticks) / 32000.0f;
        entity.desiredDeltaX30 += sideways * std::cos(side) * weave;
        entity.desiredDeltaZ34 += sideways * std::sin(side) * weave;
        entity.flockPhase1a8 += ticks * kFGpffff9020_weaveRate * 0.03125f;
      }
      else if (phase == 3 && entity.animationA0 == 1)
      {
        const float t = entity.flockArcProgress1d4 / 2880.0f;
        if (t < 1.0f)
        {
          walkArc(entity, t, entity.flockArcX1b0, entity.flockArcZ1bc, entity.flockArcY1c8);
        }
        entity.flockArcProgress1d4 += ticks;
        if ((entity.flags06 & 1u) == 0)
        {
          return;
        }
        const float reach = std::hypot(victim->positionZ24 - entity.positionZ24,
                                       victim->positionX20 - entity.positionX20);
        if (reach <= kFGpffff9024_grabReach && (victim->battleFlags96 & 4u) == 0)
        {
          victim->battleFlags96 = static_cast<std::uint8_t>(victim->battleFlags96 | 4u);
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
          FUN_00225bc8_set_animation(entity, 2);
          entity.fadeRamp62 = 0x0C80;
          return;
        }
        FUN_00276b08_hover_go_home(h);
        return;
      }

      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 != 0)
      {
        return;
      }
      if (entity.animationA0 == 2)
      {
        FUN_00216128_direct_hit(entity, h.slot, *victim, DAT_00573768_enemy7dAttacks().record[0],
                                environment);
        victim->battleFlags96 = static_cast<std::uint8_t>(victim->battleFlags96 & 0xFBu);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
      }
      FUN_00276b08_hover_go_home(h);
    }

    // State 3, FUN_00276208: the drops.
    void FUN_00276208_hover_drops(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const ActorEnvironment &environment = h.environment;
      OriginalEntity *victim = slotOrNull(h.pool, entity.flockTarget1a4);
      if (victim == nullptr)
      {
        victim = &h.pool.slot(0);
      }
      const Record record = h.own();
      record.busy(true);
      if (!turn(entity, kTenDegrees, environment)) // DAT_00352F98
      {
        return;
      }
      const float ticks = static_cast<float>(environment.frameTicks);
      const std::uint8_t phase = entity.flockFlags1ac;
      if (phase == 0)
      {
        // Lay the arc: to 2.0 short of the victim on this side, ending 1.5
        // above its feet.
        const float away = std::atan2(entity.positionZ24 - victim->positionZ24,
                                      entity.positionX20 - victim->positionX20);
        const float endX = victim->positionX20 + std::cos(away) + std::cos(away);
        const float endZ = victim->positionZ24 + std::sin(away) + std::sin(away);
        entity.flockArcX1b0 = {{entity.positionX20, endX, endX}};
        entity.flockArcZ1bc = {{entity.positionZ24, endZ, endZ}};
        entity.flockArcY1c8 = {{entity.positionY28, entity.positionY28, victim->positionY28 + 1.5f}};
        entity.flockFlags1ac = 1;
        entity.flockArcProgress1d4 = 0.0f;
        return;
      }
      if (phase == 1)
      {
        if (entity.animationA0 == 3)
        {
          float t = entity.flockArcProgress1d4 /
                    static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62));
          if (t < 1.0f)
          {
            walkArc(entity, t, entity.flockArcX1b0, entity.flockArcZ1bc, entity.flockArcY1c8);
          }
          else if ((entity.flags06 & 1u) != 0)
          {
            FUN_00225bc8_set_animation(entity, 10);
            entity.flockArcProgress1d4 = 0.0f;
            entity.fadeRamp62 = 0x0C80;
            sound(environment, kHoverDropCue, entity);
          }
          if (kDAT_00352f9c_dropEase < t)
          {
            t = kDAT_00352f9c_dropEase;
          }
          entity.flockArcProgress1d4 += ticks - t * ticks * 0.03125f;
          return;
        }
        // Animation 10: a drop volley every 160 ticks, and phase 2 when the
        // clip comes round.
        const auto left = FUN_0023a678_countdown(
            static_cast<std::int16_t>(static_cast<std::int32_t>(entity.flockArcProgress1d4)),
            environment.frameTicks);
        entity.flockArcProgress1d4 = static_cast<float>(left);
        if (entity.flockArcProgress1d4 == 0.0f)
        {
          FUN_002e9fd8_spawn_drops(h, *victim);
          entity.flockArcProgress1d4 = 160.0f;
        }
        if ((entity.flags06 & 1u) != 0)
        {
          entity.flockFlags1ac = 2;
          entity.fadeRamp62 = 0x0640;
        }
        return;
      }
      if (phase == 2)
      {
        entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
        if (entity.fadeRamp62 == 0)
        {
          FUN_00216128_direct_hit(entity, h.slot, *victim, DAT_00573768_enemy7dAttacks().record[1],
                                  environment);
          FUN_00276b08_hover_go_home(h);
        }
      }
    }

    // State 4, FUN_00276518: action 7.
    void FUN_00276518_hover_wander(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const ActorEnvironment &environment = h.environment;
      const Record record = h.own();
      record.busy(true);
      if (!turn(entity, kTenDegrees, environment)) // DAT_00352FA0
      {
        return;
      }
      if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
      {
        entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
        if (entity.fadeRamp62 == 0)
        {
          FUN_00276b08_hover_go_home(h);
          return;
        }
      }
      else if (FUN_0023a6a0_distance_to(entity, entity.velocityX3c, entity.velocityZ40) <=
               entity.radius54)
      {
        entity.velocityX3c = 0.0f;
        entity.velocityZ40 = 0.0f;
        record.busy(false);
        return;
      }
      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.battleDesiredFacing19c = entity.facingRadians5c + kTenDegrees; // DAT_00352FA4
      }
      moveForward(entity, perTick(entity.flockSpeed1a0 + record.reach(), environment));
    }

    // State 5, FUN_002766B8: strafe.
    void FUN_002766b8_hover_strafe(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const ActorEnvironment &environment = h.environment;
      const Record record = h.own();
      record.busy(true);
      if (!turn(entity, kTenDegrees, environment)) // DAT_00352FA8
      {
        return;
      }
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 == 0)
      {
        record.busy(false);
        return;
      }
      const float step = perTick(entity.flockSpeed1a0, environment);
      const float weave = std::sin(entity.flockPhase1a8) * 2.0f;
      if (0.0f < weave)
      {
        FUN_00225bc8_set_animation(entity, 4);
      }
      else if (weave < 0.0f)
      {
        FUN_00225bc8_set_animation(entity, 5);
      }
      else
      {
        FUN_00225bc8_set_animation(entity, 0);
        entity.flockPhase1a8 = 0.0f;
      }
      const float side = entity.facingRadians5c + kQuarterTurn; // DAT_00352FAC
      entity.desiredDeltaX30 += step * std::cos(side) * weave;
      entity.desiredDeltaZ34 += step * std::sin(side) * weave;
      entity.flockPhase1a8 +=
          static_cast<float>(environment.frameTicks) * kDAT_00352fb0_strafeRate * 0.03125f;
    }

    // State 6, FUN_00276868: fly home.
    void FUN_00276868_hover_return(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      const ActorEnvironment &environment = h.environment;
      const Record record = h.own();
      record.busy(true);
      if (!turn(entity, kTenDegrees, environment)) // fGpffff9044
      {
        return;
      }
      const float t = entity.flockArcProgress1d4 /
                      static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62));
      if (t < 1.0f)
      {
        walkArc(entity, t, entity.flockArcX1b0, entity.flockArcZ1bc, entity.flockArcY1c8);
      }
      else
      {
        record.busy(false);
        entity.positionX20 = record.homeX();
        entity.positionZ24 = record.homeZ();
        entity.positionY28 = record.homeY();
      }
      entity.flockArcProgress1d4 += static_cast<float>(environment.frameTicks);
    }

    // State 7, FUN_00276A08: the death.
    void FUN_00276a08_hover_death(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7u);
      h.own().busy(true);
      if (entity.animationA0 == 4 && (entity.flags06 & 4u) != 0)
      {
        sound(h.environment, kHoverDeathCue, entity);
      }
      const std::uint16_t flags = entity.flags06;
      if ((flags & 1u) != 0 && (flags & 0x10u) == 0)
      {
        entity.flags06 = static_cast<std::uint16_t>(flags | 0x10u);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x0801u);
      }
    }

    // State 8, FUN_00276A98: the stagger.
    void FUN_00276a98_hover_hit(Hover &h)
    {
      OriginalEntity &entity = h.entity;
      h.own().busy(true);
      if (entity.timelineCursorA8 == 4 && (entity.flags06 & 4u) != 0)
      {
        sound(h.environment, kHoverHitCue, entity);
      }
      if ((entity.flags06 & 1u) != 0)
      {
        FUN_00276b08_hover_go_home(h);
      }
    }

    bool hover_dispatch(Hover &h)
    {
      switch (h.entity.state60)
      {
      case 0: FUN_00275a48_hover_init(h); return true;
      case 1: FUN_00275b58_hover_hold(h); return true;
      case 2: FUN_00275c00_hover_grab(h); return true;
      case 3: FUN_00276208_hover_drops(h); return true;
      case 4: FUN_00276518_hover_wander(h); return true;
      case 5: FUN_002766b8_hover_strafe(h); return true;
      case 6: FUN_00276868_hover_return(h); return true;
      case 7: FUN_00276a08_hover_death(h); return true;
      case 8: FUN_00276a98_hover_hit(h); return true;
      default: return false;
      }
    }
  } // namespace

  void FUN_00273980_flock7c(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    Flock s{entity, slot, environment, *environment.entityPool};
    entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFF9u);

    // :8-26. A leader asks its record what to do and only takes damage when
    // the check says it is still in the fight; a follower always takes it; an
    // entity that is neither -- state 0 has not run yet -- goes straight to
    // its state.
    bool takeDamage = false;
    if ((entity.flockFlags1ac & 1u) != 0)
    {
      takeDamage = !FUN_00273a10_flock_action_check(s);
    }
    else
    {
      takeDamage = (entity.flockFlags1ac & 2u) != 0;
    }
    if (takeDamage && FUN_00273610_flock_damage(s))
    {
      return;
    }

    const std::uint16_t state = entity.state60;
    const bool implemented = flock_dispatch(s);
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(kPTR_FUN_00325818_enemy7cStates,
                                                                      kEnemy7cStateCount, state),
                              implemented);
  }

  void FUN_00275358_hover7d(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    Hover h{entity, slot, environment, *environment.entityPool};

    if (!FUN_00275510_hover_action_check(h))
    {
      if (FUN_0023a068_freeze_gate(entity, environment.frameTicks))
      {
        return;
      }
      if (entity.pendingDamageBe != 0)
      {
        const std::int32_t remaining = static_cast<std::int32_t>(entity.staggerTimer12a) -
                                       static_cast<std::int32_t>(entity.pendingDamageBe);
        entity.staggerTimer12a = static_cast<std::uint16_t>(remaining);
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
          FUN_00225bf0_set_state_and_animation(entity, 7, (roll(environment) & 1u) == 0 ? 7 : 6);
        }
        else
        {
          FUN_00225bf0_set_state_and_animation(entity, 8, (roll(environment) & 1u) == 0 ? 9 : 8);
        }
        entity.hitFlagsC2 = 0;
        entity.pendingDamageBe = 0;
      }
    }

    const std::uint16_t state = entity.state60;
    const bool implemented = hover_dispatch(h);
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(kPTR_FUN_00325840_enemy7dStates,
                                                                      kEnemy7dStateCount, state),
                              implemented);

    // :61-75, two cues off the motion.
    if (entity.desiredDeltaY38 != 0.0f && signedRoll(environment, 5) == 1)
    {
      sound(environment, kHoverMoveCue, entity);
    }
    if (entity.animationA0 == 2 &&
        static_cast<std::int16_t>(entity.timelineCursorA8) % 6 == 0 &&
        (entity.flags06 & 4u) != 0)
    {
      sound(environment, kHoverGrabCue, entity);
    }
  }

  void LAB_002e9bd0_flock_debris(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment)
  {
    const float ticks = static_cast<float>(environment.frameTicks);
    const float roll = FUN_0023a320_approach_angle(entity.rotationY158, kFGpffffaaa0_debrisRollTo,
                                                   ticks * kFGpffffaa9c_debrisRoll * 0.03125f);
    if (roll != 0.0f)
    {
      entity.rotationY158 += roll;
    }

    if (entity.animationA0 == 0)
    {
      // 0x002E9C40: the halfword timer, run down unclamped, and a strictly
      // negative result -- or anything solid -- ends the flight. The new
      // animation is stored straight into +0xA0.
      entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 - environment.frameTicks);
      if (static_cast<std::int16_t>(entity.fadeRamp62) < 0 ||
          (entity.collisionFlags0c & 0x4006u) != 0 || (entity.collisionFlags0c & 0xE0u) != 0)
      {
        entity.animationA0 = 1;
        return;
      }
    }
    else if (entity.animationA0 == 1 && (entity.flags06 & 1u) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }

    const float speed = (ticks * 30.0f) / 32000.0f;
    entity.desiredDeltaX30 += speed * std::cos(entity.facingRadians5c);
    entity.desiredDeltaZ34 += speed * std::sin(entity.facingRadians5c);
    entity.desiredDeltaY38 -= (ticks * 10.0f) / 32000.0f;
  }

  void FUN_00239e80_end_on_clip(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment)
  {
    if ((entity.flags06 & 1u) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
    }
  }

  void FUN_002e9ea0_hover_drop(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment)
  {
    const float t =
        entity.dropProgress1c0 / static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62));
    if (!(t < 1.0f))
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    if (0.5f < t)
    {
      entity.scale14c = t * 3.0f;
      entity.scaleZ150 = t * 3.0f;
    }
    if ((entity.collisionFlags0c & 0x40E6u) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    walkArc(entity, t, entity.dropArcX198, entity.dropArcZ1a4, entity.dropArcY1b0);
    entity.dropProgress1c0 += static_cast<float>(environment.frameTicks);
  }

} // namespace orphen::ported::entity
