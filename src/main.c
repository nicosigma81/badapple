#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>

#include <alsa/asoundlib.h>

#include "ft2build.h"
#include FT_FREETYPE_H

#include "ncurses.h"

#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define MAX(a, b) (((a) > (b)) ? (a) : (b))

#define VIDEO_FRAME_WIDTH 640
#define VIDEO_FRAME_HEIGHT 480

#define SCREEN_PAD 1
#define BYTES_PER_PIXEL 1

#define SOUND_CMD_FMT                                                          \
  "ffmpeg -loglevel quiet -re -i data/badapple.mp4 -ac 2 -ar %u -c:a "         \
  "pcm_s16le -vn -f s16le -blocksize %lu pipe:1"
#define SOUND_CMD_MAX (sizeof(SOUND_CMD_FMT) + 32)

#define VIDEO_CMD_FMT                                                          \
  "ffmpeg -loglevel quiet -re -i data/badapple.mp4 -c:v rawvideo -s %ux%u "    \
  "-an -pix_fmt gray -f rawvideo pipe:1"
#define VIDEO_CMD_MAX (sizeof(VIDEO_CMD_FMT) + 64)

struct alsa {
  snd_pcm_t *handle;
  snd_pcm_hw_params_t *params;

  uint32_t rate;
  snd_pcm_uframes_t frames;
};

struct sound {

  struct alsa alsa;

  FILE *source;
  size_t bufsz;
  char *buffer;
  uint8_t is_playing;
};

struct thread_context {
  pthread_t id;
  struct sound sound;
};

struct bitmap {

  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint8_t *buffer;
};

static char g_value_to_char[256] = {};

static int make_char_value_map() {

  FT_Library library;
  FT_Face face;

  FT_Error error = FT_Init_FreeType(&library);
  if (error) {
    fprintf(stderr, "ERROR: FT_Init_FreeType\n");
    return 0;
  }

  error = FT_New_Face(library, "/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf",
                      0, &face);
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

static int alsa_init(struct alsa *alsa, uint32_t rate, uint32_t period_size) {

  alsa->handle = NULL;
  int rc = snd_pcm_open(&alsa->handle, "default", SND_PCM_STREAM_PLAYBACK, 0);
  if (rc < 0) {
    fprintf(stderr, "ERROR: snd_pcm_open: %s\n", snd_strerror(rc));
    return 0;
  }

  snd_pcm_hw_params_alloca(&alsa->params);
  snd_pcm_hw_params_any(alsa->handle, alsa->params);

  snd_pcm_hw_params_set_access(alsa->handle, alsa->params,
                               SND_PCM_ACCESS_RW_INTERLEAVED);
  snd_pcm_hw_params_set_format(alsa->handle, alsa->params,
                               SND_PCM_FORMAT_S16_LE);
  snd_pcm_hw_params_set_channels(alsa->handle, alsa->params, 2);

  int dir = 0;
  alsa->rate = rate;
  snd_pcm_hw_params_set_rate_near(alsa->handle, alsa->params, &alsa->rate,
                                  &dir);

  alsa->frames = period_size;
  snd_pcm_hw_params_set_period_size(alsa->handle, alsa->params, alsa->frames,
                                    dir);

  rc = snd_pcm_hw_params(alsa->handle, alsa->params);
  if (rc < 0) {
    fprintf(stderr, "ERROR: snd_pcm_hw_params: %s\n", snd_strerror(rc));
    return 0;
  }

  snd_pcm_hw_params_get_period_size(alsa->params, &alsa->frames, &dir);
  return 1;
}

static int sound_start_playback(struct sound *ctx) {

  ctx->bufsz = snd_pcm_frames_to_bytes(ctx->alsa.handle, ctx->alsa.frames);
  ctx->buffer = calloc(1, ctx->bufsz);
  if (!ctx->buffer) {
    fprintf(stderr, "ERROR: malloc\n");
    return 1;
  }

  // TODO: Put limits on rate and bufsz before formatting command
  char sound_cmd[SOUND_CMD_MAX] = {};
  int sound_cmd_len = snprintf(sound_cmd, SOUND_CMD_MAX, SOUND_CMD_FMT,
                               ctx->alsa.rate, ctx->bufsz);
  if (sound_cmd_len >= SOUND_CMD_MAX) {
    fprintf(stderr, "ERROR: snprintf failed to format sound command.\n");
    return 0;
  }

  ctx->source = popen(sound_cmd, "r");
  if (!ctx->source) {
    fprintf(stderr, "ERROR: popen: %s\n", strerror(errno));
    return 0;
  }

  // NOTE: Write silence into the buffer to start
  snd_pcm_prepare(ctx->alsa.handle);
  int rc = snd_pcm_writei(ctx->alsa.handle, ctx->buffer, ctx->alsa.frames);
  if (rc < 0)
    snd_pcm_recover(ctx->alsa.handle, rc, 1);

  ctx->is_playing = 1;
  return 1;
}

static int stream_read_block(void *buffer, size_t size, FILE *stream) {

  size_t is_read = fread(buffer, size, 1, stream);
  if (is_read == 0) {
    int err = ferror(stream);
    if (err) {
      fprintf(stderr, "ERROR: fread: %s\n", strerror(err));
      return 0;
    }
    if (feof(stream))
      return 0;
  }
  return 1;
}

static int sound_play_next_period(struct sound *ctx) {

  if (!stream_read_block(ctx->buffer, ctx->bufsz, ctx->source))
    return 0;

  int rc = snd_pcm_writei(ctx->alsa.handle, ctx->buffer, ctx->alsa.frames);
  if (rc < 0)
    snd_pcm_recover(ctx->alsa.handle, rc, 1);
  else if (rc != (int)ctx->alsa.frames)
    fprintf(stderr, "WARNING: short write (%d frames)\n", rc);

  return 1;
}

static void sound_stop_playback(struct sound *ctx) {

  if (!ctx->is_playing)
    return;

  pclose(ctx->source);
  snd_pcm_drain(ctx->alsa.handle);
  snd_pcm_close(ctx->alsa.handle);
  free(ctx->buffer);

  ctx->is_playing = 0;
}

void *sound_thread_proc(void *arg) {

  struct thread_context *ctx = arg;
  sound_start_playback(&ctx->sound);

  int is_running = 1;
  while (is_running) {
    if (!sound_play_next_period(&ctx->sound))
      is_running = 0;
  }

  sound_stop_playback(&ctx->sound);
  return NULL;
}

static void render_next_frame(struct bitmap *screen, uint32_t width,
                              uint32_t height, float dt) {

  box(stdscr, 0, 0);
  for (int j = 0; j < height; ++j) {

    move(j + SCREEN_PAD, SCREEN_PAD);
    for (int i = 0; i < width; ++i) {

      float texel_xf = (float)i / width;
      float texel_yf = (float)j / height;

      uint32_t texel_x = (uint32_t)(texel_xf * screen->width);
      uint32_t texel_y = (uint32_t)(texel_yf * screen->height);
      uint8_t pix = screen->buffer[texel_x + texel_y * screen->stride];

      char ch = g_value_to_char[pix];
      addch(ch);
    }
  }

  move(0, SCREEN_PAD);
  printw(" %dx%d - %2.1f fps %.1f mspf ", width, height, 1.0f / dt, 1e3f * dt);
  refresh();
}

static inline struct timespec get_time() {

  struct timespec now = {};
  int rc = clock_gettime(CLOCK_REALTIME, &now);
  if (rc != 0) {
    fprintf(stderr, "ERROR: clock_gettime: %s\n", strerror(rc));
    exit(EXIT_FAILURE);
  }

  return now;
}

static inline struct timespec timespec_diff(struct timespec a,
                                            struct timespec b) {

  struct timespec diff = {};
  diff.tv_sec = a.tv_sec - b.tv_sec;
  if (a.tv_nsec < b.tv_nsec) {
    diff.tv_nsec = 1e9 - b.tv_nsec + a.tv_nsec;
    diff.tv_sec -= 1;
  } else {
    diff.tv_nsec = a.tv_nsec - b.tv_nsec;
  }
  return diff;
}

static inline float get_secs_since(struct timespec start_time) {
  struct timespec diff = timespec_diff(get_time(), start_time);
  return ((float)diff.tv_sec + (float)diff.tv_nsec * 1e-9f);
}

static FILE *get_video_frame_stream(uint32_t width, uint32_t height) {

  // TODO: Put limits on width, height, elapsed_s, etc
  char video_cmd[VIDEO_CMD_MAX] = {};
  int video_cmd_len =
      snprintf(video_cmd, VIDEO_CMD_MAX, VIDEO_CMD_FMT, width, height);
  if (video_cmd_len >= VIDEO_CMD_MAX) {
    fprintf(stderr, "ERROR: snprintf failed to format video command.\n");
    return 0;
  }

  FILE *frame_stream = popen(video_cmd, "r");
  if (!frame_stream) {
    fprintf(stderr, "ERROR: popen: %s\n", strerror(errno));
    return 0;
  }

  return frame_stream;
}

int main(int argc, char **argv) {

  make_char_value_map();

  initscr();
  cbreak();
  noecho();
  timeout(0);
  curs_set(0);

  struct thread_context sound_thread_ctx = {};
  if (!alsa_init(&sound_thread_ctx.sound.alsa, 44100, 32))
    exit(EXIT_FAILURE);

  int rc = pthread_create(&sound_thread_ctx.id, NULL, sound_thread_proc,
                          &sound_thread_ctx);
  if (rc != 0) {
    fprintf(stderr, "ERROR: pthread_create: %s\n", strerror(rc));
    exit(EXIT_FAILURE);
  }

  rc = pthread_detach(sound_thread_ctx.id);
  if (rc != 0) {
    fprintf(stderr, "ERROR: pthread_join: %s\n", strerror(rc));
    exit(EXIT_FAILURE);
  }

  float dt = 0;
  float prev_frame_time_s = 0;
  struct timespec start_time = get_time();
  struct bitmap screen = {
      .stride = VIDEO_FRAME_WIDTH,
      .width = VIDEO_FRAME_WIDTH,
      .height = VIDEO_FRAME_HEIGHT,
  };

  size_t bufsz = BYTES_PER_PIXEL * VIDEO_FRAME_WIDTH * VIDEO_FRAME_HEIGHT;
  screen.buffer = malloc(bufsz);
  if (!screen.buffer) {
    fprintf(stderr, "ERROR: malloc\n");
    exit(EXIT_FAILURE);
  }

  FILE *frame_stream =
      get_video_frame_stream(VIDEO_FRAME_WIDTH, VIDEO_FRAME_HEIGHT);

  int is_running = 1;
  while (is_running) {

    char ch = getch();
    if (ch == 'q' || ch == '\033')
      is_running = 0;

    if (stream_read_block(screen.buffer, bufsz, frame_stream)) {

      int width, height;
      getmaxyx(stdscr, height, width);
      width = MAX(width - 2 * SCREEN_PAD, 0);
      height = MAX(height - 2 * SCREEN_PAD, 0);

      render_next_frame(&screen, width, height, dt);
    }

    float now = get_secs_since(start_time);
    dt = now - prev_frame_time_s;
    prev_frame_time_s = now;
  }

  pclose(frame_stream);
  endwin();
  return 0;
}
