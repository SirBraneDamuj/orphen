#include "ported/entity/original_grabber.h"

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

    // The tuning, read out of SLUS_200.11 at 0x003535A4..0x003535E8.
    inline constexpr float kDAT_003535a4_deathLift = 0.001f;
    inline constexpr float kFGpffff9638_fullTurn = 6.283184051513672f;
    inline constexpr float kTurnRate = 0.17453289031982422f; // every state's, per 32 ticks
    inline constexpr float kFGpffff9648_biteSwitch = 0.4f;
    inline constexpr float kDAT_003535c0_grabReach = 0.8f;
    inline constexpr float kDAT_003535c4_holdDrop = -1.1f;
    inline constexpr float kDAT_003535c8_holdTilt = -1.570796012878418f;
    inline constexpr float kDAT_003535d0_stompClear = 0.3f;
    inline constexpr float kDAT_003535d4_stompReach = 0.8f;
    inline constexpr float kFGpffff966c_bounceTurn = 0.17453289031982422f;
    inline constexpr float kDAT_003535e4_pi = 3.141592025756836f;
    inline constexpr float kDAT_003535e8_homeNear = 0.7f;
    // DAT_00354AA4: FUN_002ed240's bone offset.
    inline constexpr float kDAT_00354aa4_sparkDrop = -0.2f;
    // FUN_0028e090's literal release offset, 0xBFC00000.
    inline constexpr float kThrowDrop = -1.5f;

    // DAT_00325B90: the eight bones the stomp throws sparks off.
    inline constexpr std::array<std::size_t, 8> kDAT_00325b90_sparkBones{3, 5, 7, 9, 26, 28, 30, 32};

    inline constexpr std::size_t kHoldBone = 10;
    inline constexpr std::size_t kThrowBone = 0x0D;
    inline constexpr std::int16_t kSparkTypeId = 0x115;

    inline constexpr std::uint16_t kBiteCue = 0x1F9;
    inline constexpr std::uint16_t kLeapCue = 0x1F5;
    inline constexpr std::uint16_t kGrabCue = 0x1F6;
    inline constexpr std::uint16_t kStruggleCue = 0x1F7;
    inline constexpr std::uint16_t kThrowCue = 0x1F8;
    inline constexpr std::uint16_t kStompCue = 0x1FA;
    inline constexpr std::uint16_t kSparkCue = 0x1FB;
    inline constexpr std::uint16_t kHurtCue = 0x1FC;
    inline constexpr std::uint16_t kDeathCue = 0x1FD;

    // DAT_0058B160/64/68: the bite, the throw, the stomp.
    EnemyAttackRecords &DAT_0058b160_enemy8dAttacks()
    {
      static EnemyAttackRecords records;
      return records;
    }

    float hypot2(float x, float z) { return std::sqrt(x * x + z * z); }

    // FUN_0023a6d0: FUN_0023a4e8 against a point, divided into ticks at
    // `reach` thousandths per tick and scaled the way the original's shift
    // pair does it. The same private copy original_battle_enemy.cpp keeps.
    std::int16_t FUN_0023a6d0_travel_ticks(float reach, const OriginalEntity &entity, float x, float z)
    {
      const float distance = hypot2(x - entity.positionX20, z - entity.positionZ24);
      const std::int32_t ticks = static_cast<std::int32_t>(distance / (reach / 1000.0f));
      return static_cast<std::int16_t>((ticks << 21) >> 16);
    }

    struct Context
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      View &view;
      bool haveRecord;

      float ticks() const { return static_cast<float>(static_cast<std::int32_t>(environment.frameTicks)); }

      std::uint32_t random() const { return environment.random ? environment.random() : 0u; }

      void sound(std::uint16_t cue) const
      {
        if (environment.FUN_00267d38_playSound)
        {
          environment.FUN_00267d38_playSound(cue, entity);
        }
      }

      OriginalEntity *slotEntity(std::int32_t index) const
      {
        if (index < 0 || static_cast<std::size_t>(index) >= kEntitySlotCount)
        {
          return nullptr;
        }
        return &environment.entityPool->slot(static_cast<std::size_t>(index));
      }
      OriginalEntity &victim() const
      {
        OriginalEntity *target = slotEntity(entity.grabberTarget1a4);
        return target != nullptr ? *target : environment.entityPool->slot(0);
      }

      // FUN_0023a958: the record's target, or pool slot 0.
      std::int32_t FUN_0023a958_target() const
      {
        if (!haveRecord || view.target2c < 0 ||
            static_cast<std::size_t>(view.target2c) >= kEntitySlotCount)
        {
          return 0;
        }
        return view.target2c;
      }

      float bearingTo(const OriginalEntity &to) const
      {
        return std::atan2(to.positionZ24 - entity.positionZ24, to.positionX20 - entity.positionX20);
      }
      float distanceTo(const OriginalEntity &to) const
      {
        return hypot2(to.positionX20 - entity.positionX20, to.positionZ24 - entity.positionZ24);
      }

      float reach() const
      {
        return entity.grabberReach1a0 + static_cast<float>(view.attackRange1a);
      }

      void setBusy(bool busy)
      {
        view.flags38 = busy ? (view.flags38 | 1u) : (view.flags38 & ~1u);
      }

      // The claim halfword, 0x0031D39E + victim.+0x95 * 100 -- the upper half
      // of the word at 0x0031D39C.
      std::uint32_t claimWordAddress(const OriginalEntity &victim) const
      {
        const std::int32_t member = static_cast<std::int8_t>(victim.byte95);
        return static_cast<std::uint32_t>(0x0031D39C + member * 100);
      }

      // FUN_00249520(this, record, victim): claim the victim. Returns whoever
      // already holds it, or 0 after writing this slot in.
      std::uint16_t FUN_00249520_claim(const OriginalEntity &victim) const
      {
        if (!environment.DAT_0031d3c8_battleTableWord || !environment.DAT_0031d3c8_setBattleTableWord)
        {
          return 0;
        }
        const std::uint32_t address = claimWordAddress(victim);
        const std::uint32_t word = environment.DAT_0031d3c8_battleTableWord(address);
        const auto holder = static_cast<std::uint16_t>(word >> 16);
        if (holder != 0)
        {
          return holder;
        }
        environment.DAT_0031d3c8_setBattleTableWord(
            address, (word & 0xFFFFu) | (static_cast<std::uint32_t>(slot & 0xFFu) << 16));
        return 0;
      }

      // FUN_002495a0(this, victim): release it, if it is ours.
      void FUN_002495a0_release(std::int32_t victimSlot) const
      {
        const OriginalEntity *victim = slotEntity(victimSlot);
        if (victim == nullptr || !environment.DAT_0031d3c8_battleTableWord ||
            !environment.DAT_0031d3c8_setBattleTableWord)
        {
          return;
        }
        const std::uint32_t address = claimWordAddress(*victim);
        const std::uint32_t word = environment.DAT_0031d3c8_battleTableWord(address);
        if (static_cast<std::int16_t>(word >> 16) != static_cast<std::int16_t>(slot & 0xFFu))
        {
          return;
        }
        environment.DAT_0031d3c8_setBattleTableWord(address, word & 0xFFFFu);
      }

      // One capped turn of +0x5C toward +0x19C. True once facing it.
      bool turnToAim()
      {
        const float step = FUN_0023a320_approach_angle(entity.facingRadians5c, entity.grabberAim19c,
                                                       ticks() * kTurnRate * 0.03125f);
        if (step != 0.0f)
        {
          entity.facingRadians5c += step;
          return false;
        }
        return true;
      }

      // The three-axis Bezier step every arc ends with.
      void followArc(float t)
      {
        entity.desiredDeltaX30 += FUN_0023a990_bezier(t, entity.grabberArcX1ac) - entity.positionX20;
        entity.desiredDeltaZ34 += FUN_0023a990_bezier(t, entity.grabberArcZ1b8) - entity.positionZ24;
        entity.desiredDeltaY38 += FUN_0023a990_bezier(t, entity.grabberArcY1c4) - entity.positionY28;
      }
      float arcProgress() const
      {
        return static_cast<float>(static_cast<std::int32_t>(entity.grabberTotal1d0) -
                                  static_cast<std::int32_t>(static_cast<std::int16_t>(entity.fadeRamp62))) /
               static_cast<float>(static_cast<std::int32_t>(entity.grabberTotal1d0));
      }
      void countdown()
      {
        entity.fadeRamp62 = static_cast<std::uint16_t>(FUN_0023a678_countdown(
            static_cast<std::int16_t>(entity.fadeRamp62), environment.frameTicks));
      }

      // Animation 0 of the bite, the carry and the stomp: lay a ground-level
      // arc from here to the victim's middle.
      void layApproach()
      {
        const OriginalEntity &target = victim();
        const std::int16_t total =
            FUN_0023a6d0_travel_ticks(reach(), entity, target.positionX20, target.positionZ24);
        entity.grabberArcX1ac = {entity.positionX20, entity.positionX20, target.positionX20};
        entity.grabberArcZ1b8 = {entity.positionZ24, entity.positionZ24, target.positionZ24};
        entity.grabberArcY1c4 = {entity.positionY28, entity.positionY28,
                                 target.positionY28 + target.height58 * 0.5f};
        entity.grabberTotal1d0 = total;
        entity.fadeRamp62 = static_cast<std::uint16_t>(total);
        FUN_00225bc8_set_animation(entity, 3);
      }
      // Animation 1: the leap, 0x8C0 ticks up over the victim's head and down
      // to `clearance` above it.
      void layLeap(float clearance, std::uint16_t animation)
      {
        const OriginalEntity &target = victim();
        entity.grabberArcX1ac = {entity.positionX20, target.positionX20, target.positionX20};
        entity.grabberArcZ1b8 = {entity.positionZ24, target.positionZ24, target.positionZ24};
        entity.grabberArcY1c4 = {entity.positionY28, target.positionY28 + 3.0f,
                                 target.positionY28 + target.height58 + clearance};
        entity.grabberTotal1d0 = 0x8C0;
        entity.fadeRamp62 = 0x8C0;
        FUN_00225bc8_set_animation(entity, animation);
      }
      // Animations 3 and 2: run the approach arc, switching to 2 past halfway,
      // and to the leap (animation 1) once inside 3.0 or out of time. Returns
      // false when the switch happened.
      void runApproach(float switchAt)
      {
        countdown();
        if (entity.fadeRamp62 == 0 || distanceTo(victim()) <= 3.0f)
        {
          FUN_00225bc8_set_animation(entity, 1);
          return;
        }
        const float t = arcProgress();
        if (entity.animationA0 == 3 && switchAt < t)
        {
          FUN_00225bc8_set_animation(entity, 2);
        }
        followArc(t);
      }
    };

    void FUN_0028f078_go_home(Context &context);

    // FUN_0028d818(entity, action).
    void FUN_0028d818_action(Context &context, std::int16_t action)
    {
      OriginalEntity &entity = context.entity;
      View &view = context.view;
      if (action == 1)
      {
        FUN_00225bf0_set_state_and_animation(entity, 0, 0);
        view.currentAction0f = 1;
        return;
      }
      if (action == 6)
      {
        entity.grabberTarget1a4 = context.FUN_0023a958_target();
        entity.grabberAim19c = context.bearingTo(context.victim());
        entity.fadeRamp62 = static_cast<std::uint16_t>(
            (static_cast<std::int16_t>(context.random() % 100u) + 100) * 0x20);
        FUN_00225bf0_set_state_and_animation(entity, 1, (context.random() & 1u) == 0 ? 1 : 0);
        view.currentAction0f = 6;
        return;
      }
      if (action == 5)
      {
        action = (context.random() & 1u) == 0 ? 2 : 3;
      }
      // The held test reads the victim from before this order re-aims. An
      // entity that has never aimed has a null +0x1A4 on hardware, which reads
      // low memory; the port reads that as "not held".
      const OriginalEntity *previous = context.slotEntity(entity.grabberTarget1a4);
      const bool previousHeld = previous != nullptr && (previous->battleFlags96 & 4u) != 0;
      if (!previousHeld && action == 2)
      {
        entity.grabberTarget1a4 = context.FUN_0023a958_target();
        entity.grabberAim19c = context.bearingTo(context.victim());
        std::uint32_t throwIt = context.random() & 1u;
        if ((context.victim().battleFlags96 & 8u) != 0)
        {
          throwIt = 1;
        }
        entity.grabberTarget1a4 = context.FUN_0023a958_target();
        if (context.FUN_00249520_claim(context.victim()) == 0)
        {
          entity.grabberReach1a0 = 60.0f;
          FUN_00225bf0_set_state_and_animation(entity, throwIt == 0 ? 3 : 2, 0);
          view.currentAction0f = 2;
          return;
        }
      }
      if (action == 3)
      {
        entity.grabberTarget1a4 = context.FUN_0023a958_target();
        if (context.FUN_00249520_claim(context.victim()) == 0)
        {
          entity.grabberAim19c = context.bearingTo(context.victim());
          entity.grabberReach1a0 = 60.0f;
          FUN_00225bf0_set_state_and_animation(entity, 4, 0);
          view.currentAction0f = 3;
          return;
        }
      }
      if (action == 7)
      {
        entity.grabberReach1a0 = 30.0f;
        if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
        {
          const OriginalEntity &lead = context.environment.entityPool->slot(0);
          const float bearing = context.bearingTo(lead);
          if ((context.random() & 1u) == 0)
          {
            entity.grabberAim19c = bearing - (static_cast<float>(context.random() % 45u) *
                                              kFGpffff9638_fullTurn) / 360.0f;
          }
          else
          {
            entity.grabberAim19c = bearing + (static_cast<float>(context.random() % 45u) *
                                              kFGpffff9638_fullTurn) / 360.0f;
          }
          entity.fadeRamp62 = static_cast<std::uint16_t>(
              (static_cast<std::int16_t>(context.random() % 100u) + 100) * 0x20);
        }
        else
        {
          entity.grabberAim19c = std::atan2(entity.velocityZ40 - entity.positionZ24,
                                            entity.velocityX3c - entity.positionX20);
        }
        FUN_00225bf0_set_state_and_animation(entity, 5, 0);
        view.currentAction0f = 7;
        return;
      }
      if (action == 8)
      {
        FUN_0028f078_go_home(context);
      }
    }

    // FUN_0028d700: the pending order. Returns true to skip the damage pass.
    bool FUN_0028d700_action_check(Context &context)
    {
      OriginalEntity &entity = context.entity;
      View &view = context.view;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        return true;
      }
      if (!context.haveRecord)
      {
        return false;
      }
      if (view.pendingAction0e != 0)
      {
        context.setBusy(true);
        switch (view.pendingAction0e)
        {
        case 1:
        case 2:
        case 3:
        case 5:
        case 6:
        case 7:
        case 8:
          FUN_0028d818_action(context, view.pendingAction0e);
          break;
        case 10:
          FUN_00225bf0_set_state_and_animation(entity, 1, 0);
          view.currentAction0f = 10;
          return true;
        case 11:
          view.currentAction0f = 11;
          return false;
        default:
          // FUN_002681c0's debug print of the unknown order, and nothing else.
          break;
        }
        view.pendingAction0e = 0;
        return false;
      }
      if ((view.flags38 & 1u) == 0)
      {
        // FUN_0028d810.
        FUN_0028d818_action(context, 6);
      }
      return false;
    }

    // FUN_0028dc08, state 0.
    void FUN_0028dc08_init(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      entity.scale14c = 1.0f;
      entity.scaleZ150 = 1.0f;
      if (environment.uGpffffadf8_stats != nullptr)
      {
        const auto record = environment.uGpffffadf8_stats->FUN_00229688_record(
            0, static_cast<std::int32_t>(entity.typeId00) - 0x7C);
        if (record.has_value())
        {
          const auto hitPoints =
              static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte06));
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
      }
      entity.grabberAim19c = entity.facingRadians5c;
      entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 | 1u);
      FUN_00225bf0_set_state_and_animation(entity, 1, 0);
      FUN_00216078_fill_attack_records(static_cast<std::int16_t>(entity.typeId00),
                                       DAT_0058b160_enemy8dAttacks(), environment);
      if (environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = environment.FUN_0023f8b8_bind_battle_actor(context.slot);
        context.haveRecord = environment.DAT_00354eb4_battleActor &&
                             environment.DAT_00354eb4_battleActor(entity.battleActorRecord198,
                                                                  context.view);
      }
    }

    // FUN_0028dd18, state 1.
    void FUN_0028dd18_wait(Context &context)
    {
      context.setBusy(true);
      if (!context.turnToAim())
      {
        return;
      }
      context.countdown();
      if (context.entity.fadeRamp62 == 0)
      {
        context.setBusy(false);
      }
    }

    // FUN_0028ddc0, state 2: the bite.
    void FUN_0028ddc0_bite(Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.setBusy(true);
      if (!context.turnToAim())
      {
        return;
      }
      if (entity.animationA0 == 0)
      {
        FUN_00215e48_clear_hit_set(entity);
        context.layApproach();
        return;
      }
      if (entity.animationA0 == 6)
      {
        if (entity.timelineCursorA8 == 0 && (entity.flags06 & 4u) != 0)
        {
          context.sound(kBiteCue);
        }
        if (8 <= static_cast<std::int16_t>(entity.timelineCursorA8) &&
            context.environment.hitTest != nullptr)
        {
          FUN_002148a8_swept_hit_test(entity, context.slot,
                                      DAT_0058b160_enemy8dAttacks().record[0],
                                      *context.environment.hitTest);
        }
        if ((entity.flags06 & 1u) != 0)
        {
          context.FUN_002495a0_release(entity.grabberTarget1a4);
          FUN_0028f078_go_home(context);
        }
        return;
      }
      context.countdown();
      if (entity.fadeRamp62 == 0 || context.distanceTo(context.victim()) <= entity.radius54)
      {
        FUN_00225bc8_set_animation(entity, 6);
        return;
      }
      const float t = context.arcProgress();
      if (entity.animationA0 == 3 && kFGpffff9648_biteSwitch < t)
      {
        FUN_00225bc8_set_animation(entity, 2);
      }
      context.followArc(t);
    }

    // FUN_0028e090, state 3: the carry.
    void FUN_0028e090_carry(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      context.setBusy(true);
      if (!context.turnToAim())
      {
        return;
      }
      switch (entity.animationA0)
      {
      case 0:
        context.layApproach();
        return;
      case 1:
        context.layLeap(0.5f, 0x0D);
        return;
      case 0x0D:
      {
        if (entity.timelineCursorA8 == 6 && (entity.flags06 & 4u) != 0)
        {
          context.sound(kLeapCue);
        }
        context.countdown();
        if (entity.fadeRamp62 == 0)
        {
          if ((entity.flags06 & 1u) != 0)
          {
            entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
            OriginalEntity &target = context.victim();
            if (context.distanceTo(target) <= kDAT_003535c0_grabReach &&
                (target.battleFlags96 & 4u) == 0)
            {
              entity.grabberHeld1a8 = entity.grabberTarget1a4;
              target.battleFlags96 = static_cast<std::uint8_t>(target.battleFlags96 | 4u);
              entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
              entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 0x80u);
              context.sound(kGrabCue);
              entity.fadeRamp62 = 0xC80;
              FUN_00225bc8_set_animation(entity, 0x0E);
              return;
            }
            context.FUN_002495a0_release(entity.grabberTarget1a4);
            FUN_0028f078_go_home(context);
            return;
          }
        }
        else if ((entity.flags06 & 1u) != 0)
        {
          // Hold the last frame of the leap until the arc lands.
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        }
        context.followArc(context.arcProgress());
        return;
      }
      case 0x0E:
      {
        OriginalEntity &target = context.victim();
        if ((target.battleFlags96 & 4u) != 0 && target.parentSlot192 == -1)
        {
          // FUN_0020dd78(self, 1) is called and its answer overwritten.
          target.attachBone194 = static_cast<std::int8_t>(kHoldBone);
          target.parentSlot192 =
              environment.FUN_00248f18_find_by_tag
                  ? static_cast<std::int16_t>(environment.FUN_00248f18_find_by_tag(
                        static_cast<std::int16_t>(static_cast<std::int8_t>(entity.byte95))))
                  : static_cast<std::int16_t>(-1);
          target.rotationX154 = kDAT_003535c8_holdTilt;
          target.positionZ24 = kDAT_003535c4_holdDrop;
          target.facingRadians5c = 0.0f;
          target.positionX20 = 0.0f;
          target.positionY28 = 0.0f;
        }
        if ((entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 0x0F);
          context.sound(kStruggleCue);
        }
        return;
      }
      case 0x0F:
        context.countdown();
        if (entity.fadeRamp62 == 0)
        {
          FUN_00225bc8_set_animation(entity, 0x10);
        }
        entity.desiredDeltaY38 += (context.ticks() * 30.0f) / 32000.0f;
        if (static_cast<std::int16_t>(context.random()) % 0x23 == 1)
        {
          context.sound(kStruggleCue);
        }
        return;
      case 0x10:
      {
        if (entity.timelineCursorA8 == 4 && (entity.flags06 & 4u) != 0)
        {
          context.sound(kThrowCue);
        }
        if ((entity.flags06 & 1u) != 0 && entity.grabberHeld1a8 >= 0)
        {
          orphen::ported::psm2::Vec3 drop{entity.positionX20, entity.positionZ24, entity.positionY28};
          if (environment.FUN_0020dc88_bone_point)
          {
            drop = environment.FUN_0020dc88_bone_point(context.slot, kThrowBone, {0.0f, kThrowDrop, 0.0f});
          }
          OriginalEntity &target = context.victim();
          target.positionX20 = drop.x;
          target.positionZ24 = drop.y;
          target.attachBone194 = 0;
          target.positionY28 = drop.z;
          target.rotationX154 = 0.0f;
          target.parentSlot192 = -1;
          target.battleFlags96 = static_cast<std::uint8_t>(target.battleFlags96 & 0xFBu);
          entity.grabberHeld1a8 = -1;
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
          entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFF7Fu);
          FUN_00216128_direct_hit(entity, context.slot, target,
                                  DAT_0058b160_enemy8dAttacks().record[1], environment);
        }
        if (entity.grabberHeld1a8 >= 0)
        {
          return;
        }
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFF7Fu);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
        context.FUN_002495a0_release(entity.grabberTarget1a4);
        FUN_0028f078_go_home(context);
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          entity.pendingDamageBe = 1;
        }
        return;
      }
      default:
        // Animations 3 and 2.
        context.runApproach(0.5f);
        return;
      }
    }

    // FUN_0028e6e0, state 4: the stomp.
    void FUN_0028e6e0_stomp(Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.setBusy(true);
      if (!context.turnToAim())
      {
        return;
      }
      switch (entity.animationA0)
      {
      case 0:
        context.layApproach();
        return;
      case 1:
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
        context.layLeap(kDAT_003535d0_stompClear, 0x0B);
        return;
      case 0x0B:
        context.countdown();
        if (entity.fadeRamp62 == 0)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
          if (context.distanceTo(context.victim()) <= kDAT_003535d4_stompReach)
          {
            entity.fadeRamp62 = 0xC80;
            entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
            FUN_00225bc8_set_animation(entity, 0x0C);
            context.sound(kStompCue);
            return;
          }
          context.FUN_002495a0_release(entity.grabberTarget1a4);
          FUN_0028f078_go_home(context);
          return;
        }
        if ((entity.flags06 & 1u) != 0)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        }
        context.followArc(context.arcProgress());
        return;
      case 0x0C:
        if (entity.timelineCursorA8 == 6 && (entity.flags06 & 4u) != 0)
        {
          context.sound(kLeapCue);
        }
        context.countdown();
        if (entity.fadeRamp62 != 0)
        {
          if ((entity.flags06 & 1u) == 0)
          {
            return;
          }
          for (const std::size_t bone : kDAT_00325b90_sparkBones)
          {
            // FUN_002ed240, twice per bone.
            for (std::uint16_t mode = 0; mode < 2; ++mode)
            {
              const ActorEnvironment &environment = context.environment;
              orphen::ported::psm2::Vec3 point{entity.positionX20, entity.positionZ24,
                                               entity.positionY28};
              if (environment.FUN_0020dc88_bone_point)
              {
                point = environment.FUN_0020dc88_bone_point(context.slot, bone,
                                                            {0.0f, kDAT_00354aa4_sparkDrop, 0.0f});
              }
              if (environment.descriptors == nullptr)
              {
                continue;
              }
              EntityPool &pool = *environment.entityPool;
              const std::size_t sparkSlot =
                  pool.FUN_00265e28_allocate_and_initialize(kSparkTypeId, *environment.descriptors);
              if (sparkSlot >= kEntitySlotCount)
              {
                continue;
              }
              OriginalEntity &spark = pool.slot(sparkSlot);
              spark.animationA0 = mode;
              spark.scale14c = 2.0f;
              spark.scaleZ150 = 2.0f;
              spark.positionX20 = point.x;
              spark.positionZ24 = point.y;
              spark.previousGroundHeight50 = point.z;
              spark.positionY28 = point.z;
              spark.groundHeight4c = point.z;
              spark.fadeRamp62 = 0x640;
              spark.timelineCursorA8 = static_cast<std::uint16_t>(context.random() % 5u);
              spark.sparkLife19c = 0x640;
              const auto blink = static_cast<std::int16_t>(context.random() % 10u);
              spark.sparkBlink198 = blink;
              spark.sparkBlinkTimer19a = blink;
            }
          }
          context.sound(kSparkCue);
          return;
        }
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
        if (context.distanceTo(context.victim()) < 1.0f)
        {
          FUN_00216128_direct_hit(entity, context.slot, context.victim(),
                                  DAT_0058b160_enemy8dAttacks().record[2], context.environment);
        }
        context.FUN_002495a0_release(entity.grabberTarget1a4);
        FUN_0028f078_go_home(context);
        return;
      default:
        context.runApproach(0.5f);
        return;
      }
    }

    // FUN_0028ebe8, state 5: wander.
    void FUN_0028ebe8_wander(Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.setBusy(true);
      if (!context.turnToAim())
      {
        return;
      }
      if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
      {
        context.countdown();
        if (entity.fadeRamp62 == 0)
        {
          FUN_0028f078_go_home(context);
          return;
        }
      }
      else
      {
        // FUN_0023a6a0: distance to the mark.
        if (hypot2(entity.velocityX3c - entity.positionX20, entity.velocityZ40 - entity.positionZ24) <=
            entity.radius54)
        {
          entity.velocityX3c = 0.0f;
          entity.velocityZ40 = 0.0f;
          context.setBusy(false);
          return;
        }
      }
      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.grabberAim19c = entity.facingRadians5c + kFGpffff966c_bounceTurn;
      }
      const float travel = (context.reach() * context.ticks()) / 32000.0f;
      entity.desiredDeltaX30 += travel * std::cos(entity.facingRadians5c);
      entity.desiredDeltaZ34 += travel * std::sin(entity.facingRadians5c);
    }

    // FUN_0028ed88, state 6: the arc home.
    void FUN_0028ed88_home(Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.setBusy(true);
      if (!context.turnToAim())
      {
        return;
      }
      context.countdown();
      const float t = context.arcProgress();
      if (t < 1.0f)
      {
        context.followArc(t);
        return;
      }
      context.setBusy(false);
      entity.positionX20 = static_cast<float>(context.view.spawnX14) / 10.0f;
      entity.positionZ24 = static_cast<float>(context.view.spawnZ16) / 10.0f;
      entity.positionY28 = static_cast<float>(context.view.spawnY18) / 10.0f;
      FUN_00225bf0_set_state_and_animation(entity, 1, 0);
    }

    // FUN_0028ef40, state 7: dead.
    void FUN_0028ef40_death(Context &context)
    {
      OriginalEntity &entity = context.entity;
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7u);
      context.setBusy(true);
      if (entity.timelineCursorA8 == 2 && (entity.flags06 & 4u) != 0)
      {
        context.sound(kDeathCue);
      }
      if ((entity.flags06 & 1u) != 0 && (entity.flags06 & 0x10u) == 0)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        entity.fadeRamp62 = 0xC80;
      }
      if ((entity.flags06 & 0x10u) == 0)
      {
        return;
      }
      context.countdown();
      if (entity.fadeRamp62 == 0)
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x800u);
        context.setBusy(true);
      }
    }

    // FUN_0028f008, state 8: the flinch.
    void FUN_0028f008_hurt(Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.setBusy(true);
      if (entity.timelineCursorA8 == 0 && (entity.flags06 & 4u) != 0)
      {
        context.sound(kHurtCue);
      }
      if ((entity.flags06 & 1u) != 0)
      {
        FUN_0028f078_go_home(context);
      }
    }

    // FUN_0028f078: lay the arc home to the record's spawn point.
    void FUN_0028f078_go_home(Context &context)
    {
      OriginalEntity &entity = context.entity;
      View &view = context.view;
      view.currentAction0f = 8;
      entity.grabberReach1a0 = 50.0f;
      const float homeX = static_cast<float>(view.spawnX14) / 10.0f;
      const float homeZ = static_cast<float>(view.spawnZ16) / 10.0f;
      const float homeY = static_cast<float>(view.spawnY18) / 10.0f;
      const float y = entity.positionY28;
      entity.grabberAim19c =
          std::atan2(homeZ - entity.positionZ24, homeX - entity.positionX20) + kDAT_003535e4_pi;
      entity.grabberArcX1ac = {entity.positionX20, homeX, homeX};
      entity.grabberArcZ1b8 = {entity.positionZ24, homeZ, homeZ};
      entity.grabberArcY1c4 = {y, y, homeY};
      const float dx = entity.positionX20 - homeX;
      const float dz = entity.positionZ24 - homeZ;
      const float dy = y - homeY;
      if (std::sqrt(dx * dx + dz * dz + dy * dy) < kDAT_003535e8_homeNear)
      {
        FUN_00225bf0_set_state_and_animation(entity, 1, 0);
        return;
      }
      const std::int16_t total = FUN_0023a6d0_travel_ticks(context.reach(), entity, homeX, homeZ);
      entity.flags06 = 0;
      entity.grabberTotal1d0 = total;
      entity.fadeRamp62 = static_cast<std::uint16_t>(total);
      FUN_00225bf0_set_state_and_animation(entity, 6, 0);
    }

    void dispatch(Context &context, std::uint16_t state, bool &implemented)
    {
      implemented = true;
      switch (state)
      {
      case 0:
        FUN_0028dc08_init(context);
        return;
      case 1:
        FUN_0028dd18_wait(context);
        return;
      case 2:
        FUN_0028ddc0_bite(context);
        return;
      case 3:
        FUN_0028e090_carry(context);
        return;
      case 4:
        FUN_0028e6e0_stomp(context);
        return;
      case 5:
        FUN_0028ebe8_wander(context);
        return;
      case 6:
        FUN_0028ed88_home(context);
        return;
      case 7:
        FUN_0028ef40_death(context);
        return;
      case 8:
        FUN_0028f008_hurt(context);
        return;
      default:
        implemented = false;
        return;
      }
    }
  } // namespace

  void FUN_0028d560_grabber8d(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment,
                              ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    View view;
    const bool haveRecord = static_cast<bool>(environment.DAT_00354eb4_battleActor) &&
                            environment.DAT_00354eb4_battleActor(entity.battleActorRecord198, view);
    Context context{entity, slot, environment, view, haveRecord};

    const auto writeBack = [&]() {
      if (context.haveRecord && environment.DAT_00354eb4_setBattleActor)
      {
        environment.DAT_00354eb4_setBattleActor(entity.battleActorRecord198, view);
      }
    };

    if (!FUN_0028d700_action_check(context))
    {
      // The freeze gate, inline: a frozen frame other than the last returns
      // before the state handler runs.
      if (FUN_0023a068_freeze_gate(entity, environment.frameTicks))
      {
        writeBack();
        return;
      }
      if (entity.pendingDamageBe != 0)
      {
        const std::int32_t remaining = static_cast<std::int32_t>(entity.staggerTimer12a) -
                                       static_cast<std::int32_t>(entity.pendingDamageBe);
        entity.staggerTimer12a = remaining < 0 ? 0 : static_cast<std::uint16_t>(remaining);
        const OriginalEntity *held = context.slotEntity(entity.grabberHeld1a8);
        if (entity.state60 == 3 && held != nullptr && held->typeId00 != 0 &&
            held->parentSlot192 == static_cast<std::int16_t>(slot))
        {
          // Carrying someone: the hit lands but does not interrupt.
          entity.hitFlagsC2 = 0;
        }
        else
        {
          if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
          {
            entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
            FUN_00225bf0_set_state_and_animation(entity, 7, (context.random() & 1u) == 0 ? 5 : 4);
            entity.hitFlagsC2 = 0;
            entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
            entity.verticalVelocity44 = kDAT_003535a4_deathLift;
            entity.pendingDamageBe = 0;
          }
          else
          {
            FUN_00225bf0_set_state_and_animation(entity, 8, (context.random() & 1u) == 0 ? 10 : 9);
          }
          context.FUN_002495a0_release(entity.grabberTarget1a4);
          entity.hitFlagsC2 = 0;
        }
        entity.pendingDamageBe = 0;
      }
    }

    const std::uint16_t state = entity.state60;
    bool implemented = true;
    const std::uint32_t handlerAddress = environment.dispatchTable->stateHandler(
        kPTR_FUN_00325bb0_enemy8dStates, kEnemy8dStateCount, state);
    dispatch(context, state, implemented);
    trace.recordStateDispatch(entity.typeId00, state, handlerAddress, implemented);
    writeBack();
  }

  void FUN_002ed120_stomp_spark(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment)
  {
    entity.fadeRamp62 = static_cast<std::uint16_t>(
        FUN_0023a678_countdown(static_cast<std::int16_t>(entity.fadeRamp62), environment.frameTicks));
    const auto left = static_cast<std::int16_t>(entity.fadeRamp62);
    if (entity.animationA0 == 0)
    {
      const float t = static_cast<float>(entity.sparkLife19c - left) /
                      static_cast<float>(entity.sparkLife19c);
      entity.scaleZ150 = t * 5.0f * 4.0f;
      entity.scale14c = (t + t) * 3.0f;
      if (0 < entity.sparkBlink198)
      {
        entity.sparkBlinkTimer19a = FUN_0023a678_countdown(entity.sparkBlinkTimer19a, environment.frameTicks);
        if (entity.sparkBlinkTimer19a == 0)
        {
          entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 ^ 1u);
          entity.sparkBlinkTimer19a = entity.sparkBlink198;
        }
      }
      if (left == 0)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
      }
      return;
    }
    if (entity.animationA0 == 1 && left == 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
    }
  }

} // namespace orphen::ported::entity
