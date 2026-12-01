#pragma once

#include <cstdint>
#include <string>
#include <vector>

class EpdFontFamily;
class GfxRenderer;
class SdCardFont;
struct SdCardFontFamilyInfo;
struct SdCardFontFileInfo;

class SdCardFontManager {
 public:
  SdCardFontManager() = default;
  ~SdCardFontManager();
  SdCardFontManager(const SdCardFontManager&) = delete;
  SdCardFontManager& operator=(const SdCardFontManager&) = delete;

  // Load the family's .cpfont at `pointSize`, or the nearest size it ships if
  // that exact size is not installed. Only one .cpfont file is loaded; other
  // sizes remain on disk. This keeps resident interval + kern/ligature tables to
  // one size's worth of memory. Returns true on success.
  bool loadFamily(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize);

  // Unloads the supplement of every loaded font and frees its memory; the fonts themselves stay
  // loaded, under the ids they have, and from then on lack the characters their supplements held.
  // For screens that need the memory more than those characters; a reload brings them back.
  void unloadSupplements(GfxRenderer& renderer);

  // Additively load the .cpfont of `family` at the exact physical `pointSize`
  // (used for size-matched CJK UI fallback alongside the reader-size font).
  // Does not unload anything. If a font of that size is already loaded its id
  // is reused; otherwise register it under fontId. Returns the font id, or 0
  // if the family has no file at that size or loading failed.
  int loadFamilyExtraSize(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize, int fontId);

  // Additively load the family's .cpfont at exactly `pointSize`, registered under `fontId`
  // (a sized variant of the reader font). Returns false when the size is not installed or
  // loading failed.
  bool loadFamilyVariant(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize, int fontId,
                         const EpdFontFamily* glyphFallback = nullptr);

  // Unload and unregister one font loaded by loadFamilyVariant.
  void unloadFont(GfxRenderer& renderer, int fontId);

  // Unload everything, unregister from renderer.
  void unloadAll(GfxRenderer& renderer);

  // Look up the loaded font at pointSize (0 selects the reader size).
  // Returns 0 if the family or size is not loaded.
  int getFontId(const std::string& familyName, uint8_t pointSize = 0) const;

  // Get name of currently loaded family (empty if none).
  const std::string& currentFamilyName() const { return loadedFamilyName_; };

  // Point size that was actually loaded.
  // 0 if nothing loaded.
  uint8_t currentPointSize() const { return loadedPointSize_; };

 private:
  struct LoadedFont {
    SdCardFont* font;  // heap-allocated, owned
    int fontId;
    // 0 for a supplement, so that a search by size finds only the font it belongs to.
    uint8_t size;
    // The id of this font's supplement (its own entry in loaded_), or 0.
    int supplementFontId = 0;
  };
  // Loads the supplement of the font at `path` (<name>-sup.cpfont beside it), registers it and
  // appends it to loaded_. Returns its id, or 0 when there is none or it could not be loaded.
  int loadSupplementOf(const char* path, const char* familyName, uint8_t pointSize, GfxRenderer& renderer);
  static int computeFontId(uint32_t contentHash, const char* familyName, uint8_t pointSize);

  // Load+register one .cpfont of `family` and append it to loaded_.
  // Returns the font id, or 0 on failure (allocation, read, or id collision).
  // With `withSupplement`, the font's supplement file is loaded too when there is one, the font
  // looks in it for the code points it lacks, and the supplement's content is part of the font id.
  int loadFile(const SdCardFontFamilyInfo& family, const SdCardFontFileInfo& file, GfxRenderer& renderer,
               int fontIdOverride = 0, const EpdFontFamily* glyphFallback = nullptr, bool withSupplement = false);

  std::string loadedFamilyName_;
  uint8_t loadedPointSize_ = 0;
  std::vector<LoadedFont> loaded_;
};
