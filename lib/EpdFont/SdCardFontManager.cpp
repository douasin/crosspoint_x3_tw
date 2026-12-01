#include "SdCardFontManager.h"

#include <EpdFontFamily.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SdCardFont.h>
#include <SdCardFontRegistry.h>

SdCardFontManager::~SdCardFontManager() {
  for (auto& lf : loaded_) {
    delete lf.font;
  }
}

// FNV-1a continuation: seeds with contentHash, then hashes family name + point size.
// Produces a deterministic ID that is stable across load/unload cycles and reboots,
// and changes when font content changes (different header/TOC = different contentHash).
int SdCardFontManager::computeFontId(uint32_t contentHash, const char* familyName, uint8_t pointSize) {
  static constexpr uint32_t FNV_PRIME = 16777619u;
  uint32_t hash = contentHash;
  while (*familyName) {
    hash ^= static_cast<uint8_t>(*familyName++);
    hash *= FNV_PRIME;
  }
  hash ^= pointSize;
  hash *= FNV_PRIME;
  int id = static_cast<int>(hash);
  return id != 0 ? id : 1;  // 0 is reserved as "not found" sentinel
}

int SdCardFontManager::loadSupplementOf(const char* path, const char* familyName, const uint8_t pointSize,
                                        GfxRenderer& renderer) {
  static constexpr char FONT_SUFFIX[] = ".cpfont";
  static constexpr char SUPPLEMENT_SUFFIX[] = "-sup.cpfont";
  std::string supplementPath(path);
  const size_t suffixLength = sizeof(FONT_SUFFIX) - 1;
  if (supplementPath.size() <= suffixLength) return 0;
  supplementPath.replace(supplementPath.size() - suffixLength, suffixLength, SUPPLEMENT_SUFFIX);
  if (!Storage.exists(supplementPath.c_str())) return 0;

  auto* supplement = new (std::nothrow) SdCardFont();
  if (!supplement) {
    LOG_ERR("SDMGR", "Failed to allocate SdCardFont for %s", supplementPath.c_str());
    return 0;
  }
  if (!supplement->load(supplementPath.c_str())) {
    LOG_ERR("SDMGR", "Failed to load %s", supplementPath.c_str());
    delete supplement;
    return 0;
  }
  const std::string supplementName = std::string(familyName) + SUPPLEMENT_SUFFIX;
  const int fontId =
      computeFontId(supplement->contentHash() ^ supplement->coverageHash(), supplementName.c_str(), pointSize);
  if (renderer.getFontMap().count(fontId) != 0) {
    LOG_ERR("SDMGR", "Font ID %d collides with existing font, skipping %s", fontId, supplementPath.c_str());
    delete supplement;
    return 0;
  }
  renderer.registerSdCardFont(fontId, supplement);
  loaded_.push_back({supplement, fontId, 0});
  renderer.insertFont(fontId, EpdFontFamily(pointSize, supplement->getEpdFont(0), supplement->getEpdFont(1),
                                            supplement->getEpdFont(2), supplement->getEpdFont(3)));
  LOG_INF("SDMGR", "Loaded supplement %s id=%d styles=%u", supplementPath.c_str(), fontId, supplement->styleCount());
  return fontId;
}

int SdCardFontManager::loadFile(const SdCardFontFamilyInfo& family, const SdCardFontFileInfo& file,
                                GfxRenderer& renderer, const int fontIdOverride, const EpdFontFamily* glyphFallback,
                                const bool withSupplement) {
  char path[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  if (!family.filePath(file, path, sizeof(path))) {
    LOG_ERR("SDMGR", "Font path too long in family %s", family.name.c_str());
    return 0;
  }

  auto* font = new (std::nothrow) SdCardFont();
  if (!font) {
    LOG_ERR("SDMGR", "Failed to allocate SdCardFont for %s", path);
    return 0;
  }

  if (!font->load(path)) {
    LOG_ERR("SDMGR", "Failed to load %s", path);
    delete font;
    return 0;
  }

  const char* familyName = family.name.c_str();
  // The supplement comes first: what it holds is part of this font's id, so that pages laid out
  // with one supplement are not taken for pages laid out with another, or with none.
  const int supplementFontId = withSupplement ? loadSupplementOf(path, familyName, file.pointSize, renderer) : 0;
  SdCardFont* supplement = supplementFontId != 0 ? loaded_.back().font : nullptr;
  uint32_t idSeed = font->contentHash();
  if (supplement) idSeed ^= (supplement->contentHash() ^ supplement->coverageHash()) * 0x9E3779B1u;
  int fontId = fontIdOverride != 0 ? fontIdOverride : computeFontId(idSeed, familyName, file.pointSize);
  // Guard against collision with built-in font IDs (astronomically unlikely
  // with FNV-1a hashes, but provides a safety net)
  if (renderer.getFontMap().count(fontId) != 0) {
    LOG_ERR("SDMGR", "Font ID %d collides with existing font, skipping %s", fontId, path);
    delete font;
    if (supplementFontId != 0) unloadFont(renderer, supplementFontId);
    return 0;
  }
  renderer.registerSdCardFont(fontId, font);
  // The font goes in before its supplement: the first entry is the font a search without a size finds.
  loaded_.insert(loaded_.end() - (supplement ? 1 : 0), {font, fontId, file.pointSize, supplementFontId});

  LOG_DBG("SDMGR", "Loaded %s size=%u id=%d styles=%u", path, file.pointSize, fontId, font->styleCount());

  EpdFontFamily fontFamily(file.pointSize, font->getEpdFont(0), font->getEpdFont(1), font->getEpdFont(2),
                           font->getEpdFont(3));
  if (supplement) {
    // The family in the renderer's map stays where it is for as long as it is registered.
    fontFamily.setGlyphSupplement(&renderer.getFontMap().at(supplementFontId));
    font->setSupplement(supplement);
  } else {
    fontFamily.setGlyphFallback(glyphFallback);
  }
  renderer.insertFont(fontId, fontFamily);
  return fontId;
}

bool SdCardFontManager::loadFamily(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize) {
  // Unload any previously loaded family first
  if (!loadedFamilyName_.empty()) {
    unloadAll(renderer);
  }

  const SdCardFontFileInfo* selected = family.findNearestSize(pointSize);
  if (!selected) {
    LOG_ERR("SDMGR", "Family %s has no files to load", family.name.c_str());
    return false;
  }

  // The size the book's text is set in is the one that gets its supplement.
  if (loadFile(family, *selected, renderer, 0, nullptr, true) == 0) {
    return false;
  }

  loadedFamilyName_ = family.name;
  loadedPointSize_ = selected->pointSize;
  return true;
}

int SdCardFontManager::loadFamilyExtraSize(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize,
                                           const int fontId) {
  const SdCardFontFileInfo* file = family.findFile(pointSize);
  if (!file) return 0;  // family has no .cpfont at this exact size

  // Reuse an already-loaded font of the same size (e.g. when a reader size
  // happens to match a UI size) instead of double-loading the file.
  if (const int loadedId = getFontId(family.name, pointSize); loadedId != 0) return loadedId;

  return loadFile(family, *file, renderer, fontId);
}

bool SdCardFontManager::loadFamilyVariant(const SdCardFontFamilyInfo& family, GfxRenderer& renderer,
                                          const uint8_t pointSize, const int fontId,
                                          const EpdFontFamily* glyphFallback) {
  const SdCardFontFileInfo* file = family.findFile(pointSize);
  // A variant that has no fallback of its own is another size of the book's text (headings and
  // the like), and gets its supplement as the text's own size does.
  return file && loadFile(family, *file, renderer, fontId, glyphFallback, glyphFallback == nullptr) != 0;
}

void SdCardFontManager::unloadFont(GfxRenderer& renderer, const int fontId) {
  for (auto it = loaded_.begin(); it != loaded_.end(); ++it) {
    if (it->fontId != fontId) continue;
    const int supplementFontId = it->supplementFontId;
    renderer.removeFont(fontId);
    delete it->font;
    loaded_.erase(it);
    if (supplementFontId != 0) unloadFont(renderer, supplementFontId);
    return;
  }
}

void SdCardFontManager::unloadSupplements(GfxRenderer& renderer) {
  // A supplement's entry comes right after its font's, so removing it leaves the entries before it in place.
  for (size_t i = 0; i < loaded_.size(); ++i) {
    const int supplementFontId = loaded_[i].supplementFontId;
    if (supplementFontId == 0) continue;
    loaded_[i].font->setSupplement(nullptr);
    loaded_[i].supplementFontId = 0;
    renderer.clearGlyphSupplementOf(loaded_[i].fontId);
    unloadFont(renderer, supplementFontId);
  }
}

void SdCardFontManager::unloadAll(GfxRenderer& renderer) {
  for (auto& lf : loaded_) {
    renderer.removeFont(lf.fontId);
    delete lf.font;
  }
  loaded_.clear();
  loadedFamilyName_.clear();
  loadedPointSize_ = 0;
}

int SdCardFontManager::getFontId(const std::string& familyName, const uint8_t pointSize) const {
  if (familyName != loadedFamilyName_ || loaded_.empty()) return 0;
  if (pointSize == 0) return loaded_.front().fontId;
  for (const auto& lf : loaded_) {
    if (lf.size == pointSize) return lf.fontId;
  }
  return 0;
}
