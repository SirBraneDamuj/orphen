#include "ported/entity/original_corridor_boss.h"

#include "ported/battle/battle_tables.h"
#include "ported/battle/battle_target_markers.h"
#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/entity_pool.h"
#include "ported/entity/original_corridor_camera.h"
#include "ported/entity/original_dust_pool.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/entity/original_plume_pool.h"
#include "ported/entity/original_spray_particles.h"
#include "ported/entity/original_white_out.h"
#include "ported/render/original_frame_feedback.h"
#include "ported/render/original_light_table.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    using namespace battle_enemy;
    using orphen::ported::psm2::Vec3;
    namespace control = orphen::ported::battle::control;

    inline constexpr std::uint32_t kPTR_FUN_00325eb0_states = 0x00325EB0;
    inline constexpr std::size_t kStateCount = 13;

    // Every heading in the fight is one of these two: he faces down the
    // corridor (-y) and slides back up it.
    inline constexpr float kDownCorridor = -1.570796012878418f; // 0x353a64..84, aa4, ab4, ae8
    inline constexpr float kUpCorridor = 1.570796012878418f;    // 0x353aa0, aa8, ab0
    inline constexpr float kTau = 6.283184051513672f;           // 0x353ad8, 0x354ad4
    inline constexpr float kFGpffff9af0_heightScale = 0.699999988079071f;

    // DAT_0034EDF0 (0x353... work +0x74): the distances from (0, 28) that make
    // the ten steps of corridor. The eleventh word, 80, is copied and not read.
    inline constexpr std::array<float, 10> kDAT_0034edf0_steps{
        {8.0f, 15.5f, 23.0f, 30.5f, 38.0f, 45.5f, 53.0f, 60.5f, 68.0f, 75.0f}};

    // DAT_0034EE20 / EE40 / EE50: the four hit bodies.
    struct HitBody
    {
      std::uint8_t bone;
      float radius;
      float height;
      Vec3 offset;
    };
    inline constexpr std::array<HitBody, 4> kDAT_0034ee20_hitBodies{{
        {5, 0.1f, 0.2f, {0.0f, 0.0f, -0.05f}},
        {1, 0.4f, 0.8f, {0.0f, 0.0f, -0.5f}},
        {0x20, 0.15f, 1.0f, {0.0f, 0.0f, 0.0f}},
        {0x25, 0.15f, 1.0f, {0.0f, 0.0f, 0.0f}},
    }};
    inline constexpr std::int32_t kHitBodySpawnType = 0xC0;
    inline constexpr std::int32_t kHitBodyType = 0xC6;

    inline constexpr std::int32_t kGroundWaveType = 0x1EC;
    inline constexpr std::int32_t kFootfallType = 0x275;
    inline constexpr std::int32_t kWaveRingType = 0x12C;
    inline constexpr std::int32_t kWaveFlameType = 0x12D;
    inline constexpr std::int32_t kDeathLimbType = 0x1C5;

    inline constexpr std::uint32_t kFlashTint = 0x14C8;
    inline constexpr std::uint32_t kWaveFog = 0x804000;

    // DAT_00355DBC. Slots are biased by nothing; -1 is the original's null.
    struct Work
    {
      EnemyAttackRecords attacks{};                                // +0x00
      std::array<std::int32_t, 4> bodies{{-1, -1, -1, -1}};        // +0x10
      std::uint32_t flashColour54 = 0;                             // +0x54
      std::uint16_t flashTimer58 = 0;                              // +0x58
      std::uint16_t flashSpan5a = 0;                               // +0x5A
      std::int16_t flashPhase5c = 0;                               // +0x5C
      std::uint32_t savedFog6c = 0;                                // +0x6C
      std::uint16_t emberTimer70 = 0;                              // +0x70
      std::int8_t playerLight72 = -1;                              // +0x72
      std::int8_t waveLight73 = -1;                                // +0x73
      std::int16_t playerStepA0 = 0;                               // +0xA0
      std::int16_t bossStepA2 = 0;                                 // +0xA2
      std::int16_t moodA4 = 0;                                     // +0xA4
      std::uint8_t slideA6 = 0;                                    // +0xA6
      std::uint16_t slideTimerA8 = 0;                              // +0xA8
      std::array<std::int32_t, 30> groundWave{};                   // +0xAC
      std::int16_t groundWaveCount124 = 0;                         // +0x124
      std::uint8_t groundWaveHit126 = 0;                           // +0x126
      std::array<std::int32_t, 5> footfalls{};                     // +0x128
      std::int16_t footfallCount13c = 0;                           // +0x13C
      std::array<std::int32_t, 2> shells{{-1, -1}};                // +0x140
      std::array<std::int32_t, 2> fragments{{-1, -1}};             // +0x148
      std::array<std::int32_t, 3> limbs{{-1, -1, -1}};             // +0x150
      std::int8_t healthTenths15c = 0;                             // +0x15C
      bool allocated = false;
    };
    Work &DAT_00355dbc_work()
    {
      static Work value{};
      return value;
    }

    // sGpffffb40a: which of camera shot 4's framings the current slide gets.
    std::int16_t &sGpffffb40a_slideShot()
    {
      static std::int16_t value = 0;
      return value;
    }

    struct Boss
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;
      Work &work;
      OriginalEntity &player;

      std::int32_t ticks() const { return static_cast<std::int32_t>(environment.frameTicks & 0xFFFFu); }
      OriginalEntity *at(std::int32_t index) const
      {
        return index >= 0 && static_cast<std::size_t>(index) < pool.slotCount()
                   ? &pool.slot(static_cast<std::size_t>(index))
                   : nullptr;
      }
      Vec3 bone(std::size_t owner, std::size_t index, const Vec3 &offset = {}) const
      {
        if (environment.FUN_0020dc88_bone_point)
        {
          return environment.FUN_0020dc88_bone_point(owner, index, offset);
        }
        const OriginalEntity &body = pool.slot(owner);
        return Vec3{body.positionX20, body.positionZ24, body.positionY28};
      }
      void camera(std::int16_t shot, std::int16_t sub) const
      {
        FUN_0029eca8_corridor_camera(shot, sub, 0, entity, slot, environment);
      }
      // The line most states open with.
      void fightCamera() const
      {
        if (work.slideA6 == 0)
        {
          camera(9, DAT_00355378_corridorCameraSide());
        }
      }
      void shake(float magnitude, std::int16_t duration) const
      {
        if (environment.FUN_0022dcf0_shake_camera)
        {
          environment.FUN_0022dcf0_shake_camera(magnitude, duration);
        }
      }
      void cue(std::uint16_t id) const { sound(environment, id, entity); }
      // FUN_00267D88 with the volume at -1: heard at full wherever he stands.
      void loudCue(std::uint16_t id) const
      {
        if (environment.FUN_00267d88_playSoundScaled)
        {
          environment.FUN_00267d88_playSoundScaled(id, entity, -1);
        }
      }
      void smearAlpha(std::uint8_t alpha) const
      {
        if (environment.DAT_00343878_frameFeedback != nullptr)
        {
          environment.DAT_00343878_frameFeedback->FUN_00264448_set_alpha(alpha);
        }
      }
      void writeControl(std::uint32_t offset, std::uint32_t width, std::uint32_t value) const
      {
        if (environment.DAT_0031d7b0_writePlayerControl)
        {
          environment.DAT_0031d7b0_writePlayerControl(offset, width, value);
        }
      }
      std::uint32_t readControl(std::uint32_t offset, std::uint32_t width) const
      {
        return environment.DAT_0031d7b0_readPlayerControl
                   ? environment.DAT_0031d7b0_readPlayerControl(offset, width)
                   : 0u;
      }
      void spray(float rise, const Vec3 &where, int count, int speed, std::int16_t life) const
      {
        if (environment.DAT_00355b58_spray != nullptr)
        {
          environment.DAT_00355b58_spray->FUN_0021e088_spawn(rise, where.x, where.y, where.z, count,
                                                             speed, life, 0, 0,
                                                             environment.frameTicks,
                                                             environment.random);
        }
      }
      void dust(float x, float y, float z, float size, float jitterX, float jitterY, float radius,
                std::int16_t life, int outer, int inner) const
      {
        if (environment.DAT_00355a9c_dust != nullptr)
        {
          environment.DAT_00355a9c_dust->FUN_002198a0_spawn_script_ring(
              x, y, z, size, jitterX, jitterY, radius, life, outer, inner, environment.random);
        }
      }
      Vec3 position() const
      {
        return Vec3{entity.positionX20, entity.positionZ24, entity.positionY28};
      }
    };

    // `(short)(timer - ticks)`, stored, and whether it went negative.
    bool expired(std::uint16_t &timer, std::int32_t ticks)
    {
      timer = static_cast<std::uint16_t>(static_cast<std::int32_t>(timer) - ticks);
      return static_cast<std::int16_t>(timer) < 0;
    }

    // `speed * ticks / 32000` along a heading, into the movement request.
    void push(OriginalEntity &entity, float heading, float distance)
    {
      entity.desiredDeltaX30 += distance * std::cos(heading);
      entity.desiredDeltaZ34 += distance * std::sin(heading);
    }

    void walk(Boss &b)
    {
      push(b.entity, b.entity.facingRadians5c, perTick(b.entity.corridorSpeed1a0, b.environment));
    }

    // FUN_002A27E8: how far down the corridor somebody is, from (0, 28).
    float FUN_002a27e8_progress(const OriginalEntity &entity)
    {
      return FUN_0023a6a0_distance_to(entity, 0.0f, 28.0f);
    }

    std::int16_t corridorStep(float progress)
    {
      std::int16_t step = 0;
      for (const float edge : kDAT_0034edf0_steps)
      {
        if (!(edge < progress))
        {
          break;
        }
        ++step;
      }
      return step;
    }

    // FUN_002A37B0.
    void FUN_002a37b0_measure_health(Boss &b)
    {
      const auto left = static_cast<std::int16_t>(b.entity.staggerTimer12a);
      b.work.healthTenths15c =
          left < 1 ? std::int8_t{0}
                   : static_cast<std::int8_t>((static_cast<float>(left) /
                                               static_cast<float>(static_cast<std::int16_t>(
                                                   b.entity.maxHitPoints128))) *
                                              10.0f);
    }

    // FUN_002A03C0. 0 while he is still in the first 30.5 units, otherwise 1..3
    // by how hurt he is.
    void FUN_002a03c0_measure_mood(Boss &b)
    {
      const auto tenths = static_cast<std::uint8_t>(b.work.healthTenths15c);
      b.work.moodA4 = tenths <= 3 ? 3 : tenths <= 6 ? 2 : 1;
      if (b.work.bossStepA2 < 4)
      {
        b.work.moodA4 = 0;
      }
    }

    // FUN_002A0428.
    void FUN_002a0428_pick_move(Boss &b)
    {
      std::uint16_t next = 10;
      if (b.entity.corridorOpened1b8 != 0)
      {
        FUN_002a03c0_measure_mood(b);
        static constexpr std::array<std::uint16_t, 5> fresh{{6, 5, 8, 7, 9}};
        static constexpr std::array<std::uint16_t, 5> hurt{{5, 5, 7, 7, 9}};
        static constexpr std::array<std::uint16_t, 5> dying{{5, 5, 7, 9, 9}};
        if (b.work.moodA4 == 0)
        {
          next = 5;
        }
        else
        {
          const auto &moves = b.work.moodA4 == 1 ? fresh : b.work.moodA4 == 2 ? hurt : dying;
          next = moves[roll(b.environment) % 5u];
        }
      }
      b.entity.corridorPhase1b7 = 0;
      if (static_cast<std::int16_t>(b.player.staggerTimer12a) < 1)
      {
        next = 1;
      }
      b.entity.state60 = next;
    }

    // FUN_002A0548.
    void FUN_002a0548_wait_after_move(Boss &b)
    {
      FUN_002a03c0_measure_mood(b);
      if (b.work.moodA4 == 0)
      {
        b.entity.state60 = 4;
      }
      else
      {
        b.entity.state60 = 3;
        const std::uint32_t rolled = roll(b.environment);
        b.entity.fadeRamp62 = static_cast<std::uint16_t>(
            b.work.moodA4 == 1   ? (rolled % 3u + 4u) * 0x780u
            : b.work.moodA4 == 2 ? 0x780u << (rolled & 1u)
                                 : (rolled & 1u) * 0x780u);
      }
      b.entity.corridorPhase1b7 = 0;
    }

    // FUN_002A0948: a blow has landed. Park Orphen and start the slide.
    void FUN_002a0948_knock_player_back(Boss &b)
    {
      b.cue(0x104);
      b.shake(0.10000000149011612f, 500);
      b.player.freezeTimerBd = 0;
      b.player.hitFlagsC2 = 0;
      b.player.pendingDamageBe = 0;
      b.writeControl(control::kPendingAction0e, 1, 0x0B);
      FUN_00225bc8_set_animation(b.player, 0x32);
      b.work.slideA6 = 2;
      b.work.slideTimerA8 = 0xA00;
      const std::uint32_t rolled = roll(b.environment);
      b.player.battleFlags96 = static_cast<std::uint8_t>(b.player.battleFlags96 & 0xDFu);
      sGpffffb40a_slideShot() = static_cast<std::int16_t>(rolled % 3u + 1u);
    }

    bool strikes(Boss &b, std::size_t record)
    {
      if (b.environment.hitTest == nullptr)
      {
        return false;
      }
      return FUN_002148a8_swept_hit_test(b.entity, b.slot, b.work.attacks.record[record],
                                         *b.environment.hitTest) != 0 &&
             b.player.pendingDamageBe != 0;
    }

    // ------------------------------------------------------------ target marker

    // FUN_002A2DB8. All twenty rows, the empty ones included: those name slot
    // 0, so this also drops the player's own +0x96 bit 0.
    void FUN_002a2db8_unmark_all(Boss &b)
    {
      auto *markers = b.environment.DAT_003253c0_markers;
      if (markers == nullptr)
      {
        return;
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        const std::int32_t slot = markers->entry(index).slot02;
        markers->FUN_00248040_unmark(b.pool, slot);
      }
    }

    // FUN_002A2ED0, with FUN_002A2E28 inlined: his head is the only thing in
    // the fight that can be aimed at, and only while he can be hurt.
    void FUN_002a2ed0_service_marker(Boss &b)
    {
      auto *markers = b.environment.DAT_003253c0_markers;
      if (markers == nullptr)
      {
        return;
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        const std::int32_t slot = markers->entry(index).slot02;
        const OriginalEntity *marked = slot != 0 ? b.at(slot) : nullptr;
        if (marked != nullptr && static_cast<std::int16_t>(marked->staggerTimer12a) < 1)
        {
          markers->FUN_00248040_unmark(b.pool, slot);
        }
      }
      if (b.entity.corridorVulnerable1c0 == 0)
      {
        FUN_002a2db8_unmark_all(b);
        return;
      }
      const std::int32_t head = b.work.bodies[0];
      const OriginalEntity *body = b.at(head);
      if (body == nullptr || static_cast<std::int16_t>(body->staggerTimer12a) < 1)
      {
        return;
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        if (markers->entry(index).slot02 == head)
        {
          return;
        }
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        if (markers->entry(index).kind00 == 0)
        {
          markers->FUN_00247f28_mark(b.pool, head, static_cast<std::int16_t>(index), 2, 0);
          return;
        }
      }
    }

    // ---------------------------------------------------------------- his parts

    // FUN_002A0110.
    void FUN_002a0110_spawn_bodies(Boss &b)
    {
      for (std::size_t index = 0; index < kDAT_0034ee20_hitBodies.size(); ++index)
      {
        const std::size_t made = allocate(kHitBodySpawnType, b.environment);
        if (made >= kEntitySlotCount)
        {
          continue;
        }
        const HitBody &row = kDAT_0034ee20_hitBodies[index];
        b.work.bodies[index] = static_cast<std::int32_t>(made);
        OriginalEntity &body = b.pool.slot(made);
        FUN_00225bc8_set_animation(body, 0);
        body.maxHitPoints128 = 1;
        body.staggerTimer12a = 1;
        body.radius54 = row.radius;
        body.hitVolumeRadius11c = row.radius;
        body.height58 = row.height;
        body.hitVolumeHeight120 = row.height;
        body.battleFlags96 = static_cast<std::uint8_t>(body.battleFlags96 | 0x21u);
        body.descriptorFlags02 = static_cast<std::uint16_t>(body.descriptorFlags02 | 8u);
        // Only +0x00 changes. The model stays the one it was allocated with, a
        // bare square that draws nothing here; 0xC6's own is a monster.
        body.modelTypeId15c = static_cast<std::int16_t>(kHitBodySpawnType);
        body.typeId00 = static_cast<std::int16_t>(kHitBodyType);
        body.groundHeight4c = b.entity.groundHeight4c;
        body.previousGroundHeight50 = b.entity.groundHeight4c;
        body.defence12e = b.entity.defence12e;
        body.halfword04 = 0x89;
      }
    }

    // FUN_002A0270: carry them, and pass on the first hit any of them took.
    void FUN_002a0270_carry_bodies(Boss &b)
    {
      if (!b.work.allocated || b.entity.state60 == 0)
      {
        return;
      }
      for (std::size_t index = 0; index < b.work.bodies.size(); ++index)
      {
        OriginalEntity *body = b.at(b.work.bodies[index]);
        if (body == nullptr)
        {
          continue;
        }
        const HitBody &row = kDAT_0034ee20_hitBodies[index];
        const Vec3 point = b.bone(b.slot, row.bone, row.offset);
        body->positionX20 = point.x;
        body->positionZ24 = point.y;
        body->positionY28 = point.z;
        if (row.bone == 0x20 || row.bone == 0x25)
        {
          body->positionY28 = b.entity.positionY28;
        }
        if (row.bone == 5)
        {
          body->positionX20 = b.entity.positionX20;
          body->positionZ24 = b.entity.positionZ24;
        }
      }
      for (const std::int32_t index : b.work.bodies)
      {
        OriginalEntity *body = b.at(index);
        if (body == nullptr || body->pendingDamageBe == 0)
        {
          continue;
        }
        if (b.entity.pendingDamageBe == 0)
        {
          b.entity.pendingDamageBe = body->pendingDamageBe;
          b.entity.hitFlagsC2 = body->hitFlagsC2;
          b.entity.hitReactionBc = body->hitReactionBc;
        }
        body->pendingDamageBe = 0;
        body->hitFlagsC2 = 0;
      }
    }

    // FUN_002A34B8: a damage shell on bone 5 and the fragment it knocks loose.
    void FUN_002a34b8_break_armour(Boss &b, std::size_t which)
    {
      static constexpr std::array<std::int32_t, 2> shellTypes{{0xF7, 0xF9}};
      static constexpr std::array<std::int32_t, 2> fragmentTypes{{0xF8, 0xFA}};
      // :0x002A3520. FUN_0020DC38 takes this function's own second argument, 7
      // or 8, which Ghidra drops: the whole horn on his model goes, and the
      // shell is the broken one that replaces it.
      if (b.slot < b.environment.boneOverrides.size())
      {
        orphen::ported::model::FUN_0020dc38_hide_bone(b.environment.boneOverrides[b.slot], 7 + which);
      }
      const std::size_t made = allocate(shellTypes[which], b.environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &shell = b.pool.slot(made);
      shell.halfword04 = 0x119;
      FUN_00225bc8_set_animation(shell, 0);
      shell.attachBone194 = 5;
      shell.facingRadians5c = 0.0f;
      shell.positionY28 = 0.10000000149011612f;
      b.work.shells[which] = static_cast<std::int32_t>(made);
      shell.parentSlot192 = static_cast<std::int16_t>(b.slot);
      shell.positionZ24 = 0.0f;
      shell.positionX20 = 0.0f;
      shell.scaleZ150 = 1.0f;
      shell.scale14c = 1.0f;

      const std::size_t loose = allocate(fragmentTypes[which], b.environment);
      if (loose >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &fragment = b.pool.slot(loose);
      const Vec3 point = b.bone(b.slot, 5, Vec3{0.0f, 0.0f, 0.1f});
      fragment.positionX20 = point.x;
      fragment.positionZ24 = point.y;
      fragment.positionY28 = point.z;
      FUN_00225bc8_set_animation(fragment, 1);
      fragment.halfword04 = 0x11;
      fragment.fadeRamp62 = 0x1680;
      fragment.verticalAcceleration48 *= 0.5f;
      b.work.fragments[which] = static_cast<std::int32_t>(loose);
      fragment.facingRadians5c = b.entity.facingRadians5c;
      fragment.scale14c = 1.0f;
      fragment.scaleZ150 = 1.0f;
    }

    std::uint8_t fadeLevel(float remaining)
    {
      return static_cast<std::uint8_t>(static_cast<std::int32_t>(remaining * 124.0f) + 3);
    }

    // FUN_002A3670 over both fragments: fall, land, fade over 180 frames.
    void FUN_002a3740_step_fragments(Boss &b)
    {
      for (std::int32_t &index : b.work.fragments)
      {
        OriginalEntity *fragment = b.at(index);
        if (fragment == nullptr)
        {
          continue;
        }
        if (fragment->state60 == 0 && (fragment->collisionFlags0c & 6u) != 0)
        {
          fragment->state60 = 1;
          FUN_00225bc8_set_animation(*fragment, 0);
        }
        if (fragment->state60 != 1)
        {
          continue;
        }
        if (expired(fragment->fadeRamp62, b.ticks()))
        {
          FUN_00265ec0_destroy_entity(static_cast<std::size_t>(index), b.environment);
          index = -1;
          continue;
        }
        fragment->fadeLevel134 = fadeLevel(
            static_cast<float>(static_cast<std::int16_t>(fragment->fadeRamp62)) / 5760.0f);
      }
    }

    // ----------------------------------------------------------- the ground wave

    // FUN_002A2F90. `links` is how many more pieces follow this one.
    void FUN_002a2f90_spawn_ground_wave(Boss &b,
                                        const OriginalEntity &from,
                                        const Vec3 &where,
                                        std::int16_t links)
    {
      for (std::int32_t &entry : b.work.groundWave)
      {
        if (entry >= 0)
        {
          continue;
        }
        const std::size_t made = allocate(kGroundWaveType, b.environment);
        if (made >= kEntitySlotCount)
        {
          continue;
        }
        OriginalEntity &piece = b.pool.slot(made);
        FUN_00225bc8_set_animation(piece, 0);
        piece.halfword04 = 0x111;
        piece.descriptorFlags02 = 0x2000;
        piece.positionX20 = where.x;
        piece.positionZ24 = where.y;
        piece.positionY28 = where.z;
        piece.attackPower12c = from.attackPower12c;
        piece.corridorLinks198 = links;
        piece.facingRadians5c = kDownCorridor;
        piece.scaleZ150 = 1.0f;
        piece.scale14c = 1.0f;
        piece.height58 = b.player.height58;
        b.work.groundWaveCount124 = static_cast<std::int16_t>(b.work.groundWaveCount124 + 1);
        entry = static_cast<std::int32_t>(made);

        b.spray(0.009999999776482582f, where, 0x14, 100, 0xB4);
        const std::uint32_t colour = (roll(b.environment) & 1u) == 0 ? 0x1E1378FFu : 0x1EC8C8C8u;
        if (b.environment.DAT_00355b6c_plumes != nullptr)
        {
          PlumeEmitterSpawn plume{};
          plume.riseSpeed = 0.004999999888241291f;
          plume.driftSpeed = 0.019999999552965164f;
          plume.driftAngle = piece.facingRadians5c + 3.141592025756836f;
          plume.writeDrift = true;
          plume.size = 1.0f;
          plume.x = where.x;
          plume.y = where.y;
          plume.z = where.z;
          plume.burstCount = 1;
          plume.lifeUnits = 0x3C;
          plume.cycles = 1;
          plume.mode = 0;
          plume.colour = colour;
          b.environment.DAT_00355b6c_plumes->FUN_0021f6e8_open_emitter(plume);
        }
        b.shake(0.10000000149011612f, 100);
        return;
      }
    }

    // FUN_002A3148 over all thirty. A piece hits with record 2, once per wave,
    // and on its first frame plants the next one half a unit ahead.
    void FUN_002a3268_step_ground_wave(Boss &b)
    {
      if (b.work.groundWaveCount124 < 1)
      {
        b.work.groundWaveHit126 = 0;
        return;
      }
      for (std::int32_t &entry : b.work.groundWave)
      {
        OriginalEntity *piece = b.at(entry);
        if (piece == nullptr)
        {
          continue;
        }
        const auto slot = static_cast<std::size_t>(entry);
        if (b.work.groundWaveHit126 == 0 && b.environment.hitTest != nullptr &&
            FUN_002148a8_swept_hit_test(*piece, slot, b.work.attacks.record[2],
                                        *b.environment.hitTest) != 0)
        {
          b.work.groundWaveHit126 = 1;
        }
        if (piece->timelineCursorA8 == 0 && (piece->flags06 & 4u) != 0)
        {
          if (piece->corridorLinks198 >= 0)
          {
            const Vec3 next{piece->positionX20 + std::cos(piece->facingRadians5c) * 0.5f,
                            piece->positionZ24 + std::sin(piece->facingRadians5c) * 0.5f,
                            piece->positionY28};
            piece->corridorLinks198 = static_cast<std::int16_t>(piece->corridorLinks198 - 1);
            FUN_002a2f90_spawn_ground_wave(b, *piece, next, piece->corridorLinks198);
          }
          piece->spawnParam94 = static_cast<std::int8_t>(piece->spawnParam94 + 1);
        }
        if ((piece->flags06 & 1u) != 0)
        {
          FUN_00265ec0_destroy_entity(slot, b.environment);
          entry = -1;
          b.work.groundWaveCount124 = static_cast<std::int16_t>(b.work.groundWaveCount124 - 1);
        }
      }
    }

    // ------------------------------------------------------------ his footsteps

    // FUN_002A2378.
    void FUN_002a2378_foot_dust(Boss &b, const Vec3 &foot)
    {
      const float ground = b.entity.positionY28;
      b.dust(foot.x, foot.y, ground - 0.30000001192092896f, 0.30000001192092896f,
             0.10000000149011612f, 0.30000001192092896f, 0.10000000149011612f, 0x28, 3, 5);
    }

    // FUN_002A32C8: a cracked slab under him, one of three clips, five at most.
    void FUN_002a32c8_spawn_footfall(Boss &b, float alongOffset)
    {
      for (std::int32_t &entry : b.work.footfalls)
      {
        if (entry >= 0)
        {
          continue;
        }
        const std::size_t made = allocate(kFootfallType, b.environment);
        if (made >= kEntitySlotCount)
        {
          continue;
        }
        OriginalEntity &slab = b.pool.slot(made);
        FUN_00225bc8_set_animation(slab, static_cast<std::uint16_t>(roll(b.environment) % 3u));
        slab.positionX20 = b.entity.positionX20;
        slab.halfword04 = 0x111;
        slab.positionZ24 = b.entity.positionZ24 + alongOffset;
        entry = static_cast<std::int32_t>(made);
        b.work.footfallCount13c = static_cast<std::int16_t>(b.work.footfallCount13c + 1);
        slab.positionY28 = b.entity.positionY28;
        slab.facingRadians5c = kDownCorridor;
        slab.scale14c = 1.0f;
        slab.scaleZ150 = 1.0f;
        return;
      }
    }

    // FUN_002A3460.
    void FUN_002a3460_step_footfalls(Boss &b)
    {
      if (b.work.footfallCount13c <= 0)
      {
        return;
      }
      for (std::int32_t &entry : b.work.footfalls)
      {
        const OriginalEntity *slab = b.at(entry);
        if (slab != nullptr && (slab->flags06 & 1u) != 0)
        {
          FUN_00265ec0_destroy_entity(static_cast<std::size_t>(entry), b.environment);
          entry = -1;
          b.work.footfallCount13c = static_cast<std::int16_t>(b.work.footfallCount13c - 1);
        }
      }
    }

    // FUN_002A23A0, the wrapper's tail: what his feet do, off the clip.
    void FUN_002a23a0_footsteps(Boss &b)
    {
      const OriginalEntity &entity = b.entity;
      if ((entity.halfword08 & 1u) != 0)
      {
        return;
      }
      // 0x58C088 is pool slot 1, which is the camera.
      float fromCamera = 0.0f;
      if (b.environment.camera != nullptr)
      {
        const Vec3 &eye = b.environment.camera->DAT_0058c0a8_eye();
        fromCamera = FUN_0023a6a0_distance_to(entity, eye.x, eye.y);
      }
      if (!(fromCamera <= 20.0f))
      {
        return;
      }
      const bool dusty = fromCamera <= b.environment.DAT_00355628_drawDistance;
      const std::uint16_t clip = entity.animationA0;
      if (clip == 2 || clip == 3)
      {
        const float nearness = (25.0f - FUN_0023a4e8_distance(b.player, entity)) / 25.0f;
        if ((entity.flags06 & 4u) == 0 ||
            (entity.timelineCursorA8 != 4 && entity.timelineCursorA8 != 0x0C))
        {
          return;
        }
        if (dusty)
        {
          FUN_002a2378_foot_dust(b, b.bone(b.slot, entity.timelineCursorA8 == 4 ? 0x27 : 0x22));
        }
        if (nearness <= 1.0f && 0.0f <= nearness)
        {
          b.shake((nearness * 100.0f) / 1000.0f, 0x96);
        }
        b.cue(0xF3);
        FUN_002a32c8_spawn_footfall(b, 0.0f);
        FUN_002a32c8_spawn_footfall(b, 1.0f);
        FUN_002a32c8_spawn_footfall(b, -1.0f);
      }
      else if (clip == 1 || clip == 0x13)
      {
        if (entity.timelineCursorA8 == 6 && (entity.flags06 & 8u) != 0)
        {
          b.cue(0x106);
          if (dusty)
          {
            FUN_002a2378_foot_dust(b, b.bone(b.slot, 0x22, Vec3{0.0f, -0.2f, 0.0f}));
          }
        }
      }
      else if (clip == 0x0E || clip == 0x1B)
      {
        if ((entity.flags06 & 4u) != 0 && dusty)
        {
          FUN_002a2378_foot_dust(b, b.bone(b.slot, 0x22, Vec3{0.0f, 0.2f, 0.0f}));
          FUN_002a2378_foot_dust(b, b.bone(b.slot, 0x27, Vec3{0.0f, 0.2f, 0.0f}));
        }
      }
    }

    // -------------------------------------------------------------- the lights

    orphen::ported::render::LightTable::Slot *claimLight(Boss &b, std::int8_t &index)
    {
      auto *lights = b.environment.DAT_00343888_lights;
      if (lights == nullptr)
      {
        return nullptr;
      }
      if (index < 0)
      {
        index = static_cast<std::int8_t>(lights->FUN_00266008_allocateFromThree());
      }
      return index < 0 ? nullptr : &lights->slot(static_cast<std::uint32_t>(index));
    }

    // FUN_002A1FB8: where both of them are, the red light that creeps up on
    // Orphen as he runs out of corridor, and the drop at the end of it.
    void FUN_002a1fb8_measure_corridor(Boss &b)
    {
      if (b.entity.state60 == 0x0B)
      {
        return;
      }
      if (9 < b.work.playerStepA0)
      {
        if (b.work.slideA6 == 6)
        {
          return;
        }
        b.entity.freezeTimerBd = 0;
        b.work.slideA6 = 6;
        b.player.pendingDamageBe = 999;
        b.entity.state60 = 1;
        b.player.positionZ24 -= 1.0f;
        b.player.groundHeight4c -= 10.0f;
        return;
      }
      const float progress = FUN_002a27e8_progress(b.player);
      const float first = kDAT_0034edf0_steps.front();
      if (!(progress < first))
      {
        const float through = (progress - first) / (kDAT_0034edf0_steps.back() - first);
        if (auto *light = claimLight(b, b.work.playerLight72))
        {
          light->radius = 20.0f;
          light->red = static_cast<std::uint8_t>(static_cast<std::int32_t>(through * 200.0f));
          light->green = static_cast<std::uint8_t>(static_cast<std::int32_t>(through * 50.0f));
          light->blue = 0;
          light->x = b.player.positionX20 + std::cos(kDownCorridor);
          light->y = b.player.positionZ24 + std::sin(kDownCorridor);
          light->z = b.player.positionY28 + 1.0f;
        }
      }
      b.work.playerStepA0 = corridorStep(progress);
      b.work.bossStepA2 = corridorStep(FUN_002a27e8_progress(b.entity));
    }

    // ------------------------------------------------------------ the great wave

    // FUN_002EE680.
    void FUN_002ee680_spawn_flame(float scale,
                                  const Vec3 &where,
                                  bool looping,
                                  std::int16_t life,
                                  const ActorEnvironment &environment)
    {
      const std::size_t made = allocate(kWaveFlameType, environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &flame = environment.entityPool->slot(made);
      flame.positionX20 = where.x;
      flame.positionZ24 = where.y;
      flame.previousGroundHeight50 = where.z;
      flame.positionY28 = where.z;
      flame.groundHeight4c = where.z;
      if (looping)
      {
        // FUN_0023A620(flame, 1, 8).
        flame.stateResetA4 = 0;
        flame.animationA0 = 1;
        flame.timelineCursorA8 = static_cast<std::uint16_t>((roll(environment) % 8u) * 2u);
      }
      flame.scaleZ150 = scale;
      flame.scale14c = scale;
      flame.fadeRamp62 = static_cast<std::uint16_t>(life);
      flame.waveLife19c = static_cast<float>(life);
      flame.waveBase198 = scale;
    }

    // FUN_002A1D50 with FUN_002EE548 inlined: one ring at his bone 12.
    void FUN_002a1d50_spawn_ring(Boss &b)
    {
      const Vec3 point = b.bone(b.slot, 0x0C);
      const std::size_t made = allocate(kWaveRingType, b.environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &ring = b.pool.slot(made);
      ring.scale14c = 1.0f;
      ring.scaleZ150 = 1.0f;
      ring.positionX20 = point.x;
      ring.positionZ24 = point.y;
      ring.positionY28 = b.entity.positionY28;
      ring.previousGroundHeight50 = b.entity.groundHeight4c;
      ring.groundHeight4c = b.entity.groundHeight4c;
      ring.fadeRamp62 = 0x12C0;
    }

    // FUN_002A2828: the wave's burst. Orange fog, embers, the screen whiting
    // out as it peaks, and a light that swells to 30 and shrinks away again.
    void FUN_002a2828_step_burst(Boss &b)
    {
      Work &work = b.work;
      if (work.flashPhase5c == 0)
      {
        return;
      }
      b.smearAlpha(0x50);
      if (b.environment.set_DAT_00355678_fogColour)
      {
        b.environment.set_DAT_00355678_fogColour(kWaveFog);
      }
      std::int32_t level = 0;
      if (work.flashPhase5c == 1)
      {
        if (expired(work.flashTimer58, b.ticks()))
        {
          for (int count = 0; count < 10; ++count)
          {
            const float reach = static_cast<float>(roll(b.environment) % 5u + 1u) * 2.0f;
            const float angle =
                (static_cast<float>((roll(b.environment) % 0x24u) * 10u) * kTau) / 360.0f;
            const auto life =
                static_cast<std::int16_t>((roll(b.environment) % 3u + 1u) * 0xC80u);
            FUN_002ee680_spawn_flame(0.5f,
                                     Vec3{b.entity.positionX20 + reach * std::cos(angle),
                                          b.entity.positionZ24 + reach * std::sin(angle),
                                          b.entity.positionY28 + 0.30000001192092896f},
                                     true, life, b.environment);
          }
          work.flashTimer58 = 0x640;
          work.flashPhase5c = 2;
        }
        const float through =
            static_cast<float>(static_cast<std::int16_t>(work.flashSpan5a) -
                               static_cast<std::int16_t>(work.flashTimer58)) /
            static_cast<float>(static_cast<std::int16_t>(work.flashSpan5a));
        if (0.20000000298023224f < through)
        {
          b.shake((through * 100.0f) / 1000.0f, 400);
        }
        if (0.5f < through)
        {
          level = static_cast<std::int32_t>(through * 256.0f);
        }
      }
      if (work.flashPhase5c == 2)
      {
        if (expired(work.flashTimer58, b.ticks()))
        {
          work.flashPhase5c = 3;
        }
        level = 0;
      }
      if (work.flashPhase5c == 3)
      {
        b.loudCue(0x100);
        work.flashPhase5c = 4;
        b.entity.corridorGlow1b2 = 0;
        work.flashTimer58 = 0x640;
      }
      if (work.flashPhase5c == 4 && expired(work.flashTimer58, b.ticks()))
      {
        work.flashSpan5a = 0x640;
        work.flashPhase5c = 5;
        work.flashTimer58 = 0x640;
      }
      if (work.flashPhase5c == 5)
      {
        work.flashPhase5c = 6;
      }
      if (work.flashPhase5c == 6 && expired(work.flashTimer58, b.ticks()))
      {
        if (b.environment.set_DAT_00355678_fogColour)
        {
          b.environment.set_DAT_00355678_fogColour(work.savedFog6c);
        }
        work.flashPhase5c = 0;
        b.entity.corridorGlow1b2 = 0;
        return;
      }
      if (b.environment.DAT_0025d0e0_screenFade != nullptr)
      {
        b.environment.DAT_0025d0e0_screenFade->FUN_0025d0e0_set_overlay(
            work.flashColour54, static_cast<std::uint8_t>(level));
      }

      float swell = 0.0f;
      b.entity.corridorGlow1b2 = static_cast<std::uint16_t>(
          b.entity.corridorGlow1b2 +
          (work.flashPhase5c == 6 ? 0 : b.ticks()));
      const auto glow = static_cast<std::int16_t>(b.entity.corridorGlow1b2);
      if (work.flashPhase5c < 3)
      {
        swell = static_cast<float>(glow) / 4800.0f;
      }
      else if (work.flashPhase5c == 4)
      {
        swell = static_cast<float>(0x640 - glow) / 1600.0f;
      }
      else
      {
        if (work.waveLight73 >= 0 && b.environment.DAT_00343888_lights != nullptr)
        {
          auto &light =
              b.environment.DAT_00343888_lights->slot(static_cast<std::uint32_t>(work.waveLight73));
          light.radius = 0.0f;
          light.red = light.green = light.blue = 0;
        }
        return;
      }
      if (auto *light = claimLight(b, work.waveLight73))
      {
        light->radius = swell * 30.0f;
        light->red = 0xFF;
        light->green = 0xAA;
        light->blue = 0;
        light->x = b.entity.positionX20;
        light->y = b.entity.positionZ24;
        light->z = b.entity.positionY28;
      }
      if (expired(work.emberTimer70, b.ticks()))
      {
        b.spray(0.009999999776482582f, b.position(), 10, 500, 600);
        work.emberTimer70 = 0x40;
      }
    }

    // ---------------------------------------------------------------- the player

    // FUN_00245978: his new home spot is wherever the slide left him.
    void FUN_00245978_record_home(Boss &b)
    {
      const auto tenths = [](float value)
      {
        return static_cast<std::uint32_t>(
            static_cast<std::uint16_t>(static_cast<std::int16_t>(static_cast<std::int32_t>(value * 10.0f))));
      };
      const std::uint32_t x = tenths(b.player.positionX20);
      const std::uint32_t y = tenths(b.player.positionZ24);
      const std::uint32_t z = tenths(b.player.positionY28);
      b.writeControl(control::kPosX26, 2, x);
      b.writeControl(control::kPosX14, 2, x);
      b.writeControl(control::kPosY28, 2, y);
      b.writeControl(control::kPosY16, 2, y);
      b.writeControl(control::kPosZ2a, 2, z);
      b.writeControl(control::kPosZ18, 2, z);
    }

    // FUN_002A1DB0: Orphen's slide.
    void FUN_002a1db0_slide_player(Boss &b)
    {
      Work &work = b.work;
      if (!work.allocated)
      {
        return;
      }
      if (b.environment.set_DAT_0035521d_mayWalkHome)
      {
        b.environment.set_DAT_0035521d_mayWalkHome(1 < work.playerStepA0);
      }
      if (work.slideA6 != 0)
      {
        b.player.flags06 = static_cast<std::uint16_t>(b.player.flags06 & 0xFFEFu);
        FUN_002a2db8_unmark_all(b);
      }
      if (work.slideA6 == 9)
      {
        // FUN_00249388(.., 0x4000, boss): his target is the boss himself, not
        // the head the marker table lists.
        b.writeControl(control::kTarget2c, 2, static_cast<std::uint32_t>(b.slot));
        b.writeControl(control::kPendingAction0e, 1, 6);
        FUN_00245978_record_home(b);
        work.slideA6 = 0;
      }
      else if (work.slideA6 == 2)
      {
        b.camera(4, sGpffffb40a_slideShot());
        if (expired(work.slideTimerA8, b.ticks()))
        {
          work.slideA6 = 9;
          return;
        }
        const float left =
            static_cast<float>(static_cast<std::int16_t>(work.slideTimerA8)) / 2560.0f;
        push(b.player, kDownCorridor, perTick(left * 90.0f, b.environment));
        // FUN_002A2708: dust off both feet.
        for (const std::size_t foot : {std::size_t{4}, std::size_t{8}})
        {
          const Vec3 at = b.bone(0, foot);
          b.dust(at.x, at.y, at.z - 0.30000001192092896f, 0.20000000298023224f,
                 0.10000000149011612f, 0.30000001192092896f, 0.10000000149011612f, 0x32, 2, 1);
        }
      }
    }

    // ---------------------------------------------------------------- the states

    // FUN_0029FE08.
    void state0_init(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      entity.scale14c = 1.0f;
      entity.scaleZ150 = 1.0f;
      entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 | 1u);
      b.work = Work{};
      b.work.allocated = true;
      b.work.groundWave.fill(-1);
      b.work.footfalls.fill(-1);
      applyStats(entity, b.environment);
      entity.height58 *= kFGpffff9af0_heightScale;
      entity.hitVolumeHeight120 *= kFGpffff9af0_heightScale;
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x98u);
      FUN_00216078_fill_attack_records(static_cast<std::int16_t>(entity.typeId00), b.work.attacks,
                                       b.environment);
      FUN_002a37b0_measure_health(b);
      if (b.environment.set_DAT_0035521d_mayWalkHome)
      {
        b.environment.set_DAT_0035521d_mayWalkHome(true);
      }
      FUN_002a0110_spawn_bodies(b);
      if (b.environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = b.environment.FUN_0023f8b8_bind_battle_actor(b.slot);
      }
      FUN_00225bf0_set_state_and_animation(entity, 1, 0);
    }

    void eitherAnimation(Boss &b, std::uint16_t even, std::uint16_t odd)
    {
      FUN_00225bc8_set_animation(b.entity, (roll(b.environment) & 1u) == 0 ? even : odd);
    }

    // FUN_002A0620.
    void state1_idle(Boss &b)
    {
      b.entity.corridorVulnerable1c0 = 0;
      if (b.entity.corridorPhase1b7 == 0)
      {
        b.entity.facingRadians5c = kDownCorridor;
        eitherAnimation(b, 1, 0);
        b.entity.fadeRamp62 = 0x1680;
        b.entity.corridorPhase1b7 = 1;
      }
      if (expired(b.entity.fadeRamp62, b.ticks()))
      {
        b.entity.corridorPhase1b7 = 0;
      }
    }

    // FUN_002A06B0.
    void state2_long_wait(Boss &b)
    {
      b.fightCamera();
      b.entity.corridorVulnerable1c0 = 1;
      if (b.entity.corridorPhase1b7 == 0)
      {
        b.entity.facingRadians5c = kDownCorridor;
        eitherAnimation(b, 1, 0);
        b.entity.fadeRamp62 = 0x4B00;
        b.entity.corridorPhase1b7 = 1;
      }
      if (expired(b.entity.fadeRamp62, b.ticks()))
      {
        FUN_002a0428_pick_move(b);
      }
    }

    // FUN_002A0770.
    void state3_wait(Boss &b)
    {
      b.fightCamera();
      b.entity.corridorVulnerable1c0 = 1;
      if (b.entity.corridorPhase1b7 == 0)
      {
        b.entity.facingRadians5c = kDownCorridor;
        eitherAnimation(b, 9, 0x17);
        b.entity.corridorPhase1b7 = 1;
      }
      if (expired(b.entity.fadeRamp62, b.ticks()) && b.work.slideA6 == 0)
      {
        FUN_002a0428_pick_move(b);
      }
    }

    // FUN_002A0848.
    void state4_wait_for_slide(Boss &b)
    {
      b.fightCamera();
      b.entity.corridorVulnerable1c0 = 1;
      if (b.entity.corridorPhase1b7 == 0)
      {
        b.entity.facingRadians5c = kDownCorridor;
        static constexpr std::array<std::uint16_t, 3> clips{{9, 0x13, 0x17}};
        FUN_00225bc8_set_animation(b.entity, clips[roll(b.environment) % 3u]);
        b.entity.corridorPhase1b7 = 1;
      }
      if (b.work.slideA6 == 0)
      {
        FUN_002a0428_pick_move(b);
      }
    }

    void beginAttack(Boss &b, std::uint16_t clip, float speed, std::uint8_t phase)
    {
      FUN_00225bc8_set_animation(b.entity, clip);
      b.entity.facingRadians5c = kDownCorridor;
      b.entity.corridorSpeed1a0 = speed;
      b.entity.corridorPhase1b7 = phase;
      FUN_00215e48_clear_hit_set(b.entity);
      b.player.battleFlags96 = static_cast<std::uint8_t>(b.player.battleFlags96 | 0x20u);
    }

    // FUN_002A0A10 (charge) and FUN_002A0B68 (walk): the body is the blow.
    void state5_6_run_down(Boss &b, bool charge)
    {
      b.fightCamera();
      b.entity.corridorVulnerable1c0 = 1;
      if (b.entity.corridorPhase1b7 == 0)
      {
        beginAttack(b, charge ? 0x13 : 2, charge ? 80.0f : 40.0f, charge ? 10 : 1);
      }
      if (charge && b.entity.corridorPhase1b7 == 10)
      {
        if ((b.entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(b.entity, 3);
          b.entity.corridorPhase1b7 = 0x14;
        }
        return;
      }
      if (strikes(b, 0))
      {
        FUN_002a0948_knock_player_back(b);
        FUN_002a0548_wait_after_move(b);
      }
      walk(b);
    }

    // FUN_002A0C98 (from a charge) and FUN_002A0E58 (from a walk).
    void state7_8_strike(Boss &b, bool charge)
    {
      b.fightCamera();
      b.entity.corridorVulnerable1c0 = 1;
      if (b.entity.corridorPhase1b7 == 0)
      {
        beginAttack(b, charge ? 3 : 2, charge ? 80.0f : 40.0f, 10);
      }
      if (b.entity.corridorPhase1b7 == 10)
      {
        if (FUN_0023a4e8_distance(b.entity, b.player) <= 1.0f)
        {
          FUN_00225bc8_set_animation(b.entity, 0x16);
          b.entity.corridorPhase1b7 = 0x14;
        }
        else
        {
          walk(b);
        }
      }
      else if (b.entity.corridorPhase1b7 == 0x14)
      {
        if ((b.entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(b.entity, 0x11);
          b.entity.corridorPhase1b7 = 0x1E;
        }
      }
      else if (b.entity.corridorPhase1b7 == 0x1E)
      {
        if (strikes(b, 1))
        {
          FUN_002a0948_knock_player_back(b);
        }
        if ((b.entity.flags06 & 1u) != 0)
        {
          FUN_002a0548_wait_after_move(b);
        }
      }
    }

    // FUN_002A1020.
    void state9_ground_wave(Boss &b)
    {
      b.fightCamera();
      b.entity.corridorVulnerable1c0 = 1;
      if (b.entity.corridorPhase1b7 == 0)
      {
        FUN_00225bc8_set_animation(b.entity, 0x1A);
        b.entity.corridorPhase1b7 = 10;
        b.player.battleFlags96 = static_cast<std::uint8_t>(b.player.battleFlags96 & 0xDFu);
      }
      if (b.entity.corridorPhase1b7 == 10)
      {
        if (b.entity.timelineCursorA8 == 8 && (b.entity.flags06 & 4u) != 0)
        {
          b.cue(0xF5);
          b.cue(0xFF);
          Vec3 point = b.bone(b.slot, 0x0C);
          point.x = b.entity.positionX20;
          point.z = b.entity.positionY28;
          b.work.groundWaveHit126 = 0;
          FUN_002a2f90_spawn_ground_wave(b, b.entity, point, 10);
          b.entity.corridorPhase1b7 = 0x14;
        }
      }
      else if (b.entity.corridorPhase1b7 == 0x14)
      {
        b.smearAlpha(100);
        if ((b.entity.flags06 & 1u) != 0)
        {
          b.entity.corridorPhase1b7 = 0x1E;
        }
      }
      else if (b.entity.corridorPhase1b7 == 0x1E)
      {
        FUN_002a0548_wait_after_move(b);
      }
    }

    // FUN_002A1180.
    void state10_opening(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      Work &work = b.work;
      entity.corridorVulnerable1c0 = 0;
      const bool clipEnded = (entity.flags06 & 1u) != 0;
      const bool newColumn = (entity.flags06 & 4u) != 0;
      switch (entity.corridorPhase1b7)
      {
      case 0:
        b.camera(-1, 0);
        b.camera(0x0B, 1);
        FUN_00225bc8_set_animation(entity, 0x1D);
        entity.corridorPhase1b7 = 10;
        return;

      case 10:
        b.camera(0x0C, 1);
        if (entity.timelineCursorA8 == 6 && newColumn)
        {
          if (b.environment.DAT_00355a9c_dust != nullptr)
          {
            const float ground = entity.groundHeight4c - 0.5f;
            b.environment.DAT_00355a9c_dust->FUN_00219af0_spawn_impact(
                entity.positionX20, entity.positionZ24, ground, 0.800000011920929f,
                0.10000000149011612f, 0.10000000149011612f, 0.6000000238418579f, 0x3C, 5, 10, 0,
                false, b.environment.random);
            b.environment.DAT_00355a9c_dust->FUN_00219af0_spawn_impact(
                entity.positionX20, entity.positionZ24, ground, 0.800000011920929f,
                0.10000000149011612f, 0.30000001192092896f, 0.10000000149011612f, 100, 5, 10, 0,
                false, b.environment.random);
          }
          b.shake(0.5f, 500);
          b.cue(0xF5);
        }
        if (clipEnded)
        {
          b.camera(-1, 0);
          b.camera(0x0B, 1);
          FUN_00225bc8_set_animation(entity, 0x1E);
          entity.corridorPhase1b7 = 0x14;
        }
        return;

      case 0x14:
        b.camera(0x0B, 1);
        if (entity.timelineCursorA8 == 6 && newColumn)
        {
          b.cue(0xFB);
        }
        if (!clipEnded)
        {
          return;
        }
        FUN_00225bc8_set_animation(entity, 5);
        entity.corridorRingEvery1b0 = 0x1E0;
        entity.corridorRingTimer1ae = 0x1E0;
        entity.corridorPhase1b7 = 0x1E;
        entity.corridorRings1ac = 0;
        b.player.battleFlags96 = static_cast<std::uint8_t>(b.player.battleFlags96 & 0xDFu);
        b.camera(-1, 0);
        b.camera(10, 1);
        return;

      case 0x1E:
        b.smearAlpha(0x78);
        b.camera(10, 1);
        if (clipEnded)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
          entity.corridorPhase1b7 = 0x28;
        }
        if (entity.timelineCursorA8 != 0x0E || !newColumn)
        {
          return;
        }
        b.cue(0xF5);
        b.cue(0xFF);
        FUN_002a1d50_spawn_ring(b);
        b.spray(0.009999999776482582f, b.position(), 100, 300, 200);
        work.emberTimer70 = 0x60;
        b.shake(0.20000000298023224f, 500);
        entity.corridorRings1ac = static_cast<std::uint8_t>(entity.corridorRings1ac + 1);
        work.flashColour54 = 0xFFFFFF;
        work.savedFog6c = b.environment.DAT_00355678_fogColour;
        return;

      case 0x28:
        b.camera(10, 1);
        if (entity.corridorRings1ac < 3)
        {
          if (expired(entity.corridorRingTimer1ae, b.ticks()))
          {
            FUN_002a1d50_spawn_ring(b);
            entity.corridorRings1ac = static_cast<std::uint8_t>(entity.corridorRings1ac + 1);
            entity.corridorRingTimer1ae = entity.corridorRingEvery1b0;
          }
          return;
        }
        work.flashSpan5a = 0x12C0;
        work.flashTimer58 = 0x12C0;
        work.flashPhase5c = 1;
        entity.fadeRamp62 = 0xF00;
        entity.corridorPhase1b7 = 0x32;
        b.camera(-1, 0);
        return;

      case 0x32:
        b.camera(0, 2);
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          entity.fadeRamp62 = 0x2580;
          entity.corridorPhase1b7 = 0x3C;
          b.cue(0xFF);
          work.groundWaveHit126 = 0;
          FUN_002a2f90_spawn_ground_wave(
              b, entity,
              Vec3{b.player.positionX20 + std::cos(kUpCorridor) * 4.0f,
                   b.player.positionZ24 + std::sin(kUpCorridor) * 4.0f, b.player.positionY28},
              10);
        }
        return;

      case 0x3C:
        b.smearAlpha(0);
        b.camera(9, DAT_00355378_corridorCameraSide());
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          entity.state60 = 5;
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
          entity.corridorOpened1b8 = static_cast<std::uint8_t>(entity.corridorOpened1b8 + 1);
          entity.corridorPhase1b7 = 0;
        }
        return;

      default:
        return;
      }
    }

    void clearSmear(Boss &b)
    {
      if (b.environment.DAT_00343878_frameFeedback != nullptr)
      {
        b.environment.DAT_00343878_frameFeedback->FUN_00264470_set_alpha_and_transform(0, 0, 0, 0, 0,
                                                                                       0);
      }
    }

    // FUN_002A1690. False once he has freed himself.
    bool state11_death(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      Work &work = b.work;
      entity.corridorVulnerable1c0 = 0;
      if (entity.corridorPhase1b7 == 0)
      {
        for (const std::int8_t light : {work.playerLight72, work.waveLight73})
        {
          if (light >= 0 && b.environment.DAT_00343888_lights != nullptr)
          {
            b.environment.DAT_00343888_lights->slot(static_cast<std::uint32_t>(light)).radius = 0.0f;
          }
        }
        FUN_00225bc8_set_animation(entity, 0x1B);
        entity.corridorSpeed1a0 = 80.0f;
        entity.corridorPhase1b7 = 10;
        entity.facingRadians5c = kDownCorridor;
        entity.fadeRamp62 = 0x1680;
        b.camera(-1, 0);
        b.camera(7, 1);
      }
      if (entity.corridorPhase1b7 >= 0x14)
      {
        b.camera(8, 1);
      }
      switch (entity.corridorPhase1b7)
      {
      case 10:
      {
        b.camera(7, 1);
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
          FUN_00225bc8_set_animation(entity, 0x1C);
          entity.corridorPhase1b7 = 0x14;
          b.camera(-1, 0);
          b.camera(8, 1);
          return true;
        }
        if ((entity.flags06 & 1u) != 0)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        }
        const float left = static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62)) / 5760.0f;
        push(entity, kUpCorridor, perTick(left * 80.0f, b.environment));
        break;
      }
      case 0x14:
        if (entity.timelineCursorA8 == 6 && (entity.flags06 & 4u) != 0)
        {
          b.cue(0x108);
        }
        if ((entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 0x19);
          static constexpr std::array<std::int8_t, 3> bones{{1, 0x20, 0x25}};
          static constexpr std::array<float, 3> scales{{1.0f, 0.5f, 0.5f}};
          for (std::size_t index = 0; index < bones.size(); ++index)
          {
            const std::size_t made = allocate(kDeathLimbType, b.environment);
            if (made >= kEntitySlotCount)
            {
              continue;
            }
            OriginalEntity &limb = b.pool.slot(made);
            limb.positionX20 = 0.0f;
            limb.positionZ24 = 0.0f;
            limb.positionY28 = 0.0f;
            limb.halfword04 = 0x119;
            limb.attachBone194 = bones[index];
            limb.scale14c = scales[index];
            limb.scaleZ150 = scales[index];
            limb.parentSlot192 = static_cast<std::int16_t>(b.slot);
            work.limbs[index] = static_cast<std::int32_t>(made);
            // FUN_0023A620(limb, 0, 9).
            limb.stateResetA4 = 0;
            limb.animationA0 = 0;
            limb.timelineCursorA8 = static_cast<std::uint16_t>((roll(b.environment) % 9u) * 2u);
          }
          entity.fadeRamp62 = 0x1680;
          entity.corridorPhase1b7 = 0x1E;
          b.loudCue(0x109);
          return true;
        }
        break;
      case 0x1E:
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          entity.fadeRamp62 = 0x1680;
          entity.corridorPhase1b7 = 0x28;
        }
        break;
      case 0x28:
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          FUN_0023abb0_arm_white_out(0xFFFFFF);
          entity.corridorPhase1b7 = 0x32;
        }
        break;
      case 0x32:
        if (FUN_0023abd0_step_white_out(b.environment))
        {
          b.loudCue(0x107);
          entity.corridorPhase1b7 = 0x3C;
          entity.corridorFadeSpan1b4 = 0x780;
          entity.fadeRamp62 = 0x780;
          for (std::int32_t &limb : work.limbs)
          {
            if (limb >= 0)
            {
              FUN_00265ec0_destroy_entity(static_cast<std::size_t>(limb), b.environment);
              limb = -1;
            }
          }
        }
        break;
      case 0x3C:
      {
        b.smearAlpha(0x6E);
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          b.camera(-1, 0);
          clearSmear(b);
          if (b.environment.DAT_00355060_setScriptWork)
          {
            b.environment.DAT_00355060_setScriptWork(0, 3000);
          }
          FUN_00265ec0_destroy_entity(b.slot, b.environment);
          return false;
        }
        entity.fadeLevel134 =
            fadeLevel(static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62)) /
                      static_cast<float>(static_cast<std::int16_t>(entity.corridorFadeSpan1b4)));
        for (const std::int32_t index : work.shells)
        {
          if (OriginalEntity *shell = b.at(index))
          {
            shell->fadeLevel134 = entity.fadeLevel134;
          }
        }
        break;
      }
      default:
        break;
      }
      // His limbs' crackle, restarted each time the first one's clip ends.
      const OriginalEntity *limb = b.at(work.limbs[0]);
      if (limb != nullptr && (limb->flags06 & 1u) != 0)
      {
        b.loudCue(0x109);
      }
      return true;
    }

    // FUN_002A1C18.
    void state12_flinch(Boss &b)
    {
      b.fightCamera();
      b.entity.corridorVulnerable1c0 = 0;
      if (b.entity.corridorPhase1b7 == 0)
      {
        FUN_00225bc8_set_animation(b.entity, 0x0E);
        b.entity.corridorSpeed1a0 = 90.0f;
        b.entity.corridorPhase1b7 = 1;
        b.entity.facingRadians5c = kDownCorridor;
        b.entity.fadeRamp62 = 0xA00;
      }
      if (expired(b.entity.fadeRamp62, b.ticks()))
      {
        b.entity.corridorPhase1b7 = 0;
        b.entity.state60 = 4;
        return;
      }
      const float left =
          static_cast<float>(static_cast<std::int16_t>(b.entity.fadeRamp62)) / 2560.0f;
      push(b.entity, kUpCorridor, perTick(left * 90.0f, b.environment));
    }

    // -------------------------------------------------------------- the wrapper

    // FUN_0029F960:13-72, everything he runs while the fight is on.
    void serviceFight(Boss &b)
    {
      if (b.work.slideA6 == 0)
      {
        if ((b.player.collisionFlags0c & 0x1000u) == 0)
        {
          b.writeControl(control::kPendingAction0e, 1, 0x0B);
        }
        else if (b.readControl(control::kPendingAction0e, 1) == 0x0B)
        {
          b.writeControl(control::kPendingAction0e, 1, 6);
        }
      }
      clearSmear(b);
      if (b.environment.camera != nullptr)
      {
        b.environment.camera->setRoll(0.0f);
        b.environment.camera->setZoomLog2(orphen::ported::camera::FUN_00218230_zoomLog2(1.0f));
      }
      FUN_002a1fb8_measure_corridor(b);
      FUN_002a2828_step_burst(b);
      FUN_002a3268_step_ground_wave(b);
      FUN_002a3460_step_footfalls(b);
      FUN_002a3740_step_fragments(b);
      FUN_002a2ed0_service_marker(b);

      std::uint16_t &flash = b.entity.corridorFlash1bc;
      if (flash == 0)
      {
        b.entity.fadeColor138 = 0;
      }
      else
      {
        flash = countdown(flash, b.environment);
        b.entity.fadeColor138 = kFlashTint;
      }
      for (const std::int32_t index : b.work.shells)
      {
        if (OriginalEntity *shell = b.at(index))
        {
          shell->fadeColor138 = b.entity.fadeColor138;
        }
      }
      if (0 < static_cast<std::int16_t>(b.player.staggerTimer12a) &&
          0.0f < b.player.verticalVelocity44)
      {
        b.player.verticalVelocity44 = 0.0f;
      }
    }

    // FUN_0029FCD8 and FUN_0029FD88.
    void FUN_0029fcd8_action_check(Boss &b)
    {
      const Record record{b.environment, b.entity.battleActorRecord198};
      if (static_cast<std::int16_t>(b.entity.staggerTimer12a) < 1 || !record.valid())
      {
        return;
      }
      const std::uint8_t action = record.read().pendingAction0e;
      if (action == 0)
      {
        return;
      }
      if (action == 0x0E)
      {
        b.player.halfword04 = static_cast<std::uint16_t>(b.player.halfword04 & 0xFF7Fu);
        FUN_002a0428_pick_move(b);
        b.camera(-1, 0);
        b.entity.spawnParam94 = 0x0E;
      }
      record.setPending(0);
    }

    // FUN_0029F960:80-147.
    void takeDamage(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      if (entity.corridorVulnerable1c0 != 0 && entity.hitReactionBc >= 0x18)
      {
        if (entity.hitReactionBc == 0x19)
        {
          FUN_00245978_record_home(b);
        }
        b.loudCue(0xF6);
        const auto damage = static_cast<std::int16_t>(entity.pendingDamageBe);
        const auto before = static_cast<std::int16_t>(entity.staggerTimer12a);
        if (b.environment.FUN_002d5630_damage_bar)
        {
          b.environment.FUN_002d5630_damage_bar(
              true, before, static_cast<std::int16_t>(entity.maxHitPoints128), damage);
        }
        entity.corridorPhase1b7 = 0;
        entity.staggerTimer12a = static_cast<std::uint16_t>(before - damage);
        FUN_002a37b0_measure_health(b);
        if (b.work.healthTenths15c < 6 && b.work.shells[0] < 0)
        {
          FUN_002a34b8_break_armour(b, 0);
        }
        if (b.work.healthTenths15c < 4 && b.work.shells[1] < 0)
        {
          FUN_002a34b8_break_armour(b, 1);
        }
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          entity.corridorFlash1bc = 0;
          // FUN_00246290: the player's half of the battle is over.
          b.writeControl(control::kFlags38, 4, b.readControl(control::kFlags38, 4) | 4u);
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
          FUN_00225bf0_set_state_and_animation(entity, 0x0B, 0x1C);
        }
        else
        {
          entity.corridorFlash1bc = 0x780;
          FUN_00225bf0_set_state_and_animation(entity, 0x0C, 0x0E);
        }
      }
      entity.hitFlagsC2 = 0;
      entity.pendingDamageBe = 0;
    }
  } // namespace

  void FUN_0029f960_corridor_boss(OriginalEntity &entity,
                                  std::size_t slot,
                                  const ActorEnvironment &environment,
                                  ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    EntityPool &pool = *environment.entityPool;
    Boss b{entity, slot, environment, pool, DAT_00355dbc_work(), pool.slot(0)};
    if (static_cast<std::int16_t>(b.player.staggerTimer12a) < 1)
    {
      return;
    }
    if (entity.spawnParam94 != 0)
    {
      serviceFight(b);
    }
    FUN_002a0270_carry_bodies(b);
    FUN_0029fcd8_action_check(b);

    if (entity.freezeTimerBd != 0)
    {
      entity.freezeTimerBd = static_cast<std::int8_t>(entity.freezeTimerBd - 1);
      if (entity.freezeTimerBd != 0)
      {
        return;
      }
    }
    if (entity.pendingDamageBe != 0)
    {
      takeDamage(b);
    }

    trace.recordStateDispatch(entity.typeId00, entity.state60,
                              environment.dispatchTable->stateHandler(kPTR_FUN_00325eb0_states,
                                                                      kStateCount, entity.state60),
                              true);
    switch (entity.state60)
    {
    case 0:
      state0_init(b);
      break;
    case 1:
      state1_idle(b);
      break;
    case 2:
      state2_long_wait(b);
      break;
    case 3:
      state3_wait(b);
      break;
    case 4:
      state4_wait_for_slide(b);
      break;
    case 5:
    case 6:
      state5_6_run_down(b, entity.state60 == 5);
      break;
    case 7:
    case 8:
      state7_8_strike(b, entity.state60 == 7);
      break;
    case 9:
      state9_ground_wave(b);
      break;
    case 10:
      state10_opening(b);
      break;
    case 11:
      if (!state11_death(b))
      {
        // The original runs its tail on the cleared slot, where every test
        // reads zero.
        return;
      }
      break;
    case 12:
      state12_flinch(b);
      break;
    default:
      break;
    }

    if (entity.spawnParam94 != 0)
    {
      FUN_002a1db0_slide_player(b);
    }
    FUN_002a23a0_footsteps(b);
  }

  // FUN_002EE288. Life comes in on +0x62; it grows to 26 across and drops
  // three flames on its rim every five frames.
  void FUN_002ee288_wave_ring(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment)
  {
    if (entity.spawnParam94 == 0)
    {
      entity.animationA0 = 1;
      entity.spawnParam94 = 1;
      entity.waveBase198 = static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62));
      entity.waveTimer19c = 0xA0;
      entity.waveEvery19e = 0xA0;
      return;
    }
    if (entity.state60 != 0)
    {
      return;
    }
    entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
    if (entity.fadeRamp62 == 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    const float through =
        (entity.waveBase198 - static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62))) /
        entity.waveBase198;
    entity.scale14c = through * 25.0f + 1.0f;
    if (0.30000001192092896f < through)
    {
      // The original counts +0x62 down a second time here, but from the value
      // it held before the first, so it stores the same number.
      entity.scaleZ150 = through * 12.5f + 1.0f;
    }
    entity.waveTimer19c = countdown(entity.waveTimer19c, environment);
    if (entity.waveTimer19c != 0)
    {
      return;
    }
    const auto rim = static_cast<float>(
        static_cast<std::int16_t>(static_cast<std::int32_t>(through * 25.0f - 1.0f)));
    for (int count = 0; count < 3; ++count)
    {
      const float angle = (static_cast<float>((roll(environment) % 0x24u) * 10u) * kTau) / 360.0f;
      const auto life = static_cast<std::int16_t>((roll(environment) % 3u + 1u) * 0xC80u);
      const float lift = static_cast<float>((roll(environment) % 0x14u) * 10u) / 100.0f;
      FUN_002ee680_spawn_flame(1.0f,
                               Vec3{entity.positionX20 + rim * std::cos(angle),
                                    entity.positionZ24 + rim * std::sin(angle),
                                    entity.positionY28 + lift},
                               false, life, environment);
    }
    entity.waveTimer19c = entity.waveEvery19e;
  }

  // FUN_002EE5C8.
  void FUN_002ee5c8_wave_flame(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment)
  {
    if (entity.animationA0 == 1)
    {
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 == 0)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      const float scale = (static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62)) /
                           entity.waveLife19c) *
                              5.0f +
                          entity.waveBase198;
      entity.scale14c = scale;
      entity.scaleZ150 = scale;
    }
    else if ((entity.flags06 & 1u) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
    }
  }
} // namespace orphen::ported::entity
