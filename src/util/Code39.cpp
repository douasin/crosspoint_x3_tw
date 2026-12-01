#include "Code39.h"

#include <GfxRenderer.h>

#include <cstring>

namespace {

// One character: nine elements, bar and gap in turn starting with a bar; n = narrow, w = wide.
struct Pattern {
  char character;
  const char* elements;
};

constexpr Pattern PATTERNS[] = {
    {'0', "nnnwwnwnn"}, {'1', "wnnwnnnnw"}, {'2', "nnwwnnnnw"}, {'3', "wnwwnnnnn"}, {'4', "nnnwwnnnw"},
    {'5', "wnnwwnnnn"}, {'6', "nnwwwnnnn"}, {'7', "nnnwnnwnw"}, {'8', "wnnwnnwnn"}, {'9', "nnwwnnwnn"},
    {'A', "wnnnnwnnw"}, {'B', "nnwnnwnnw"}, {'C', "wnwnnwnnn"}, {'D', "nnnnwwnnw"}, {'E', "wnnnwwnnn"},
    {'F', "nnwnwwnnn"}, {'G', "nnnnnwwnw"}, {'H', "wnnnnwwnn"}, {'I', "nnwnnwwnn"}, {'J', "nnnnwwwnn"},
    {'K', "wnnnnnnww"}, {'L', "nnwnnnnww"}, {'M', "wnwnnnnwn"}, {'N', "nnnnwnnww"}, {'O', "wnnnwnnwn"},
    {'P', "nnwnwnnwn"}, {'Q', "nnnnnnwww"}, {'R', "wnnnnnwwn"}, {'S', "nnwnnnwwn"}, {'T', "nnnnwnwwn"},
    {'U', "wwnnnnnnw"}, {'V', "nwwnnnnnw"}, {'W', "wwwnnnnnn"}, {'X', "nwnnwnnnw"}, {'Y', "wwnnwnnnn"},
    {'Z', "nwwnwnnnn"}, {'-', "nwnnnnwnw"}, {'.', "wwnnnnwnn"}, {' ', "nwwnnnwnn"}, {'$', "nwnwnwnnn"},
    {'/', "nwnwnnnwn"}, {'+', "nwnnnwnwn"}, {'%', "nnnwnwnwn"},
};
constexpr const char* START_STOP = "nwnnwnwnn";
constexpr int ELEMENTS = 9;
constexpr int WIDE_ELEMENTS = 3;

const char* elementsOf(const char character) {
  for (const auto& pattern : PATTERNS) {
    if (pattern.character == character) return pattern.elements;
  }
  return nullptr;
}

int characterWidth(const int narrow, const int wide) { return (ELEMENTS - WIDE_ELEMENTS) * narrow + WIDE_ELEMENTS * wide; }

// Draws one character and returns the x just past it.
int drawElements(const GfxRenderer& renderer, int x, const int y, const int height, const char* elements, const int narrow,
                 const int wide) {
  for (int i = 0; i < ELEMENTS; ++i) {
    const int width = elements[i] == 'w' ? wide : narrow;
    if (i % 2 == 0) renderer.fillRect(x, y, width, height, true);
    x += width;
  }
  return x;
}

}  // namespace

namespace code39 {

bool canEncode(const std::string_view text) {
  for (const char character : text) {
    if (!elementsOf(character)) return false;
  }
  return true;
}

int widthOf(const std::string_view text, const int narrow, const int wide) {
  // Every character, the two marks included, is followed by a narrow gap except the last.
  const int characters = static_cast<int>(text.size()) + 2;
  return characters * characterWidth(narrow, wide) + (characters - 1) * narrow;
}

void draw(const GfxRenderer& renderer, int x, const int y, const int height, const std::string_view text, const int narrow,
          const int wide) {
  x = drawElements(renderer, x, y, height, START_STOP, narrow, wide) + narrow;
  for (const char character : text) {
    x = drawElements(renderer, x, y, height, elementsOf(character), narrow, wide) + narrow;
  }
  drawElements(renderer, x, y, height, START_STOP, narrow, wide);
}

}  // namespace code39
