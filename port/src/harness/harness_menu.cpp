#include "harness/harness_menu.h"

#include <SDL_opengl.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <string>

namespace orphen::harness
{

  namespace
  {
    using namespace panel;
    using orphen::ported::debug::PlayerParam;
    using orphen::ported::debug::PlayerParamStep;
    using Glyphs = std::vector<orphen::ported::debug::DebugGlyph>;

    // The bar's text sits this far down the strip.
    constexpr int kBarTextTop = 2;
    // A dropdown row's leading columns: the check box and the gap after it.
    constexpr int kCheckColumns = 2;
    // The gap between an item's label and its shortcut.
    constexpr int kShortcutGap = 3;

    // The Player Params panel, in character columns from the text's left edge.
    // "HP   -10 -1  999  +1 +10"
    constexpr int kParamColumns = 24;
    constexpr int kValueColumn = 13; // three digits, right-aligned
    struct ButtonColumn
    {
      PlayerParamStep step;
      int column;
      const char *text;
    };
    constexpr std::array<ButtonColumn, 4> kButtonColumns = {{
        {PlayerParamStep::Down10, 5, "-10"},
        {PlayerParamStep::Down1, 9, "-1"},
        {PlayerParamStep::Up1, 17, "+1"},
        {PlayerParamStep::Up10, 20, "+10"},
    }};
    struct ParamRow
    {
      PlayerParam param;
      const char *label;
    };
    constexpr std::array<ParamRow, 3> kParamRows = {{
        {PlayerParam::HitPoints, "HP"},
        {PlayerParam::Strength, "STR"},
        {PlayerParam::Defence, "DEF"},
    }};

    float unitX(int pixelX, float scale) { return static_cast<float>(pixelX) / scale; }
    float unitY(int pixelY, float scale) { return static_cast<float>(pixelY) / scale; }

    int dropdownColumns(const Menu &menu)
    {
      int label = 0;
      int shortcut = 0;
      for (const auto &item : menu.items)
      {
        label = std::max(label, static_cast<int>(item.label.size()));
        shortcut = std::max(shortcut, static_cast<int>(item.shortcut.size()));
      }
      return kCheckColumns + label + (shortcut > 0 ? kShortcutGap + shortcut : 0);
    }

    int paramValue(const PlayerParamsView &view, PlayerParam param)
    {
      switch (param)
      {
      case PlayerParam::HitPoints: return view.hitPoints;
      case PlayerParam::Strength: return view.strength;
      case PlayerParam::Defence: return view.defence;
      }
      return 0;
    }

    std::string rightAligned(int value, int width)
    {
      std::string text = std::to_string(value);
      if (static_cast<int>(text.size()) < width)
      {
        text.insert(0, static_cast<std::size_t>(width) - text.size(), ' ');
      }
      return text;
    }

    // The Settings panel. "VOLUME  -10 -1  100%  +1 +10"
    constexpr int kSettingsColumns = 28;
    constexpr int kVolumeValueColumn = 15; // "100%", right-aligned
    struct VolumeButton
    {
      int delta;
      int column;
      const char *text;
    };
    constexpr std::array<VolumeButton, 4> kVolumeButtons = {{
        {-10, 8, "-10"},
        {-1, 12, "-1"},
        {1, 21, "+1"},
        {10, 24, "+10"},
    }};

    // The Voice Check panel. "-100 -10 -1   1234  +1 +10 +100"
    constexpr int kVoiceCheckColumns = 30;
    constexpr int kVoiceFieldColumn = 12;
    constexpr int kVoiceFieldWidth = 6; // five digits and the cursor
    constexpr int kVoiceRightColumn = 26; // STOP and the PLAY buttons
    struct VoiceStepButton
    {
      int delta;
      int column;
      const char *text;
    };
    // FUN_002696a0's six pad steps: L1/R1 100, L2/R2 10, left/right 1.
    constexpr std::array<VoiceStepButton, 6> kVoiceStepButtons = {{
        {-100, 0, "-100"},
        {-10, 5, "-10"},
        {-1, 9, "-1"},
        {1, 19, "+1"},
        {10, 22, "+10"},
        {100, 26, "+100"},
    }};

    // The Map Select panel: a row of section steppers, then the section's
    // entries six to a row, "MP0124 " each.
    constexpr int kMapSelectColumns = 42;
    constexpr int kMapSelectEntryWidth = 7;
    constexpr int kMapSelectEntriesPerRow = kMapSelectColumns / kMapSelectEntryWidth;

    // The Inventory panel's columns.
    //   "TRIANGLE <  Sword of the Fallen Devil >"
    //   "01 Sword of the Fallen Devil TRI   -  1  +"
    constexpr int kInventoryColumns = 40;
    constexpr int kLoadoutPrevColumn = 9;
    constexpr int kLoadoutNameColumn = 12;
    constexpr int kLoadoutNextColumn = 38;
    constexpr int kItemNameColumn = 3;
    constexpr int kItemNameWidth = 25;
    constexpr int kItemSlotColumn = 29;
    constexpr int kItemLessColumn = 34;
    constexpr int kItemCountColumn = 36;
    constexpr int kItemMoreColumn = 39;
    // DAT_003437A0's slot order, which is DAT_0031D168's.
    constexpr std::array<const char *, 3> kSlotNames = {"TRIANGLE", "CIRCLE", "CROSS"};
    constexpr std::array<const char *, 3> kSlotShortNames = {"TRI", "CIR", "CRO"};

    // Button ids. Player Params: param * 4 + step. Inventory: an item's count
    // buttons are item * 2 + (more), the loadout's are kLoadoutButtonBase +
    // slot * 2 + (next), and a character tab's kCharacterButtonBase + row.
    constexpr int kLoadoutButtonBase = 0x1000;
    // A character tab is kCharacterButtonBase + its loadout row.
    constexpr int kCharacterButtonBase = 0x2000;

    int paramButtonId(PlayerParam param, PlayerParamStep step)
    {
      return static_cast<int>(param) * 4 + static_cast<int>(step);
    }

    std::string hexByte(int value)
    {
      static constexpr char kDigits[] = "0123456789ABCDEF";
      return std::string{kDigits[(value >> 4) & 0xF], kDigits[value & 0xF]};
    }
  } // namespace

  int MenuBarLayout::titleAt(int pixelX, int pixelY) const
  {
    for (std::size_t index = 0; index < titles.size(); ++index)
    {
      if (titles[index].contains(unitX(pixelX, scale), unitY(pixelY, scale)))
      {
        return static_cast<int>(index);
      }
    }
    return -1;
  }

  int MenuBarLayout::itemAt(int pixelX, int pixelY) const
  {
    if (openMenu < 0 || !dropdown.contains(unitX(pixelX, scale), unitY(pixelY, scale)))
    {
      return -1;
    }
    const float y = unitY(pixelY, scale) - dropdown.top - kPadding;
    if (y < 0.0f)
    {
      return -1;
    }
    const int row = static_cast<int>(y) / kRowPitch;
    const int rows = static_cast<int>((dropdown.height - 2.0f * kPadding) / kRowPitch);
    return row < rows ? row : -1;
  }

  bool MenuBarLayout::covers(int pixelX, int pixelY) const
  {
    const float x = unitX(pixelX, scale);
    const float y = unitY(pixelY, scale);
    if (y >= 0.0f && y < static_cast<float>(kMenuBarHeight) && x >= 0.0f && x < screenWidth)
    {
      return true;
    }
    return openMenu >= 0 && dropdown.contains(x, y);
  }

  MenuBarLayout layoutMenuBar(int framebufferWidth, int framebufferHeight, const MenuBar &bar, int openMenu)
  {
    MenuBarLayout layout;
    layout.scale = scaleFor(framebufferHeight);
    layout.screenWidth = static_cast<float>(framebufferWidth) / layout.scale;
    float x = static_cast<float>(kMargin);
    for (const auto &menu : bar)
    {
      // One column of room either side of the title.
      const float width = static_cast<float>((menu.title.size() + 2) * kAdvance);
      layout.titles.push_back(Rect{x, 0.0f, width, static_cast<float>(kMenuBarHeight)});
      x += width;
    }
    if (openMenu >= 0 && openMenu < static_cast<int>(bar.size()))
    {
      const Menu &menu = bar[static_cast<std::size_t>(openMenu)];
      layout.openMenu = openMenu;
      layout.dropdown = Rect{layout.titles[static_cast<std::size_t>(openMenu)].left,
                             static_cast<float>(kMenuBarHeight),
                             static_cast<float>(dropdownColumns(menu) * kAdvance + 2 * kPadding),
                             static_cast<float>(static_cast<int>(menu.items.size()) * kRowPitch + 2 * kPadding)};
    }
    return layout;
  }

  void drawMenuBar(const DebugTextRenderer &text,
                   const DebugFont &font,
                   int framebufferWidth,
                   int framebufferHeight,
                   const MenuBarLayout &layout,
                   const MenuBar &bar,
                   int hoveredTitle,
                   int hoveredItem)
  {
    const float scale = layout.scale;
    const Menu *open = layout.openMenu >= 0 ? &bar[static_cast<std::size_t>(layout.openMenu)] : nullptr;
    {
      OverlayState state(framebufferWidth, framebufferHeight);
      fillPanel(scale, 0.0f, 0.0f, layout.screenWidth, static_cast<float>(kMenuBarHeight));
      // A rule under the bar, so it reads as chrome rather than as one more
      // panel floating over the world.
      fillRect(scale, 0.0f, static_cast<float>(kMenuBarHeight) - 1.0f, layout.screenWidth, 1.0f, kHeadingRed,
               kHeadingGreen, kHeadingBlue, 0.5f);
      for (std::size_t index = 0; index < layout.titles.size(); ++index)
      {
        const Rect &title = layout.titles[index];
        if (static_cast<int>(index) == layout.openMenu)
        {
          fillRect(scale, title.left, title.top, title.width, title.height - 1.0f, kHeadingRed, kHeadingGreen,
                   kHeadingBlue, 0.35f);
        }
        else if (static_cast<int>(index) == hoveredTitle)
        {
          fillRect(scale, title.left, title.top, title.width, title.height - 1.0f, 1.0f, 1.0f, 1.0f, 0.12f);
        }
      }
      if (open != nullptr)
      {
        const Rect &box = layout.dropdown;
        // Twice: a dropdown hangs over the tree, and one coat of the panel
        // colour leaves the tree's rows legible through it.
        fillPanel(scale, box.left, box.top, box.width, box.height);
        fillPanel(scale, box.left, box.top, box.width, box.height);
        strokeRect(scale, box.left, box.top, box.width, box.height, kHeadingRed, kHeadingGreen, kHeadingBlue, 0.5f);
        for (std::size_t index = 0; index < open->items.size(); ++index)
        {
          const MenuItem &item = open->items[index];
          const float top = box.top + kPadding + static_cast<float>(index) * kRowPitch;
          if (static_cast<int>(index) == hoveredItem)
          {
            fillRect(scale, box.left + 2.0f, top, box.width - 4.0f, kRowPitch, 1.0f, 1.0f, 1.0f, 0.15f);
          }
          if (item.checkable)
          {
            const float size = 10.0f;
            const float left = box.left + kPadding + 1.0f;
            const float boxTop = top + (kRowPitch - size) * 0.5f;
            strokeRect(scale, left, boxTop, size, size, 1.0f, 1.0f, 1.0f, 0.8f);
            if (item.checked)
            {
              fillRect(scale, left + 2.0f, boxTop + 2.0f, size - 4.0f, size - 4.0f, kHeadingRed, kHeadingGreen,
                       kHeadingBlue, 1.0f);
            }
          }
        }
      }
    }

    Glyphs titles;
    for (std::size_t index = 0; index < layout.titles.size(); ++index)
    {
      appendText(titles, bar[index].title, static_cast<int>(layout.titles[index].left) + kAdvance, kBarTextTop,
                 static_cast<int>(bar[index].title.size()));
    }
    drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale, titles, 1.0f, 1.0f, 1.0f);

    if (open != nullptr)
    {
      const Rect &box = layout.dropdown;
      const int columns = dropdownColumns(*open);
      Glyphs labels;
      Glyphs shortcuts;
      for (std::size_t index = 0; index < open->items.size(); ++index)
      {
        const MenuItem &item = open->items[index];
        const int textLeft = static_cast<int>(box.left) + kPadding;
        const int top = static_cast<int>(box.top) + kPadding + static_cast<int>(index) * kRowPitch;
        appendText(labels, item.label, textLeft + kCheckColumns * kAdvance, top, columns);
        appendText(shortcuts, item.shortcut,
                   textLeft + (columns - static_cast<int>(item.shortcut.size())) * kAdvance, top, columns);
      }
      drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale, labels, 1.0f, 1.0f, 1.0f);
      drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale, shortcuts, 0.55f, 0.6f, 0.65f);
    }
  }

  ToolPanel buildPlayerParamsPanel(float scale, float left, float top, const PlayerParamsView &view)
  {
    ToolPanel panel("PLAYER PARAMS", kParamColumns, scale, left, top);
    if (!view.available)
    {
      panel.text(0, "NO LEAD IN THIS SCENE", ToolPanel::Tone::Dim);
      panel.nextRow();
      return panel;
    }
    for (const auto &row : kParamRows)
    {
      panel.text(0, row.label);
      panel.text(kValueColumn, rightAligned(paramValue(view, row.param), 3));
      for (const auto &button : kButtonColumns)
      {
        panel.button(button.column, button.text, paramButtonId(row.param, button.step));
      }
      panel.nextRow();
    }
    // +0x128 follows +0x12A on every edit, so it is shown rather than edited.
    panel.text(0, "MAX HP " + std::to_string(view.maxHitPoints) + "  (+128)", ToolPanel::Tone::Dim);
    panel.nextRow(static_cast<float>(kRowPitch));
    return panel;
  }

  namespace
  {
    std::string upper(std::string text)
    {
      std::transform(text.begin(), text.end(), text.begin(),
                     [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
      return text;
    }

    // One tab per character, wrapping onto a second row when the names run
    // past the panel. The shown one is bracketed text rather than a button;
    // the lead carries a star.
    void characterTabs(ToolPanel &panel, const InventoryView &view)
    {
      int column = 0;
      for (const auto &tab : view.characters)
      {
        const std::string name = upper(tab.name) + (tab.lead ? "*" : "");
        const int width = static_cast<int>(name.size()) + 3;
        if (column > 0 && column + width > kInventoryColumns)
        {
          panel.nextRow();
          column = 0;
        }
        if (tab.loadoutRow == view.loadoutRow)
        {
          panel.text(column, "[" + name + "]", ToolPanel::Tone::Heading);
        }
        else
        {
          panel.button(column + 1, name, kCharacterButtonBase + tab.loadoutRow);
        }
        column += width;
      }
      if (column > 0)
      {
        panel.nextRow();
      }
    }
  } // namespace

  ToolPanel buildInventoryPanel(float scale, float left, float top, const InventoryView &view)
  {
    ToolPanel panel("SPELLS", kInventoryColumns, scale, left, top);
    characterTabs(panel, view);
    if (!view.available)
    {
      panel.text(0, "NO LEAD WITH A LOADOUT HERE", ToolPanel::Tone::Dim);
      panel.nextRow();
      return panel;
    }

    panel.heading("EQUIPPED  (" + upper(view.characterName) + ", ROW " +
                  std::to_string(view.loadoutRow) + ")");
    for (std::size_t slot = 0; slot < view.loadout.size(); ++slot)
    {
      const int id = kLoadoutButtonBase + static_cast<int>(slot) * 2;
      panel.text(0, kSlotNames[slot]);
      panel.button(kLoadoutPrevColumn, "<", id, view.canSwap[slot]);
      panel.text(kLoadoutNameColumn,
                 view.loadout[slot] == 0 ? std::string("(empty)") : view.loadoutNames[slot]);
      panel.button(kLoadoutNextColumn, ">", id + 1, view.canSwap[slot]);
      panel.nextRow();
    }

    panel.heading("SPELL                              HELD");
    for (const auto &item : view.items)
    {
      // Held or equipped is "learned"; neither is dim.
      const bool learned = item.count > 0 || item.equippedSlot >= 0;
      const auto tone = learned ? ToolPanel::Tone::Body : ToolPanel::Tone::Dim;
      panel.text(0, hexByte(item.item), ToolPanel::Tone::Dim);
      panel.text(kItemNameColumn, item.name.substr(0, kItemNameWidth), tone);
      if (item.equippedSlot >= 0 && item.equippedSlot < static_cast<int>(kSlotShortNames.size()))
      {
        panel.text(kItemSlotColumn, kSlotShortNames[static_cast<std::size_t>(item.equippedSlot)],
                   ToolPanel::Tone::Heading);
      }
      panel.button(kItemLessColumn, "-", item.item * 2, item.count > 0);
      panel.text(kItemCountColumn, rightAligned(item.count, 2), tone);
      panel.button(kItemMoreColumn, "+", item.item * 2 + 1, item.count < 99);
      panel.nextRow();
    }
    return panel;
  }

  ToolPanel buildItemsPanel(float scale, float left, float top, const InventoryView &view)
  {
    ToolPanel panel("ITEMS", kInventoryColumns, scale, left, top);
    if (!view.available)
    {
      panel.text(0, "NO LEAD WITH A LOADOUT HERE", ToolPanel::Tone::Dim);
      panel.nextRow();
      return panel;
    }

    // The counts are one table for everybody; only the filter is the
    // character's, and it follows the Spells panel's tab.
    panel.text(0, "USABLE BY " + upper(view.characterName), ToolPanel::Tone::Dim);
    panel.nextRow();
    panel.heading("ITEM                               HELD");
    for (const auto &item : view.fieldItems)
    {
      const auto tone = item.count > 0 ? ToolPanel::Tone::Body : ToolPanel::Tone::Dim;
      panel.text(0, hexByte(item.item), ToolPanel::Tone::Dim);
      panel.text(kItemNameColumn, item.name.substr(0, kItemNameWidth), tone);
      panel.button(kItemLessColumn, "-", item.item * 2, item.count > 0);
      panel.text(kItemCountColumn, rightAligned(item.count, 2), tone);
      panel.button(kItemMoreColumn, "+", item.item * 2 + 1, item.count < 99);
      panel.nextRow();
    }
    return panel;
  }

  ToolPanel buildSettingsPanel(float scale, float left, float top, const SettingsView &view)
  {
    ToolPanel panel("SETTINGS", kSettingsColumns, scale, left, top);
    panel.text(0, "VOLUME");
    panel.text(kVolumeValueColumn, rightAligned(view.volumePercent, 3) + "%");
    for (std::size_t index = 0; index < kVolumeButtons.size(); ++index)
    {
      const auto &button = kVolumeButtons[index];
      const bool enabled = button.delta < 0 ? view.volumePercent > 0 : view.volumePercent < 100;
      panel.button(button.column, button.text, static_cast<int>(index), enabled);
    }
    panel.nextRow();
    return panel;
  }

  ToolPanel buildVoiceCheckPanel(float scale, float left, float top, const VoiceCheckView &view,
                                 const std::optional<std::string> &typed)
  {
    ToolPanel panel("VOICE CHECK", kVoiceCheckColumns, scale, left, top);
    if (!view.available)
    {
      panel.text(0, "NO VOICE TABLE LOADED", ToolPanel::Tone::Dim);
      panel.nextRow();
      return panel;
    }

    panel.text(0, "VOICE NO");
    const std::string range = "1.." + std::to_string(view.entryCount);
    panel.text(kVoiceCheckColumns - static_cast<int>(range.size()), range, ToolPanel::Tone::Dim);
    panel.nextRow();
    for (std::size_t index = 0; index < kVoiceStepButtons.size(); ++index)
    {
      const auto &button = kVoiceStepButtons[index];
      panel.button(button.column, button.text, static_cast<int>(index));
    }
    std::string field = typed.has_value() ? *typed + "_" : std::to_string(view.voiceId) + " ";
    if (static_cast<int>(field.size()) < kVoiceFieldWidth)
    {
      field.insert(0, static_cast<std::size_t>(kVoiceFieldWidth) - field.size(), ' ');
    }
    panel.field(kVoiceFieldColumn, field, kVoiceCheckFieldButton, typed.has_value());
    panel.nextRow();

    // FUN_002696a0's status line, less " # LOADING #": the port reads a clip
    // straight off the disc image, so a load is never in flight.
    panel.text(0, "STATUS");
    if (view.playing)
    {
      panel.text(7, view.pack ? "--PACK PLAY--" : " * PLAYING *", ToolPanel::Tone::Heading);
    }
    else
    {
      panel.text(7, "    STOP", ToolPanel::Tone::Dim);
    }
    panel.button(kVoiceRightColumn, "STOP", kVoiceCheckStopButton, view.playing);
    panel.nextRow();

    // The original's SUB NO row, as a list: a pack's clips each get a PLAY.
    if (view.clips.empty())
    {
      panel.heading("NO CLIP");
    }
    else
    {
      panel.heading(view.pack ? "PACK OF " + std::to_string(view.clips.size()) + " CLIPS" : "ONE CLIP");
    }
    for (const auto &clip : view.clips)
    {
      const auto tone = clip.clip == view.playingClip ? ToolPanel::Tone::Heading : ToolPanel::Tone::Body;
      char length[16];
      std::snprintf(length, sizeof(length), "%6.2f S", static_cast<double>(clip.seconds));
      panel.text(0, "SUB " + rightAligned(clip.clip, 2), tone);
      panel.text(8, length, tone);
      panel.button(kVoiceRightColumn, "PLAY", kVoiceCheckPlayButtonBase + clip.clip, view.canPlay);
      panel.nextRow();
    }
    if (!view.canPlay)
    {
      panel.text(0, view.reason, ToolPanel::Tone::Dim);
      panel.nextRow();
    }
    return panel;
  }

  ToolPanel buildMapSelectPanel(float scale, float left, float top, const MapSelectView &view,
                                std::optional<int> hoveredPosition)
  {
    ToolPanel panel("MAP SELECT", kMapSelectColumns, scale, left, top);
    if (!view.available)
    {
      panel.text(0, "NO SCENE TABLE LOADED", ToolPanel::Tone::Dim);
      panel.nextRow();
      return panel;
    }

    // FUN_00268E20's title line, "MP%02d", stepped by left and right.
    char title[8];
    std::snprintf(title, sizeof(title), "MP%02d", view.section);
    panel.button(0, "<", kMapSelectPreviousButton);
    panel.text(3, title, ToolPanel::Tone::Heading);
    panel.button(8, ">", kMapSelectNextButton);
    const std::string now = "NOW " + view.currentScene;
    panel.text(kMapSelectColumns - static_cast<int>(now.size()), now, ToolPanel::Tone::Dim);
    panel.nextRow();
    // Always a row, hovered or not, so the grid under it never moves.
    for (const auto &entry : view.entries)
    {
      if (hoveredPosition == entry.position)
      {
        panel.text(0, entry.label + " LOADS " + entry.scene +
                          (entry.selectable ? std::string() : std::string("  (") + entry.why + ")"),
                   ToolPanel::Tone::Dim);
      }
    }
    panel.nextRow(static_cast<float>(panel::kRowPitch));

    if (view.entries.empty())
    {
      panel.text(0, "NO SCENES IN THIS SECTION", ToolPanel::Tone::Dim);
      panel.nextRow();
    }
    for (std::size_t index = 0; index < view.entries.size(); ++index)
    {
      const auto &entry = view.entries[index];
      const int column = static_cast<int>(index % kMapSelectEntriesPerRow) * kMapSelectEntryWidth;
      // The scene on screen is outlined, and still a button: the original
      // reloads it like any other.
      panel.button(column, entry.label, kMapSelectEntryButtonBase + entry.position, entry.selectable);
      panel.outlineLastButton(entry.current);
      if (index % kMapSelectEntriesPerRow == kMapSelectEntriesPerRow - 1 || index + 1 == view.entries.size())
      {
        panel.nextRow();
      }
    }

    if (view.pendingRequest != 0)
    {
      char pending[40];
      std::snprintf(pending, sizeof(pending), "REQUEST 0x%X WAITING", view.pendingRequest);
      panel.text(0, pending, ToolPanel::Tone::Dim);
      panel.nextRow(static_cast<float>(panel::kRowPitch));
    }
    return panel;
  }


  namespace
  {
    constexpr int kGalleryColumns = 36;
    // Shelf rows listed at once; the window follows the selection.
    constexpr int kGalleryListRows = 14;

    std::string galleryHex(std::int32_t value)
    {
      char text[8];
      std::snprintf(text, sizeof(text), "%04X", static_cast<unsigned>(value) & 0xFFFFu);
      return text;
    }

    std::string galleryUpper(std::string text)
    {
      for (char &c : text)
      {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      }
      return text;
    }

    std::string galleryFit(std::string text, std::size_t width)
    {
      if (text.size() > width)
      {
        text.resize(width);
      }
      return text;
    }
  } // namespace

  ToolPanel buildGalleryPanel(float scale, float left, float top, const GalleryView &view, bool showingAll)
  {
    ToolPanel panel("OBJECT GALLERY", kGalleryColumns, scale, left, top);
    const std::string scene = galleryUpper(view.scene);
    panel.text(kGalleryColumns - static_cast<int>(scene.size()), scene, ToolPanel::Tone::Dim);
    panel.nextRow(static_cast<float>(panel::kRowPitch));

    if (view.items.empty())
    {
      panel.text(0, "THIS SCENE HAS SPAWNED NOTHING", ToolPanel::Tone::Dim);
      panel.nextRow(static_cast<float>(panel::kRowPitch));
      panel.text(0, "WITH A MODEL YET", ToolPanel::Tone::Dim);
      panel.nextRow();
    }
    else
    {
      const int count = static_cast<int>(view.items.size());
      const int selected = std::clamp(view.selected, 0, count - 1);
      const auto &item = view.items[static_cast<std::size_t>(selected)];

      char position[24];
      std::snprintf(position, sizeof(position), "%d/%d", selected + 1, count);
      panel.button(0, "<", kGalleryPreviousButton);
      panel.text(3, position, ToolPanel::Tone::Heading);
      panel.button(10, ">", kGalleryNextButton);
      panel.button(14, showingAll ? "BACK TO ONE" : "SHOW ALL", kGalleryShowAllButton);
      panel.outlineLastButton(showingAll);
      panel.nextRow();

      panel.text(0, galleryFit("TYPE " + galleryHex(item.typeId) + "  " + galleryUpper(item.name), kGalleryColumns),
                 ToolPanel::Tone::Heading);
      panel.nextRow(static_cast<float>(panel::kRowPitch));
      char ids[48];
      if (item.textureSlot >= 0)
      {
        std::snprintf(ids, sizeof(ids), "GRP_%s TEX_%s SLOT %d", galleryHex(item.meshId).c_str(),
                      galleryHex(item.textureId).c_str(), item.textureSlot);
      }
      else
      {
        std::snprintf(ids, sizeof(ids), "GRP_%s TEX_%s NO SLOT", galleryHex(item.meshId).c_str(),
                      galleryHex(item.textureId).c_str());
      }
      panel.text(0, ids, ToolPanel::Tone::Dim);
      panel.nextRow(static_cast<float>(panel::kRowPitch));

      char animation[32];
      if (item.animationCount > 0)
      {
        std::snprintf(animation, sizeof(animation), "%d/%d", item.animation, item.animationCount - 1);
      }
      else
      {
        std::snprintf(animation, sizeof(animation), "NONE");
      }
      panel.text(0, "ANIM");
      panel.button(5, "<", kGalleryAnimationPreviousButton, item.animationCount > 1);
      panel.text(8, animation, ToolPanel::Tone::Heading);
      panel.button(15, ">", kGalleryAnimationNextButton, item.animationCount > 1);
      panel.nextRow();
      panel.button(0, item.playing ? "PAUSE" : "PLAY", kGalleryPlayButton, item.animationCount > 0);
      panel.button(7, "STEP", kGalleryStepButton, item.animationCount > 0);
      panel.button(13, "RESTART", kGalleryRestartButton, item.animationCount > 0);
      panel.nextRow();
      if (!item.note.empty())
      {
        panel.text(0, galleryFit(galleryUpper(item.note), kGalleryColumns), ToolPanel::Tone::Dim);
        panel.nextRow(static_cast<float>(panel::kRowPitch));
      }

      panel.heading("SHELF");
      const int first = std::clamp(selected - kGalleryListRows / 2, 0, std::max(0, count - kGalleryListRows));
      const int last = std::min(count, first + kGalleryListRows);
      for (int index = first; index < last; ++index)
      {
        const auto &entry = view.items[static_cast<std::size_t>(index)];
        panel.button(0, galleryFit(galleryHex(entry.typeId) + " " + galleryUpper(entry.name), kGalleryColumns - 2),
                     kGalleryItemButtonBase + index);
        panel.outlineLastButton(index == selected);
        panel.nextRow();
      }
      if (first > 0 || last < count)
      {
        char more[40];
        std::snprintf(more, sizeof(more), "%d ABOVE, %d BELOW", first, count - last);
        panel.text(0, more, ToolPanel::Tone::Dim);
        panel.nextRow(static_cast<float>(panel::kRowPitch));
      }
    }

    if (!view.skipped.empty())
    {
      panel.heading("LEFT OFF");
      for (const auto &line : view.skipped)
      {
        panel.text(0, galleryFit(galleryUpper(line), kGalleryColumns), ToolPanel::Tone::Dim);
        panel.nextRow(static_cast<float>(panel::kRowPitch));
      }
    }

    panel.nextRow(4.0f);
    panel.button(0, "BACK TO SCENE", kGalleryCloseButton);
    panel.nextRow();
    panel.text(0, "A/D OBJECT  W/S ANIM", ToolPanel::Tone::Dim);
    panel.nextRow(static_cast<float>(panel::kRowPitch));
    panel.text(0, "RIGHT DRAG ORBIT  WHEEL ZOOM", ToolPanel::Tone::Dim);
    panel.nextRow(static_cast<float>(panel::kRowPitch));
    return panel;
  }

  int voiceCheckStep(int buttonId)
  {
    if (buttonId < 0 || buttonId >= static_cast<int>(kVoiceStepButtons.size()))
    {
      return 0;
    }
    return kVoiceStepButtons[static_cast<std::size_t>(buttonId)].delta;
  }

  int settingsVolumeDelta(int buttonId)
  {
    if (buttonId < 0 || buttonId >= static_cast<int>(kVolumeButtons.size()))
    {
      return 0;
    }
    return kVolumeButtons[static_cast<std::size_t>(buttonId)].delta;
  }

  std::optional<HarnessRequest> toolPanelRequest(ToolPanelKind kind, int buttonId)
  {
    HarnessRequest request;
    switch (kind)
    {
    case ToolPanelKind::PlayerParams:
      request.kind = HarnessRequest::Kind::StepPlayerParam;
      request.param = static_cast<PlayerParam>(buttonId / 4);
      request.step = static_cast<PlayerParamStep>(buttonId % 4);
      return request;
    case ToolPanelKind::Inventory:
      if (buttonId >= kCharacterButtonBase)
      {
        request.kind = HarnessRequest::Kind::SelectCharacter;
        request.loadoutRow = buttonId - kCharacterButtonBase;
      }
      else if (buttonId >= kLoadoutButtonBase)
      {
        request.kind = HarnessRequest::Kind::CycleLoadout;
        request.slot = (buttonId - kLoadoutButtonBase) / 2;
        request.delta = (buttonId & 1) != 0 ? 1 : -1;
      }
      else
      {
        request.kind = HarnessRequest::Kind::AdjustItemCount;
        request.item = buttonId / 2;
        request.delta = (buttonId & 1) != 0 ? 1 : -1;
      }
      return request;
    case ToolPanelKind::Items:
      request.kind = HarnessRequest::Kind::AdjustItemCount;
      request.item = buttonId / 2;
      request.delta = (buttonId & 1) != 0 ? 1 : -1;
      return request;
    case ToolPanelKind::Gallery:
      if (buttonId >= kGalleryItemButtonBase)
      {
        request.kind = HarnessRequest::Kind::GallerySelect;
        request.slot = buttonId - kGalleryItemButtonBase;
        request.delta = 0;
        return request;
      }
      switch (buttonId)
      {
      case kGalleryPreviousButton:
      case kGalleryNextButton:
        request.kind = HarnessRequest::Kind::GallerySelect;
        request.delta = buttonId == kGalleryNextButton ? 1 : -1;
        return request;
      case kGalleryAnimationPreviousButton:
      case kGalleryAnimationNextButton:
        request.kind = HarnessRequest::Kind::GalleryAnimation;
        request.delta = buttonId == kGalleryAnimationNextButton ? 1 : -1;
        return request;
      case kGalleryPlayButton:
        request.kind = HarnessRequest::Kind::GalleryPlay;
        return request;
      case kGalleryStepButton:
        request.kind = HarnessRequest::Kind::GalleryStep;
        return request;
      case kGalleryRestartButton:
        request.kind = HarnessRequest::Kind::GalleryRestart;
        return request;
      case kGalleryCloseButton:
        request.kind = HarnessRequest::Kind::ToggleGallery;
        return request;
      default:
        break;
      }
      break;
    case ToolPanelKind::Settings:
    case ToolPanelKind::VoiceCheck:
    case ToolPanelKind::MapSelect:
      break;
    }
    return std::nullopt;
  }

} // namespace orphen::harness
