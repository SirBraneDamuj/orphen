// orphen_music_export: render every SND.BIN resource the music tables name to a
// 16-bit stereo WAV, through the port's own sequencer, VAB voices and SPU2
// reverb -- the same SoundEngine path a scene's music slots run on.
//
//   orphen_music_export --disc-root disc --out out/music [--lenders file]
//                       [--loops N] [--fade S] [--max S] [--only RES]
//
// The three category tables come from SCR.BIN resource 199 (see
// SoundEngine::loadMusicTables). A resource named by several records is
// rendered once, with the first record's volume and reverb.
//
// == Length ==
//
// A sequence that loops forever (CC6 = 127) is played until it has taken
// `--loops` loops, then faded over `--fade` seconds. One with a finite count or
// no loop is played to its end-of-track plus whatever release tail the voices
// still hold. `--max` caps either.
//
// == Borrowed banks ==
//
// A resource whose section 1 reads "NV<digit>" carries no samples and plays on
// the VAB in channel <digit> (music slot <digit> - 3) -- see
// SequencePlayer::borrowedSlot. Which resource sits in that slot is a property
// of the scene, not of the resource, so `--lenders` supplies it: one
// "<resource> <lender resource>" pair per line.
//
// Writes manifest.csv alongside the WAVs.

#include "harness/flat_bin_archive.h"
#include "ported/sound/original_sound_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
  namespace snd = orphen::ported::sound;

  constexpr std::uint32_t kScrSoundCueResource = 199;
  constexpr int kSampleRate = static_cast<int>(snd::kSpuBaseSampleRate);
  // One mixer call per 60 Hz frame, as --sound-dump does.
  constexpr std::size_t kChunkFrames = static_cast<std::size_t>(kSampleRate / 60);
  // Release tails are allowed to ring this long after end-of-track.
  constexpr double kMaxTailSeconds = 10.0;

  bool writeWav(const std::filesystem::path &path, const std::vector<float> &interleaved)
  {
    std::ofstream file(path, std::ios::binary);
    if (!file)
    {
      return false;
    }
    const auto dataBytes = static_cast<std::uint32_t>(interleaved.size() * 2);
    const auto put32 = [&](std::uint32_t v) { file.write(reinterpret_cast<const char *>(&v), 4); };
    const auto put16 = [&](std::uint16_t v) { file.write(reinterpret_cast<const char *>(&v), 2); };
    file.write("RIFF", 4);
    put32(36 + dataBytes);
    file.write("WAVEfmt ", 8);
    put32(16);
    put16(1);
    put16(2);
    put32(static_cast<std::uint32_t>(kSampleRate));
    put32(static_cast<std::uint32_t>(kSampleRate) * 4);
    put16(4);
    put16(16);
    file.write("data", 4);
    put32(dataBytes);
    for (const float sample : interleaved)
    {
      const float clamped = std::clamp(sample, -1.0f, 1.0f);
      put16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(clamped * 32767.0f))));
    }
    return true;
  }

  struct Reference
  {
    std::size_t category = 0;
    std::size_t index = 0;
  };

  struct Options
  {
    std::filesystem::path discRoot = "disc";
    std::filesystem::path out = "out/music";
    std::filesystem::path lenders;
    int loops = 2;
    double fadeSeconds = 10.0;
    double maxSeconds = 600.0;
    int only = -1;
    bool tables = false;
  };
} // namespace

int main(int argc, char **argv)
{
  Options options;
  for (int i = 1; i < argc; ++i)
  {
    const std::string argument = argv[i];
    const bool hasValue = i + 1 < argc;
    if (argument == "--disc-root" && hasValue)
      options.discRoot = argv[++i];
    else if (argument == "--out" && hasValue)
      options.out = argv[++i];
    else if (argument == "--lenders" && hasValue)
      options.lenders = argv[++i];
    else if (argument == "--loops" && hasValue)
      options.loops = std::atoi(argv[++i]);
    else if (argument == "--fade" && hasValue)
      options.fadeSeconds = std::atof(argv[++i]);
    else if (argument == "--max" && hasValue)
      options.maxSeconds = std::atof(argv[++i]);
    else if (argument == "--tables")
      options.tables = true;
    else if (argument == "--only" && hasValue)
      options.only = std::atoi(argv[++i]);
    else
    {
      std::cerr << "unknown argument " << argument << '\n';
      return 2;
    }
  }

  orphen::harness::FlatBinArchive scr;
  orphen::harness::FlatBinArchive sndArchive;
  if (!scr.open(options.discRoot / "SCR.BIN") || !sndArchive.open(options.discRoot / "SND.BIN"))
  {
    std::cerr << "SCR.BIN / SND.BIN not found under " << options.discRoot << '\n';
    return 1;
  }
  const std::vector<std::uint8_t> resource199 = scr.decode(kScrSoundCueResource);

  std::map<int, int> lenders;
  if (!options.lenders.empty())
  {
    std::ifstream file(options.lenders);
    int resource = 0;
    int lender = 0;
    while (file >> resource >> lender)
    {
      lenders[resource] = lender;
    }
  }

  // Every resource the tables name, in table order, with every record that
  // names it.
  snd::SoundEngine tables;
  if (!tables.loadMusicTables(resource199))
  {
    std::cerr << "music tables unreadable: " << tables.diagnostic() << '\n';
    return 1;
  }
  std::vector<std::uint16_t> order;
  std::map<std::uint16_t, std::vector<Reference>> references;
  for (std::size_t category = 0; category < snd::kMusicCategoryCount; ++category)
  {
    for (std::size_t index = 0; index < tables.musicRecordCount(category); ++index)
    {
      const snd::MusicRecord *record = tables.musicRecord(category, index);
      if (record == nullptr)
        continue;
      if (!references.contains(record->sndResource))
        order.push_back(record->sndResource);
      references[record->sndResource].push_back({category, index});
    }
  }

  // --tables: "<category> <index> <resource>" per record, and nothing else.
  if (options.tables)
  {
    for (std::size_t category = 0; category < snd::kMusicCategoryCount; ++category)
      for (std::size_t index = 0; index < tables.musicRecordCount(category); ++index)
        std::cout << category << ' ' << index << ' ' << tables.musicRecord(category, index)->sndResource << '\n';
    return 0;
  }

  std::filesystem::create_directories(options.out);
  std::ofstream manifest(options.out / "manifest.csv");
  manifest << "snd,file,records,volume,reverb_type,reverb_depth,borrowed_from,seconds,loops_taken,"
              "loop_forever,ended,peak,rms,clipped_samples,status\n";

  for (const std::uint16_t resource : order)
  {
    if (options.only >= 0 && resource != options.only)
      continue;

    const Reference first = references[resource].front();
    const snd::MusicRecord record = *tables.musicRecord(first.category, first.index);

    std::ostringstream records;
    for (const Reference &reference : references[resource])
    {
      records << (records.tellp() > 0 ? " " : "") << 'c' << reference.category << ':' << reference.index;
    }
    char name[32];
    std::snprintf(name, sizeof(name), "snd%03u.wav", static_cast<unsigned>(resource));

    auto engine = std::make_unique<snd::SoundEngine>();
    engine->setMusicSolo(true);

    const std::vector<std::uint8_t> bank = sndArchive.raw(resource);
    constexpr std::size_t kTargetSlot = 7;
    std::string status = "ok";
    int borrowedFrom = -1;

    if (!engine->FUN_00205938_load_slot(kTargetSlot, resource, record.volume, bank,
                                        record.reverbType, record.reverbDepth))
    {
      status = "no sequence";
    }
    const int lenderSlot = engine->musicSlot(kTargetSlot).borrowedSlot();
    if (status == "ok" && lenderSlot >= 0)
    {
      const auto found = lenders.find(resource);
      if (found == lenders.end() || lenderSlot == static_cast<int>(kTargetSlot))
      {
        status = "borrowed bank, lender unknown";
      }
      else
      {
        borrowedFrom = found->second;
        const std::vector<std::uint8_t> lenderBank = sndArchive.raw(static_cast<std::uint32_t>(found->second));
        // Load the lender silently: its own sequence is never started.
        engine->FUN_00205938_load_slot(static_cast<std::size_t>(lenderSlot),
                                       static_cast<std::uint16_t>(found->second), 0, lenderBank);
      }
    }

    std::vector<float> pcm;
    bool loopForever = false;
    bool ended = false;
    std::uint32_t loopsTaken = 0;
    if (status == "ok")
    {
      engine->FUN_00205d90_play_slot(kTargetSlot, snd::SequencePlayer::kFaderFull);
      const auto maxFrames = static_cast<std::size_t>(options.maxSeconds * kSampleRate);
      const auto fadeFrames = static_cast<std::size_t>(options.fadeSeconds * kSampleRate);
      const auto tailFrames = static_cast<std::size_t>(kMaxTailSeconds * kSampleRate);
      std::size_t fadeStart = 0;
      bool fading = false;
      std::size_t endFrame = 0;
      std::vector<float> chunk(kChunkFrames * 2);

      while (pcm.size() / 2 < maxFrames + fadeFrames)
      {
        const snd::SequencePlayer &player = engine->musicSlot(kTargetSlot);
        const std::size_t at = pcm.size() / 2;
        if (!fading && (static_cast<int>(player.loopsTaken()) >= options.loops || at >= maxFrames))
        {
          fading = true;
          fadeStart = at;
          loopForever = player.playing();
        }
        if (fading && at >= fadeStart + fadeFrames)
          break;
        if (!player.playing() && !fading)
        {
          if (!ended)
          {
            ended = true;
            endFrame = at;
          }
          if (!player.audible() || at >= endFrame + tailFrames)
            break;
        }

        engine->mix(chunk.data(), kChunkFrames);
        for (std::size_t frame = 0; frame < kChunkFrames; ++frame)
        {
          float gain = 1.0f;
          if (fading)
          {
            const double t = static_cast<double>(at + frame - fadeStart) / static_cast<double>(fadeFrames);
            gain = static_cast<float>(std::max(0.0, 1.0 - t));
          }
          pcm.push_back(chunk[frame * 2] * gain);
          pcm.push_back(chunk[frame * 2 + 1] * gain);
        }
      }
      loopsTaken = engine->musicSlot(kTargetSlot).loopsTaken();
      if (engine->musicSlot(kTargetSlot).desynced())
        status = "desynced";
    }

    float peak = 0.0f;
    double sumSquares = 0.0;
    std::size_t clipped = 0;
    for (const float sample : pcm)
    {
      peak = std::max(peak, std::fabs(sample));
      sumSquares += static_cast<double>(sample) * sample;
      clipped += std::fabs(sample) >= 0.9999f ? 1 : 0;
    }
    const double rms = pcm.empty() ? 0.0 : std::sqrt(sumSquares / static_cast<double>(pcm.size()));
    const double seconds = static_cast<double>(pcm.size() / 2) / kSampleRate;

    if (!pcm.empty())
      writeWav(options.out / name, pcm);

    manifest << resource << ',' << (pcm.empty() ? "" : name) << ',' << records.str() << ','
             << static_cast<int>(record.volume) << ',' << record.reverbType << ','
             << (record.reverbDepth & 0xFFFE) << ',' << borrowedFrom << ',' << seconds << ','
             << loopsTaken << ',' << (loopForever ? 1 : 0) << ',' << (ended ? 1 : 0) << ',' << peak
             << ',' << rms << ',' << clipped << ',' << status << '\n';
    std::cout << name << "  " << seconds << " s  " << status << '\n';
  }
  return 0;
}
