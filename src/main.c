#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <alsa/asoundlib.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>

#include "ncurses.h"

#include "char_table.c"

#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define MAX(a, b) (((a) > (b)) ? (a) : (b))

#define SCREEN_PAD 1

#define AUDIO_SAMPLE_RATE 44100
#define AUDIO_PERIOD_SIZE 32

#define BYTES_PER_PIXEL 1
#define VIDEO_FRAME_WIDTH 640
#define VIDEO_FRAME_HEIGHT 480
#define FRAMEBUFFER_SIZE                                                       \
  (BYTES_PER_PIXEL * VIDEO_FRAME_WIDTH * VIDEO_FRAME_HEIGHT)

#define CMD_PAD 64
#define SOUND_CMD_FMT                                                          \
  "ffmpeg -loglevel quiet -re -i data/badapple.mp4 -ac 2 -ar %u -c:a "         \
  "pcm_s16le -vn -f s16le -blocksize %lu pipe:1"
#define SOUND_CMD_MAX (sizeof(SOUND_CMD_FMT) + CMD_PAD)

#define VIDEO_CMD_FMT                                                          \
  "ffmpeg -loglevel quiet -re -i data/badapple.mp4 -c:v rawvideo -s %ux%u "    \
  "-an -pix_fmt gray -f rawvideo pipe:1"
#define VIDEO_CMD_MAX (sizeof(VIDEO_CMD_FMT) + CMD_PAD)

struct video {

  FILE *frame_stream;
  size_t bufsz;
  uint8_t *screen;
};

struct sound {

  snd_pcm_t *alsa_handle;
  snd_pcm_hw_params_t *alsa_params;

  uint32_t sample_rate;
  snd_pcm_uframes_t period_size;

  FILE *source;
  size_t bufsz;
  char *buffer;
};

struct thread_context {
  pthread_t id;
  struct sound sound;
};

static inline void log_error(char *fmt, ...) {

  fprintf(stderr, "ERROR: ");

  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);

  fprintf(stderr, "\n");
}

static inline struct timespec get_time() {

  struct timespec now = {};
  int rc = clock_gettime(CLOCK_REALTIME, &now);
  if (rc != 0) {
    log_error("clock_gettime: %s", strerror(rc));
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

static int stream_read_block(void *buffer, size_t size, FILE *stream) {

  clearerr(stream);
  size_t is_read = fread(buffer, size, 1, stream);
  if (feof(stream))
    return 0;
  if (is_read == 0) {
    int err = ferror(stream);
    if (err) {
      log_error("fread: %d %s\n", err, strerror(err));
      return -1;
    }
  }
  return 1;
}

static int init_video(struct video *video) {

  video->bufsz = FRAMEBUFFER_SIZE;
  video->screen = malloc(video->bufsz);
  if (!video->screen) {
    log_error("malloc\n");
    return 0;
  }

  char video_cmd[VIDEO_CMD_MAX] = {};
  int video_cmd_len = snprintf(video_cmd, VIDEO_CMD_MAX, VIDEO_CMD_FMT,
                               VIDEO_FRAME_WIDTH, VIDEO_FRAME_HEIGHT);
  if (video_cmd_len >= VIDEO_CMD_MAX) {
    log_error("snprintf failed to format video command.\n");
    return 0;
  }

  video->frame_stream = popen(video_cmd, "r");
  if (!video->frame_stream) {
    log_error("popen: %s\n", strerror(errno));
    return 0;
  }

  return 1;
}

static void render_next_frame(uint8_t *buffer, uint32_t width, uint32_t height,
                              float dt) {

  box(stdscr, 0, 0);
  for (int j = 0; j < height; ++j) {

    move(j + SCREEN_PAD, SCREEN_PAD);
    for (int i = 0; i < width; ++i) {

      float texel_xf = (float)(i * VIDEO_FRAME_WIDTH) / width;
      float texel_yf = (float)(j * VIDEO_FRAME_HEIGHT) / height;

      uint32_t texel_x1 = (uint32_t)texel_xf;
      uint32_t texel_y1 = (uint32_t)texel_yf;
      uint32_t texel_x2 = texel_x1 + 1;
      uint32_t texel_y2 = texel_y1 + 1;

      uint32_t texel11 = buffer[texel_x1 + texel_y1 * VIDEO_FRAME_WIDTH];
      uint32_t texel12 = buffer[texel_x1 + texel_y2 * VIDEO_FRAME_WIDTH];
      uint32_t texel21 = buffer[texel_x2 + texel_y1 * VIDEO_FRAME_WIDTH];
      uint32_t texel22 = buffer[texel_x2 + texel_y2 * VIDEO_FRAME_WIDTH];

      float t = (texel_xf - (float)texel_x1);
      float inv_t = (1 - t);
      float f1 = (float)texel21 * t + (float)texel11 * inv_t;
      float f2 = (float)texel22 * t + (float)texel12 * inv_t;

      float s = (texel_yf - (float)texel_y1);
      float f3 = f2 * s + f1 * (1 - s);
      uint8_t pix = (uint8_t)(f3 + 0.5f);

      char ch = g_value_to_char[pix];
      addch(ch);
    }
  }

  move(0, SCREEN_PAD);
  printw(" %dx%d - %2.1f fps %.1f mspf ", width, height, 1.0f / dt, 1e3f * dt);
  refresh();
}

static int alsa_init(struct sound *sound) {

  sound->alsa_handle = NULL;
  int rc =
      snd_pcm_open(&sound->alsa_handle, "default", SND_PCM_STREAM_PLAYBACK, 0);
  if (rc < 0) {
    log_error("snd_pcm_open: %s\n", snd_strerror(rc));
    return 0;
  }

  snd_pcm_hw_params_alloca(&sound->alsa_params);
  snd_pcm_hw_params_any(sound->alsa_handle, sound->alsa_params);

  snd_pcm_hw_params_set_access(sound->alsa_handle, sound->alsa_params,
                               SND_PCM_ACCESS_RW_INTERLEAVED);
  snd_pcm_hw_params_set_format(sound->alsa_handle, sound->alsa_params,
                               SND_PCM_FORMAT_S16_LE);
  snd_pcm_hw_params_set_channels(sound->alsa_handle, sound->alsa_params, 2);

  int dir = 0;
  sound->sample_rate = AUDIO_SAMPLE_RATE;
  snd_pcm_hw_params_set_rate_near(sound->alsa_handle, sound->alsa_params,
                                  &sound->sample_rate, &dir);

  sound->period_size = AUDIO_PERIOD_SIZE;
  snd_pcm_hw_params_set_period_size(sound->alsa_handle, sound->alsa_params,
                                    sound->period_size, dir);

  rc = snd_pcm_hw_params(sound->alsa_handle, sound->alsa_params);
  if (rc < 0) {
    log_error("snd_pcm_hw_params: %s\n", snd_strerror(rc));
    return 0;
  }

  snd_pcm_hw_params_get_period_size(sound->alsa_params, &sound->period_size,
                                    &dir);
  return 1;
}

static int sound_start_playback(struct sound *sound) {

  sound->bufsz =
      snd_pcm_frames_to_bytes(sound->alsa_handle, sound->period_size);
  sound->buffer = calloc(1, sound->bufsz);
  if (!sound->buffer) {
    log_error("malloc\n");
    return 0;
  }

  char sound_cmd[SOUND_CMD_MAX] = {};
  int sound_cmd_len = snprintf(sound_cmd, SOUND_CMD_MAX, SOUND_CMD_FMT,
                               sound->sample_rate, sound->bufsz);
  if (sound_cmd_len >= SOUND_CMD_MAX) {
    log_error("snprintf failed to format sound command.\n");
    return 0;
  }

  sound->source = popen(sound_cmd, "r");
  if (!sound->source) {
    log_error("popen: %s\n", strerror(errno));
    return 0;
  }

  // NOTE: Write silence into the buffer to start
  snd_pcm_prepare(sound->alsa_handle);
  int rc =
      snd_pcm_writei(sound->alsa_handle, sound->buffer, sound->period_size);
  if (rc < 0)
    snd_pcm_recover(sound->alsa_handle, rc, 1);

  return 1;
}

static int sound_play_next_period(struct sound *sound) {

  if (!stream_read_block(sound->buffer, sound->bufsz, sound->source))
    return 0;

  int rc =
      snd_pcm_writei(sound->alsa_handle, sound->buffer, sound->period_size);
  if (rc < 0)
    snd_pcm_recover(sound->alsa_handle, rc, 1);
  else if (rc != (int)sound->period_size)
    fprintf(stderr, "WARNING: short write (%d frames)\n", rc);

  return 1;
}

void *sound_thread_proc(void *arg) {

  struct thread_context *ctx = arg;

  for (;;) {
    if (!sound_play_next_period(&ctx->sound))
      break;
  }

  snd_pcm_drain(ctx->sound.alsa_handle);
  snd_pcm_close(ctx->sound.alsa_handle);
  free(ctx->sound.buffer);
  return NULL;
}

static int dispatch_sound_thread(struct thread_context *ctx) {

  if (!alsa_init(&ctx->sound))
    return 0;

  if (!sound_start_playback(&ctx->sound))
    return 0;

  int rc = pthread_create(&ctx->id, NULL, sound_thread_proc, ctx);
  if (rc != 0) {
    log_error("pthread_create: %s\n", strerror(rc));
    return 0;
  }

  return 1;
}

static int close_sound_thread(struct thread_context *ctx) {

  int rc = pthread_cancel(ctx->id);
  if (rc != 0) {
    log_error("pthread_cancel: %s\n", strerror(rc));
    return 0;
  }

  rc = pthread_join(ctx->id, NULL);
  if (rc != 0) {
    log_error("pthread_join: %s\n", strerror(rc));
    return 0;
  }

  pclose(ctx->sound.source);
  return 1;
}

void exit_cleanup() {

  echo();
  nocbreak();
  curs_set(1);
  endwin();
}

int main(int argc, char **argv) {

  initscr();
  cbreak();
  noecho();
  timeout(0);
  curs_set(0);

  atexit(exit_cleanup);

  float dt = 0;
  float prev_frame_time_s = 0;
  struct timespec start_time = get_time();

  struct video video = {};
  if (!init_video(&video))
    exit(EXIT_FAILURE);

  struct thread_context thread_ctx = {};
  if (!dispatch_sound_thread(&thread_ctx))
    exit(EXIT_FAILURE);

  for (;;) {

    char ch = getch();
    if (ch == 'q' || ch == '\033')
      break;

    int width, height;
    getmaxyx(stdscr, height, width);
    width = MAX(width - 2 * SCREEN_PAD, 0);
    height = MAX(height - 2 * SCREEN_PAD, 0);

    int rc = stream_read_block(video.screen, video.bufsz, video.frame_stream);
    if (rc == 0)
      break;
    if (rc > 0)
      render_next_frame(video.screen, width, height, dt);

    float now = get_secs_since(start_time);
    dt = now - prev_frame_time_s;
    prev_frame_time_s = now;
  }

  pclose(video.frame_stream);
  close_sound_thread(&thread_ctx);
  endwin();
  exit(EXIT_SUCCESS);
}
