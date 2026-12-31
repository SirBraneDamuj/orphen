#include <cstdio>
#include "ported/resource/character_stats.h"

#include <cstring>

namespace orphen::ported::resource
{
  namespace
  {
    // FUN_00228e28:149 relocates dword 8 alone -- `*(uGpffffadf8 + 0x20) +=
    // uGpffffadf8` -- which is FUN_00229688's `param_1 + 0x20`.
    constexpr std::size_t kGroupTableDword = 8;
    // FUN_00229688 lines 22-24: the file stores these three as thousandths.
    constexpr float kMilliScale = 1.0f / 1000.0f;

    std::uint32_t u32At(const std::vector<std::uint8_t> &blob, std::size_t offset)
    {
      if (offset + 4 > blob.size())
      {
        return 0;
      }
      std::uint32_t value = 0;
      std::memcpy(&value, blob.data() + offset, sizeof(value));
      return value;
    }

    std::int16_t i16At(const std::vector<std::uint8_t> &blob, std::size_t offset)
    {
      if (offset + 2 > blob.size())
      {
        return 0;
      }
      std::uint16_t value = 0;
      std::memcpy(&value, blob.data() + offset, sizeof(value));
      return static_cast<std::int16_t>(value);
    }
  } // namespace

  bool CharacterStats::load(const std::filesystem::path &discRoot, std::uint32_t scrResource)
  {
    blob_.clear();
    groupTableOffset_ = 0;

    orphen::harness::FlatBinArchive scr;
    if (!scr.open(discRoot / "SCR.BIN"))
    {
      return false;
    }
    // FUN_00223268(1, id, ...): archive index 1 is SCR.BIN.
    blob_ = scr.decode(scrResource);
    if (blob_.size() < 0x40)
    {
      blob_.clear();
      return false;
    }

    // Everything stays file-relative here; the original's relocation only exists
    // because its copy lives at an absolute address.
    groupTableOffset_ = u32At(blob_, kGroupTableDword * 4);
    if (groupTableOffset_ == 0 || groupTableOffset_ + 0x18 > blob_.size())
    {
      blob_.clear();
      groupTableOffset_ = 0;
      return false;
    }
    return true;
  }

  std::optional<StatRecord> CharacterStats::FUN_00229688_record(std::size_t group,
                                                                std::int32_t index) const
  {
    // `piVar3 = blob + *(int *)(groupTable + group * 8)`: the group index is a
    // table of {offset, count} pairs whose offset points at that group's own
    // {records, names, descriptions} triple. Records are the first of the three.
    //
    // **A negative index is legal here.** FUN_00229688 does no bounds check at
    // all, and FUN_0025bae8's group-0 path hands it `type - 0x7C`, which is
    // negative for every attackable thing whose type id sits below the enemy
    // range -- the type 0x62 flyer among them, at -26. The read lands earlier in
    // the same blob and is perfectly deterministic, so it is reproduced rather
    // than rejected. See FUN_0025bae8_record.
    if (blob_.empty() || groupTableOffset_ == 0)
    {
      return std::nullopt;
    }
    const std::uint32_t triple = u32At(blob_, groupTableOffset_ + group * 8);
    if (triple == 0 || triple + 12 > blob_.size())
    {
      return std::nullopt;
    }
    const std::uint32_t records = u32At(blob_, triple);
    const std::int64_t signedAt =
        static_cast<std::int64_t>(records) + static_cast<std::int64_t>(index) * 0x28;
    if (records == 0 || signedAt < 0 ||
        static_cast<std::uint64_t>(signedAt) + 0x28 > blob_.size())
    {
      return std::nullopt;
    }
    const std::size_t at = static_cast<std::size_t>(signedAt);

    StatRecord record;
    record.halfword00 = i16At(blob_, at + 0x00);
    record.halfword02 = i16At(blob_, at + 0x02);
    record.halfword04 = i16At(blob_, at + 0x04);
    record.byte06 = blob_[at + 0x06];
    record.byte07 = blob_[at + 0x07];
    record.byte08 = blob_[at + 0x08];
    record.byte09 = blob_[at + 0x09];
    record.radius0c =
        static_cast<float>(static_cast<std::int32_t>(u32At(blob_, at + 0x0C))) * kMilliScale;
    record.height10 =
        static_cast<float>(static_cast<std::int32_t>(u32At(blob_, at + 0x10))) * kMilliScale;
    record.float14 =
        static_cast<float>(static_cast<std::int32_t>(u32At(blob_, at + 0x14))) * kMilliScale;
    std::memcpy(record.tail18.data(), blob_.data() + at + 0x18, record.tail18.size());
    return record;
  }

  std::optional<StatRecord> CharacterStats::FUN_0025ba98_record(int DAT_00355208_mapPropBank,
                                                                std::int16_t typeId) const
  {
    // The original works in shorts throughout, so a type below 0x272 lands on a
    // negative index -- which FUN_00229688 reads without complaint. Reproduced
    // rather than rejected, exactly as FUN_00229688_record already does.
    std::size_t group = 0;
    std::int32_t index = 0;
    if (typeId < 0x474)
    {
      if (typeId > 0x372)
      {
        group = 15;
        index = static_cast<std::int16_t>(typeId - 0x373);
      }
      else
      {
        if (DAT_00355208_mapPropBank < 0)
        {
          return std::nullopt;
        }
        group = static_cast<std::size_t>(DAT_00355208_mapPropBank);
        index = static_cast<std::int16_t>(typeId - 0x272);
      }
    }
    else
    {
      group = 16;
      index = static_cast<std::int16_t>(typeId - 0x474);
    }
    return FUN_00229688_record(group, index);
  }

  std::uint32_t CharacterStats::groupCount(std::size_t group) const
  {
    if (blob_.empty() || groupTableOffset_ == 0)
    {
      return 0;
    }
    return u32At(blob_, groupTableOffset_ + group * 8 + 4);
  }

  std::string CharacterStats::FUN_00229688_name(std::size_t group, std::int32_t index) const
  {
    if (blob_.empty() || groupTableOffset_ == 0 || index < 0)
    {
      return {};
    }
    const std::uint32_t triple = u32At(blob_, groupTableOffset_ + group * 8);
    if (triple == 0 || triple + 12 > blob_.size())
    {
      return {};
    }
    const std::uint32_t names = u32At(blob_, triple + 4);
    if (names == 0)
    {
      return {};
    }
    const std::uint32_t entry = u32At(blob_, names + static_cast<std::uint32_t>(index) * 4);
    if (entry == 0 || entry + 2 > blob_.size())
    {
      return {};
    }
    std::uint16_t stringOffset = 0;
    std::memcpy(&stringOffset, blob_.data() + entry, sizeof(stringOffset));
    if (stringOffset == 0 || stringOffset >= blob_.size())
    {
      return {};
    }
    std::string text;
    for (std::size_t at = stringOffset; at < blob_.size() && blob_[at] != 0; ++at)
    {
      text.push_back(static_cast<char>(blob_[at]));
    }
    return text;
  }

  std::optional<StatRecord> CharacterStats::FUN_0025bae8_record(std::size_t group,
                                                                std::int16_t id) const
  {
    if (blob_.empty() || groupTableOffset_ == 0)
    {
      return std::nullopt;
    }

    // Group 0 is the enemy table and does not take the id directly: the record
    // index is `(short)(id - 0x7C)`, and there is no count check on this path.
    // For a type below 0x7C that index is negative and the read runs backwards
    // out of the group -- see FUN_00229688_record. For the type 0x62 flyer it
    // lands in the string pool, and the byte FUN_00216140 uses as its element
    // resistance comes out as 46.
    if (group == 0)
    {
      return FUN_00229688_record(0, static_cast<std::int16_t>(id - 0x7C));
    }

    // `if (*(short *)(groupTable + 0xc) < id)` -- the count beside group 1's
    // offset, read as a halfword, and **read at 0x0C whatever group was asked
    // for**. Group 1 holds 27 records and the largest party character id is
    // 0x16, so the party always takes the direct path. Group 2 is the enemy
    // table and its ids are all far above 27, so every enemy takes the scan --
    // which is the whole point of the branch. Indexing this by `group` made it
    // read group 2's own count for a group-2 lookup, which sent every enemy
    // down the direct path and off the end of the group.
    const std::int16_t directCount = i16At(blob_, groupTableOffset_ + 0x0C);
    if (directCount < id)
    {
      const std::uint32_t scanCount = u32At(blob_, groupTableOffset_ + 0x14);
      std::optional<StatRecord> last;
      for (std::uint32_t index = 0; index < scanCount; ++index)
      {
        const auto candidate = FUN_00229688_record(2, static_cast<std::int32_t>(index));
        if (!candidate.has_value())
        {
          break;
        }
        if (candidate->halfword02 == id)
        {
          return candidate;
        }
        last = candidate;
      }
      // A miss leaves the caller holding the last record looked at, and
      // opcode 0x51 uses it: a battle enemy waits for its first tick 0.25 wide
      // and 0.4 tall, which the hardware shows on s14_e013's skeletons.
      return last;
    }
    return FUN_00229688_record(group, id);
  }

} // namespace orphen::ported::resource
