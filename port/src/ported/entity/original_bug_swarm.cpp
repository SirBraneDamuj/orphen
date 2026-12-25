#include "ported/entity/original_bug_swarm.h"

#include "ported/battle/battle_tables.h"
#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_element_object.h"
#include "ported/entity/original_hit_test.h"
#include "ported/entity/original_plume_pool.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/render/original_view_projection.h"

#include <cmath>
#include <optional>

namespace orphen::ported::entity
{
  namespace
  {
    using namespace battle_enemy;
    using orphen::ported::model::FUN_00216690_wrap_angle;
    using orphen::ported::psm2::Vec3;

    inline constexpr std::int32_t kRiderTypeId = 0x192;
    inline constexpr std::int16_t kBugTypeId = 0x87;
    inline constexpr std::uint16_t kSwarmCue = 0x200;
    inline constexpr std::uint16_t kKind2Cue = 0x1FE;

    // The rider's, uGpffffa840 up to uGpffffa860.
    inline constexpr float kUGpffffa840_blastRise = 0.0010000000474974513f;
    inline constexpr float kFGpffffa844_targetHeight = 0.6000000238418579f;
    inline constexpr float kFGpffffa848_chaseRate = 0.0006000000284984708f;
    inline constexpr float kFGpffffa84c_circleRate = 0.0006108651286922395f;
    inline constexpr float kFGpffffa850_climbRate = 0.03500000014901161f;
    inline constexpr float kFGpffffa854_arrived = 0.800000011920929f;
    inline constexpr float kUGpffffa858_dustedRise = 0.0010000000474974513f;
    inline constexpr float kUGpffffa85c_dustedSize = 0.15000000596046448f;
    inline constexpr float kUGpffffa860_riderBody = 0.009999999776482582f;

    // The bugs', DAT_00353468 up to fGpffff9538.
    inline constexpr float kDAT_0035346c_bugScale = 0.30000001192092896f;
    inline constexpr float kFGpffff9500_overLead = 1.2999999523162842f;
    inline constexpr float kFGpffff9504_quarterTurn = 1.570796012878418f;
    inline constexpr float kFGpffff9508_leaderTurn = 0.0006108651286922395f;
    inline constexpr float kWobbleLimit = 0.034906577318906784f; // fGpffff950c/9510/9530/9534
    inline constexpr float kTau = 6.283184051513672f;            // fGpffff9514/9538/953c, DAT_003534BC
    inline constexpr float kWobbleEase = 0.0005235986318439245f; // fGpffff9518/951c
    inline constexpr float kFGpffff9520_speedDivisor = 100000.0f;
    inline constexpr float kFGpffff9524_contact = 0.15000000596046448f;
    inline constexpr float kFGpffff9528_dustHeight = 0.10000000149011612f;
    inline constexpr float kUGpffff952c_dustFall = -0.029999999329447746f;

    // The dust's.
    inline constexpr float kDAT_003534b0_halfPi = 1.570796012878418f;
    inline constexpr float kDAT_003534b4_phaseRate = 0.017453288659453392f;
    inline constexpr float kDAT_003534b8_drift = 0.004999999888241291f;
    inline constexpr float kDAT_00325ad8_half = 0.014999999664723873f;

    void setPosition(OriginalEntity &entity, const Vec3 &at)
    {
      entity.positionX20 = at.x;
      entity.positionZ24 = at.y;
      entity.positionY28 = at.z;
    }

    std::optional<Vec3> samplePath(const OriginalEntity &rider, const ActorEnvironment &environment)
    {
      if (!environment.FUN_00266ce8_sample_path || rider.riderLap1bc == 0)
      {
        return std::nullopt;
      }
      return environment.FUN_00266ce8_sample_path(
          rider.riderPath1b8,
          static_cast<float>(rider.riderTicks1c0) / static_cast<float>(rider.riderLap1bc));
    }

    void lap(OriginalEntity &rider, const ActorEnvironment &environment)
    {
      rider.riderTicks1c0 += static_cast<std::int32_t>(environment.frameTicks);
      if (rider.riderLap1bc < rider.riderTicks1c0)
      {
        rider.riderTicks1c0 = 0;
      }
      if (const auto at = samplePath(rider, environment))
      {
        setPosition(rider, *at);
      }
      rider.groundHeight4c = rider.positionY28;
      rider.previousGroundHeight50 = rider.positionY28;
    }

    // DAT_0031D7B0's block with this party id, FUN_00247DE0: is its member
    // swinging or casting, or about to?
    bool memberIsActing(std::uint8_t partyId, const ActorEnvironment &environment)
    {
      if (!environment.DAT_0031d7b0_battleMember || !environment.DAT_0031d3c8_battleTableWord)
      {
        return false;
      }
      ActorEnvironment::BattleMemberView member;
      for (std::uint32_t index = 0; environment.DAT_0031d7b0_battleMember(index, member); ++index)
      {
        const std::uint32_t block = orphen::ported::battle::BattleTables::controlBlock(index);
        if ((environment.DAT_0031d3c8_battleTableWord(block) & 0xFFu) != partyId)
        {
          continue;
        }
        const auto acting = [](std::uint8_t action) {
          return static_cast<std::uint8_t>(action + 0x7Cu) < 0x0Fu; // 0x84..0x92
        };
        return acting(member.pendingAction0e) || acting(member.currentAction0f);
      }
      return false;
    }

    void openPlume(float rise, float size, float x, float z, float y,
                   const ActorEnvironment &environment)
    {
      if (environment.DAT_00355b6c_plumes == nullptr)
      {
        return;
      }
      PlumeEmitterSpawn plume{};
      plume.riseSpeed = rise;
      plume.size = size;
      plume.x = x;
      plume.y = z;
      plume.z = y;
      plume.burstCount = 1;
      plume.lifeUnits = 0x46;
      plume.cycles = 0;
      plume.mode = 1;
      environment.DAT_00355b6c_plumes->FUN_0021f6e8_open_emitter(plume);
    }

    // FUN_002D7D18:122-150. The dust under the target goes off.
    void detonate(OriginalEntity &rider,
                  std::size_t slot,
                  const OriginalEntity &target,
                  const ActorEnvironment &environment)
    {
      FUN_002d6ce0_spawn_burst(0.5f, 1.0f, 1, target.positionX20, target.positionZ24,
                               target.positionY28, environment);
      rider.riderFuse1c8 = 0;
      openPlume(kUGpffffa840_blastRise, 0.5f, target.positionX20, target.positionZ24,
                target.positionY28, environment);
      rider.descriptorFlags02 = static_cast<std::uint16_t>(rider.descriptorFlags02 | 0x2000u);
      orphen::ported::resource::HitParameters blast;
      if (environment.DAT_00354d6c_hitParameters != nullptr)
      {
        blast = environment.DAT_00354d6c_hitParameters->FUN_00216078_record(kBugTypeId, 0)
                    .value_or(orphen::ported::resource::HitParameters{});
      }
      blast.reaction = 0x1E;
      const std::array<float, 6> box{target.positionX20 - 1.5f, target.positionX20 + 1.5f,
                                     target.positionZ24 - 1.5f, target.positionZ24 + 1.5f,
                                     target.positionY28,        target.positionY28 + 0.5f};
      FUN_00215e48_clear_hit_set(rider);
      if (environment.hitTest != nullptr)
      {
        FUN_00215ac8_box_hit_test(rider, slot, box, blast, *environment.hitTest);
      }
    }

    // Action 8: straight back to where the lap was broken off.
    void rejoinPath(OriginalEntity &rider,
                    const Record &record,
                    bool justOrdered,
                    const ActorEnvironment &environment)
    {
      using orphen::ported::battle::FUN_00248e48_arm_timer;
      using orphen::ported::battle::FUN_00248e58_step_timer;
      if (justOrdered)
      {
        record.setPending(0);
        const Vec3 at = samplePath(rider, environment)
                            .value_or(Vec3{rider.positionX20, rider.positionZ24, rider.positionY28});
        const auto milli = static_cast<std::int16_t>(static_cast<std::int32_t>(
            std::hypot(at.x - rider.positionX20, at.y - rider.positionZ24) * 1000.0f));
        rider.fadeRamp62 = static_cast<std::uint16_t>(FUN_00248e48_arm_timer(milli / 32));
        // A zero timer divides by zero here and is spent before the quotient
        // is ever used.
        if (rider.fadeRamp62 != 0)
        {
          const float ticks = static_cast<float>(rider.fadeRamp62);
          rider.riderStep1a0 = {(at.x - rider.positionX20) / ticks,
                                (at.y - rider.positionZ24) / ticks,
                                (at.z - rider.positionY28) / ticks};
        }
      }
      rider.fadeRamp62 = FUN_00248e58_step_timer(rider.fadeRamp62,
                                                 static_cast<std::uint16_t>(environment.frameTicks));
      if (rider.fadeRamp62 == 0)
      {
        if (const auto at = samplePath(rider, environment))
        {
          setPosition(rider, *at);
        }
        record.setPending(7);
        return;
      }
      const float ticks = static_cast<float>(environment.frameTicks);
      rider.positionX20 += rider.riderStep1a0[0] * ticks;
      rider.positionZ24 += rider.riderStep1a0[1] * ticks;
      rider.positionY28 += rider.riderStep1a0[2] * ticks;
    }

    // FUN_002D7D18.
    void FUN_002d7d18_rider_fight(OriginalEntity &rider,
                                  std::size_t slot,
                                  const ActorEnvironment &environment)
    {
      EntityPool &pool = *environment.entityPool;
      const Record record{environment, rider.riderRecord1cc};
      View view = record.read();
      rider.halfword04 = static_cast<std::uint16_t>(rider.halfword04 | 0xBu);
      rider.halfword08 = static_cast<std::uint16_t>(rider.halfword08 & 0xFFF9u);
      view.flags38 |= 0x10u;

      const std::uint32_t odds =
          view.currentAction0f == 2 || view.currentAction0f == 6 ? 800u : 0x960u;
      const auto bugs = static_cast<std::int16_t>(rider.staggerTimer12a);
      if (0 < bugs && roll(environment) % odds < static_cast<std::uint32_t>(bugs))
      {
        sound(environment, kSwarmCue, rider);
      }
      const bool justOrdered = view.pendingAction0e != 0;
      if (justOrdered)
      {
        view.currentAction0f = view.pendingAction0e;
      }
      view.flags38 &= ~1u;

      const std::int32_t lure =
          environment.iGpffffb5c8_lure != nullptr ? *environment.iGpffffb5c8_lure : -1;
      if (lure >= 0 && static_cast<std::size_t>(lure) < kEntitySlotCount)
      {
        const OriginalEntity &fire = pool.slot(static_cast<std::size_t>(lure));
        rider.positionX20 = fire.positionX20;
        rider.positionZ24 = fire.positionZ24;
        rider.positionY28 = fire.positionY28 + 0.5f;
        view.flags38 |= 1u;
        record.write(view);
        return;
      }
      record.write(view);

      if (view.currentAction0f == 7)
      {
        record.setPending(0);
        lap(rider, environment);
        return;
      }
      if (view.currentAction0f == 8)
      {
        rejoinPath(rider, record, justOrdered, environment);
      }

      // The record's +0x2C is read as an entity whatever it holds; with nobody
      // named the original reads the memory before the pool.
      if (view.target2c < 0 || static_cast<std::size_t>(view.target2c) >= kEntitySlotCount)
      {
        return;
      }
      const OriginalEntity &target = pool.slot(static_cast<std::size_t>(view.target2c));
      const bool attacking = static_cast<std::uint8_t>(view.currentAction0f - 2u) < 4u;
      if (rider.riderFuse1c8 != 0)
      {
        rider.riderFuse1c8 = orphen::ported::battle::FUN_00248e58_step_timer(
            rider.riderFuse1c8, static_cast<std::uint16_t>(environment.frameTicks));
        if (memberIsActing(static_cast<std::uint8_t>(target.byte95), environment))
        {
          detonate(rider, slot, target, environment);
          if (attacking)
          {
            record.setPending(8);
          }
          return;
        }
      }
      if (!attacking)
      {
        return;
      }

      const float ticks = static_cast<float>(environment.frameTicks);
      const float atX = std::cos(rider.facingRadians5c) * 0.5f + target.positionX20;
      const float atZ = std::sin(rider.facingRadians5c) * 0.5f + target.positionZ24;
      const float atY = target.positionY28 + target.height58 * kFGpffffa844_targetHeight;
      const float bearing = std::atan2(atZ - rider.positionZ24, atX - rider.positionX20);
      rider.positionX20 += ticks * kFGpffffa848_chaseRate * std::cos(bearing);
      rider.positionZ24 += ticks * kFGpffffa848_chaseRate * std::sin(bearing);
      rider.facingRadians5c =
          FUN_00216690_wrap_angle(rider.facingRadians5c + ticks * kFGpffffa84c_circleRate);
      if (rider.positionY28 < atY)
      {
        rider.positionY28 += ticks * kFGpffffa850_climbRate;
      }

      if (record.read().pendingAction0e != 0)
      {
        // Still on its way: nothing counts until it is within reach.
        if (std::hypot(target.positionX20 - rider.positionX20,
                       target.positionZ24 - rider.positionZ24) < kFGpffffa854_arrived)
        {
          record.setPending(0);
          rider.riderDusted1c4 = 0;
        }
        return;
      }
      rider.riderDusted1c4 += static_cast<std::uint32_t>(
          static_cast<std::int32_t>(static_cast<std::int16_t>(rider.state60)));
      rider.state60 = 0;
      if (9 < rider.riderDusted1c4)
      {
        if (signedRoll(environment, 0x1E) < 5)
        {
          sound(environment, kSwarmCue, rider);
        }
        rider.riderDusted1c4 = 0;
        rider.riderFuse1c8 =
            static_cast<std::uint16_t>(orphen::ported::battle::FUN_00248e48_arm_timer(0x96));
        openPlume(kUGpffffa858_dustedRise, kUGpffffa85c_dustedSize, rider.positionX20,
                  rider.positionZ24, target.positionY28, environment);
      }
    }

    // ================================================================ bugs

    // FUN_0023EBA0(+0x95, 1) + 0xC, kept in +0x1A8. -1 when there is none.
    std::int32_t bugRecord(OriginalEntity &bug, const ActorEnvironment &environment)
    {
      if (bug.bugRecord1a8 < 0 && environment.FUN_0023eba0_find_record)
      {
        const std::uint32_t found =
            environment.FUN_0023eba0_find_record(static_cast<std::uint8_t>(bug.byte95), true);
        bug.bugRecord1a8 = found != 0 ? static_cast<std::int32_t>(found) : -1;
      }
      return bug.bugRecord1a8;
    }

    std::uint32_t pathOf(const OriginalEntity &bug, const ActorEnvironment &environment)
    {
      return environment.DAT_00354fb4_path_of
                 ? environment.DAT_00354fb4_path_of(static_cast<std::uint8_t>(bug.byte95))
                 : 0u;
    }

    // State 0, FUN_00287660.
    void FUN_00287660_bug_init(OriginalEntity &bug, const ActorEnvironment &environment)
    {
      EntityPool &pool = *environment.entityPool;
      // The bugs never bind: the record with their id belongs to the rider.
      bug.deferredBattleBind = false;
      bug.bugSpeed19c = 60.0f;
      bug.bugWobble1a0 = 0.0f;
      bug.bugTimer1a4 = 0;
      bug.bugRecord1a8 = -1;
      bug.bugRider1a6 = -1;
      FUN_00225bf0_set_state_and_animation(bug, 1, 2);
      bug.halfword04 = static_cast<std::uint16_t>(bug.halfword04 | 0xBu);
      bug.halfword08 = static_cast<std::uint16_t>(bug.halfword08 & 0xFFF9u);
      bug.battleFlags96 = static_cast<std::uint8_t>(bug.battleFlags96 | 1u);
      bug.spawnParam94 = 1;
      bug.scale14c = kDAT_0035346c_bugScale;
      bug.scaleZ150 = kDAT_0035346c_bugScale;
      applyStats(bug, environment);
      // FUN_00216078 three times into 0x00573A20/24/28, which nothing reads:
      // the rider looks record 0 up again when it needs it.

      const std::uint32_t path = pathOf(bug, environment);
      const int count = path != 0 ? environment.actorPathByte(path, 2) : 0;
      for (int index = 0; index < count - 1; ++index)
      {
        const std::size_t copy = allocate(bug.typeId00, environment);
        if (copy < kEntitySlotCount)
        {
          pool.slot(copy) = bug;
          pool.slot(copy).spawnParam94 = static_cast<std::uint8_t>(index + 2);
        }
      }
    }

    // State 1, FUN_00287800.
    void FUN_00287800_bug_fly(OriginalEntity &bug, const ActorEnvironment &environment)
    {
      EntityPool &pool = *environment.entityPool;
      const float ticks = static_cast<float>(environment.frameTicks);
      if (bug.bugRider1a6 < 0)
      {
        // FUN_002473A0: the slot in the path record's first byte, 0 for none.
        const std::uint32_t path = pathOf(bug, environment);
        const int rider = path != 0 ? environment.actorPathByte(path, 0) : 0;
        bug.bugRider1a6 = static_cast<std::int16_t>(rider != 0 ? rider : -1);
        if (0 < rider)
        {
          OriginalEntity &body = pool.slot(static_cast<std::size_t>(rider));
          body.staggerTimer12a = bug.staggerTimer12a;
          body.attackPower12c = bug.attackPower12c;
          body.defence12e = bug.defence12e;
        }
      }
      const Record record{environment, bugRecord(bug, environment)};
      const auto own = static_cast<std::int16_t>(static_cast<std::int8_t>(bug.spawnParam94));

      std::size_t follow = 0;
      if (bug.bugRider1a6 < 0)
      {
        const float over = pool.slot(0).positionY28 + kFGpffff9500_overLead;
        bug.positionY28 = over;
        bug.groundHeight4c = over;
        bug.previousGroundHeight50 = over;
      }
      else
      {
        follow = static_cast<std::size_t>(bug.bugRider1a6);
        const OriginalEntity &rider = pool.slot(follow);
        const float eased = bug.positionY28 + (rider.positionY28 - bug.positionY28) / ticks;
        bug.previousGroundHeight50 = eased;
        bug.positionY28 = eased;
        bug.groundHeight4c = eased;
        if (record.valid() && record.read().attackRange1a == own)
        {
          // The leader: on the rider, half a unit out, going round.
          bug.positionX20 = rider.positionX20;
          bug.positionZ24 = rider.positionZ24;
          const float out = bug.facingRadians5c - kFGpffff9504_quarterTurn;
          bug.desiredDeltaX30 += std::cos(out) * 0.5f;
          bug.desiredDeltaZ34 += std::sin(out) * 0.5f;
          bug.facingRadians5c =
              FUN_00216690_wrap_angle(bug.facingRadians5c + ticks * kFGpffff9508_leaderTurn);
          return;
        }
      }
      if (record.valid())
      {
        View view = record.read();
        if (view.attackRange1a == 0)
        {
          view.attackRange1a = own;
          record.write(view);
        }
      }

      bug.halfword08 = static_cast<std::uint16_t>(bug.halfword08 & 0xFFF9u);
      bug.halfword04 = static_cast<std::uint16_t>(bug.halfword04 | 0xBu);
      if (bug.bugTimer1a4 != 0)
      {
        bug.bugTimer1a4 = countdown(bug.bugTimer1a4, environment);
      }
      (void)roll(environment); // drawn and dropped
      if (bug.bugWobble1a0 <= kWobbleLimit && -kWobbleLimit <= bug.bugWobble1a0)
      {
        const auto degrees =
            static_cast<std::int32_t>((roll(environment) & 0xFFFFu) % 0x50u) - 0x28;
        bug.bugWobble1a0 = (static_cast<float>(degrees) * kTau) / 360.0f;
      }
      bug.bugWobble1a0 = FUN_00216690_wrap_angle(bug.bugWobble1a0);
      if (0.0f < bug.bugWobble1a0)
      {
        bug.bugWobble1a0 -= ticks * kWobbleEase;
      }
      else if (bug.bugWobble1a0 < 0.0f)
      {
        bug.bugWobble1a0 += ticks * kWobbleEase;
      }

      const float step = (bug.bugSpeed19c * ticks) / kFGpffff9520_speedDivisor;
      OriginalEntity &target = pool.slot(follow);
      const float bearing = FUN_0023a4b8_bearing(bug, target);
      if (FUN_0023a4e8_distance(bug, target) < kFGpffff9524_contact)
      {
        if (roll(environment) % 0x14u == 1u)
        {
          if (environment.DAT_00573a30_swarmDust != nullptr)
          {
            environment.DAT_00573a30_swarmDust->FUN_00287cc0_spawn(
                kUGpffff952c_dustFall, bug.positionX20, bug.positionZ24,
                bug.positionY28 + kFGpffff9528_dustHeight, 1, 0x1E, 300, 1, 0,
                environment.frameTicks, environment.random);
          }
          target.state60 = static_cast<std::uint16_t>(target.state60 + 1u);
        }
      }
      else
      {
        bug.facingRadians5c = bearing + bug.bugWobble1a0;
      }
      moveForward(bug, step);
      if (bug.bugWobble1a0 <= kWobbleLimit && -kWobbleLimit <= bug.bugWobble1a0)
      {
        const std::int32_t degrees = static_cast<std::int32_t>(roll(environment)) % 0x168 - 0xB4;
        bug.bugTimer1a4 = 0xA0;
        bug.bugWobble1a0 = (static_cast<float>(degrees) * kTau) / 360.0f;
      }
      if ((bug.collisionFlags0c & 0x62u) != 0)
      {
        bug.bugTimer1a4 = 0xA0;
      }
    }
  } // namespace

  std::int32_t FUN_002d8808_spawn_rider(std::uint32_t path, const ActorEnvironment &environment)
  {
    const std::size_t slot = allocate(kRiderTypeId, environment);
    if (environment.iGpffffb5c8_lure != nullptr)
    {
      *environment.iGpffffb5c8_lure = -1;
    }
    if (slot >= kEntitySlotCount || !environment.actorPathByte)
    {
      return -1;
    }
    OriginalEntity &rider = environment.entityPool->slot(slot);
    rider.riderTicks1c0 = 0;
    rider.riderStep1a0 = {};
    rider.riderLap1bc =
        static_cast<std::int32_t>(environment.pathLapTicks ? environment.pathLapTicks(path) : 0u);
    rider.riderPath1b8 = path;
    rider.cursorTarget19a = static_cast<std::int16_t>(slot);
    environment.setActorPathByte(path, 0, static_cast<std::uint8_t>(slot));
    rider.byte95 = static_cast<decltype(rider.byte95)>(environment.actorPathByte(path, 1));
    rider.state60 = 0;
    rider.fadeRamp62 = 0;
    rider.riderDusted1c4 = 0;
    rider.riderFuse1c8 = 0;
    rider.staggerTimer12a = environment.actorPathByte(path, 2);
    rider.spawnParam94 = 1;
    rider.height58 = kUGpffffa860_riderBody;
    rider.radius54 = kUGpffffa860_riderBody;
    if (environment.FUN_0023f8b8_bind_battle_actor)
    {
      rider.riderRecord1cc = environment.FUN_0023f8b8_bind_battle_actor(slot);
    }
    return static_cast<std::int32_t>(slot);
  }

  void FUN_002d73e8_rider(OriginalEntity &entity,
                          std::size_t slot,
                          const ActorEnvironment &environment)
  {
    if (environment.entityPool == nullptr)
    {
      return;
    }
    // Never drawn.
    entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1u);
    if (environment.DAT_00354ecc_battleSuspended != 0)
    {
      return;
    }
    const auto kind = static_cast<std::int8_t>(entity.spawnParam94);
    if ((environment.DAT_00354fc2_battleState & 1u) == 0)
    {
      // Before the fight: lap the path, buzzing now and then.
      lap(entity, environment);
      if ((kind == 1 || kind == 2) && roll(environment) % 800u <= 0x13u)
      {
        sound(environment, kind == 1 ? kSwarmCue : kKind2Cue, entity);
      }
      return;
    }
    entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 & 0xFEu);
    entity.staggerTimer12a =
        environment.actorPathByte ? environment.actorPathByte(entity.riderPath1b8, 2) : 0;
    if (entity.staggerTimer12a == 0)
    {
      // The original carries on into the freed slot for the rest of this call,
      // which changes nothing anyone reads.
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    if (environment.DAT_00354e96_targetDisplayTicks != 0)
    {
      return;
    }
    if (kind == 1)
    {
      FUN_002d7d18_rider_fight(entity, slot, environment);
    }
  }

  void FUN_002875c0_bug87(OriginalEntity &entity,
                          std::size_t slot,
                          const ActorEnvironment &environment,
                          ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr ||
        !environment.actorPathByte || !environment.setActorPathByte)
    {
      return;
    }
    if (entity.freezeTimerBd != 0)
    {
      entity.freezeTimerBd = 0;
      return;
    }
    if (entity.pendingDamageBe != 0)
    {
      entity.staggerTimer12a =
          static_cast<std::uint16_t>(entity.staggerTimer12a - entity.pendingDamageBe);
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        // FUN_002474A0, then let another bug take the lead.
        if (const std::uint32_t path = pathOf(entity, environment); path != 0)
        {
          environment.setActorPathByte(
              path, 2, static_cast<std::uint8_t>(environment.actorPathByte(path, 2) - 1u));
        }
        const Record record{environment, entity.bugRecord1a8};
        if (record.valid())
        {
          View view = record.read();
          view.attackRange1a = 0;
          record.write(view);
        }
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      entity.hitFlagsC2 = 0;
      entity.pendingDamageBe = 0;
    }
    const std::uint16_t state = entity.state60;
    if (state == 0)
    {
      FUN_00287660_bug_init(entity, environment);
    }
    else if (state == 1)
    {
      FUN_00287800_bug_fly(entity, environment);
    }
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_003552c8_bug87States, kBug87StateCount, state),
                              state < kBug87StateCount);
  }

  // ================================================================== dust

  void SwarmDustPool::FUN_00288330_reset()
  {
    entries_.fill(SwarmDust{});
    live_ = 0;
    gate_ = false;
  }

  void SwarmDustPool::FUN_00287cc0_spawn(float speed,
                                         float x,
                                         float z,
                                         float y,
                                         int count,
                                         int spread,
                                         std::int16_t life,
                                         std::int8_t kind,
                                         std::uint32_t colour,
                                         std::uint32_t frameTicks,
                                         const std::function<std::uint32_t()> &random)
  {
    const auto draw = [&random] { return random ? random() : 0u; };
    const std::uint32_t frames = life < 1 ? 10u : static_cast<std::uint32_t>(life);
    const auto reach = static_cast<std::int16_t>(0 < spread ? spread : 1);
    for (int index = 0; index < count; ++index)
    {
      SwarmDust *dust = nullptr;
      for (SwarmDust &candidate : entries_)
      {
        if (candidate.kind2c < 0)
        {
          dust = &candidate;
          break;
        }
      }
      if (dust == nullptr)
      {
        return;
      }
      dust->colour28 = colour;
      dust->origin0c = {x, z, y};
      dust->spread20 = reach;
      dust->rise1c = speed * static_cast<float>(frameTicks) * 0.03125f;
      // Kinds 0 and 2 start at a random height and live a random time; 1 and 3
      // start on the origin's height and live the whole of it. 3 stays on the
      // origin altogether.
      const bool scattered = kind == 0 || kind == 2;
      dust->life24 =
          static_cast<std::int16_t>((scattered ? draw() % frames : frames) << 5);
      const float angle = (static_cast<float>(draw() % 0x168u) * kTau) / 360.0f;
      const float height = static_cast<float>(draw() % 100u) / 100.0f;
      const float radius =
          static_cast<float>(draw() % static_cast<std::uint32_t>(reach)) / 100.0f;
      dust->offset00 = {radius * std::cos(angle), radius * std::sin(angle),
                        scattered ? height : 0.0f};
      if (kind == 3)
      {
        dust->offset00 = {};
      }
      dust->kind2c = kind;
      ++live_;
      dust->elapsed22 = 0;
      dust->phase18 = (static_cast<float>(draw() % 0x168u) * kTau) / 360.0f;
    }
    gate_ = true;
  }

  void SwarmDustPool::FUN_00288368_step(std::uint32_t frameTicks,
                                        const std::function<std::uint32_t()> &random)
  {
    if (live_ == 0 || !gate_)
    {
      return;
    }
    const auto draw = [&random] { return random ? random() : 0u; };
    const float ticks = static_cast<float>(frameTicks);
    const float turnStep = ticks * kDAT_003534b4_phaseRate * 0.03125f;
    const float drift = ticks * kDAT_003534b8_drift * 0.03125f;
    for (SwarmDust &dust : entries_)
    {
      if (dust.kind2c < 0)
      {
        continue;
      }
      const float elapsed = static_cast<float>(dust.elapsed22) + ticks;
      dust.drawnAlpha = -1;
      if (elapsed <= static_cast<float>(dust.life24))
      {
        dust.drawnAlpha = static_cast<int>(
            255.0f -
            (static_cast<float>(dust.elapsed22) / static_cast<float>(dust.life24)) * 255.0f);
        dust.elapsed22 = static_cast<std::int16_t>(elapsed);
        dust.offset00[2] += dust.rise1c;
        dust.phase18 += turnStep;
        if (dust.kind2c == 0 || dust.kind2c == 2)
        {
          dust.offset00[0] += drift * std::cos(dust.phase18);
          dust.offset00[1] += drift * std::sin(dust.phase18);
        }
        continue;
      }
      if (dust.kind2c == 2)
      {
        // Kind 2 starts over instead of ending.
        dust.phase18 = 0.0f;
        dust.elapsed22 = 0;
        const float angle = (static_cast<float>(draw() % 0x168u) * kTau) / 360.0f;
        const float radius =
            static_cast<float>(draw() % static_cast<std::uint32_t>(dust.spread20)) / 100.0f;
        dust.offset00 = {radius * std::cos(angle), radius * std::sin(angle), 0.0f};
        continue;
      }
      dust.elapsed22 = static_cast<std::int16_t>(elapsed);
      dust.kind2c = -1;
      if (--live_ < 1)
      {
        gate_ = false;
      }
    }
  }

  std::array<Vec3, 4> SwarmDustPool::FUN_00288590_build_quad(const SwarmDust &dust, float cameraYaw)
  {
    namespace render = orphen::ported::render;
    render::Matrix4 face = render::FUN_0020bc38_identity();
    render::FUN_0020bae0_setRotationZ(face, -cameraYaw - kDAT_003534b0_halfPi);
    // 0x00325AD8, (x, z) pairs; y is a flat zero.
    static constexpr float kCorners[4][2] = {{-kDAT_00325ad8_half, kDAT_00325ad8_half},
                                             {-kDAT_00325ad8_half, -kDAT_00325ad8_half},
                                             {kDAT_00325ad8_half, -kDAT_00325ad8_half},
                                             {kDAT_00325ad8_half, kDAT_00325ad8_half}};
    std::array<Vec3, 4> corners;
    for (std::size_t corner = 0; corner < 4; ++corner)
    {
      const float x = kCorners[corner][0];
      corners[corner] = {dust.origin0c[0] + dust.offset00[0] + x * face.at(0, 0),
                         dust.origin0c[1] + dust.offset00[1] + x * face.at(0, 1),
                         dust.origin0c[2] + dust.offset00[2] + kCorners[corner][1]};
    }
    return corners;
  }

  void SwarmDustPool::clearDraws()
  {
    if (live_ == 0)
    {
      return;
    }
    for (SwarmDust &dust : entries_)
    {
      dust.drawnAlpha = -1;
    }
  }
} // namespace orphen::ported::entity
