#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ft2build.h"
#include FT_FREETYPE_H

#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define MAX(a, b) (((a) > (b)) ? (a) : (b))

#define FONT_PATH "/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf"

static char g_value_to_char[256] = {};

static int make_char_value_map() {

  FT_Library library;
  FT_Face face;

  FT_Error error = FT_Init_FreeType(&library);
  if (error) {
    fprintf(stderr, "ERROR: FT_Init_FreeType\n");
    return 0;
  }

  error = FT_New_Face(library, FONT_PATH, 0, &face);
  if (error) {
    fprintf(stderr, "ERROR: FT_NewFace\n");
    return 0;
  }

  error = FT_Set_Char_Size(face, 0, 16 * 64, 300, 300);
  if (error) {
    fprintf(stderr, "ERROR: FT_Set_Char_Size\n");
    return 0;
  }

  float max_value = 0;
  float values[128] = {};
  for (uint8_t ch = 32; ch < 127; ++ch) {

    error = FT_Load_Char(face, ch, FT_LOAD_RENDER);
    if (error)
      continue;

    FT_GlyphSlot slot = face->glyph;
    assert(slot->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY);
    assert(slot->bitmap.num_grays == 256);

    float total_value = 0;
    uint8_t *pix_row = slot->bitmap.buffer;
    for (int j = 0; j < slot->bitmap.rows; ++j) {
      for (int i = 0; i < slot->bitmap.width; ++i) {
        total_value += (float)pix_row[i];
      }
      pix_row += slot->bitmap.pitch;
    }

    uint32_t num_pixels =
        face->size->metrics.x_ppem * face->size->metrics.y_ppem;
    float avg_value = total_value / num_pixels;
    max_value = MAX(max_value, avg_value);
    values[ch] = avg_value;
  }

  for (uint8_t ch = 32; ch < 127; ++ch) {
    uint8_t mapped_value = (uint8_t)(255.0f * values[ch] / max_value);
    g_value_to_char[mapped_value] = ch;
  }

  char current_ch = ' ';
  for (int i = 0; i < 256; ++i) {
    if (g_value_to_char[i] != current_ch && g_value_to_char[i] != '\0')
      current_ch = g_value_to_char[i];
    g_value_to_char[i] = current_ch;
  }

  return 1;
}

int main(int argc, char **argv) {

  if (argc != 2) {
    fprintf(stderr, "Expected 1 argument\n");
    return 1;
  }

  char *file_path = argv[1];
  FILE *file = fopen(file_path, "w");
  if (!file) {
    fprintf(stderr, "Failed to open %s: %s\n", file_path, strerror(errno));
    return 1;
  }

  if (!make_char_value_map())
    return 1;

  fprintf(file, "static char g_value_to_char[256] = {\n");
  for (int i = 0; i < 256; ++i) {
    char ch = g_value_to_char[i];
    fprintf(file, "    \'");
    if (ch == '\\' || ch == '\'')
      fprintf(file, "\\");
    fprintf(file, "%c\',\n", ch);
  }
  fprintf(file, "};\n");

  fclose(file);
  return 0;
}
