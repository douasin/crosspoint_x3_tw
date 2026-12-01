#pragma once

#include <string_view>

class GfxRenderer;

// Code 39 barcodes: digits, capital letters, space and - . $ / + %, wrapped in the start and stop mark.
namespace code39 {

// True when every character of the text has a Code 39 pattern.
bool canEncode(std::string_view text);

// Width in pixels of the whole barcode for the text, start and stop mark included.
int widthOf(std::string_view text, int narrow, int wide);

// Draws the barcode with its left edge at x and its bars reaching from y down by height.
// narrow and wide are the pixel widths of the two kinds of bar and gap.
void draw(const GfxRenderer& renderer, int x, int y, int height, std::string_view text, int narrow, int wide);

}  // namespace code39
