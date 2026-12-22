/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "port_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PokopiaSettings pokopia_settings = {
    .fps_counter = true, .debug_info = false, .prompts = POKOPIA_PROMPTS_PLAYSTATION,
    .confirm = POKOPIA_CONFIRM_CIRCLE, .frame_cap = 60, .upscaler = POKOPIA_UPSCALER_FSR, .sharpness = 3,
    .render_height = 1080, .anonymous_logs = true, .link_play = true, .speaker_volume = 100,
    .rumble = POKOPIA_RUMBLE_HIGH,
};
atomic_uint pokopia_glyph_generation;
unsigned pokopia_render_height_running = 1080;
const char *pokopia_game_files_version; /* osk.h */
bool pokopia_game_files_from_package;

bool pokopia_settings_render_height_valid(unsigned height)
{
    return height == 720 || height == 900 || height == 1080 || height == 1296 || height == 1440;
}

bool pokopia_settings_speaker_valid(unsigned volume)
{
    return volume == 0 || volume == 25 || volume == 50 || volume == 75 || volume == 100;
}

void pokopia_settings_defaults(PokopiaSettings *settings)
{
    *settings = (PokopiaSettings){
        .fps_counter = true, .debug_info = false, .prompts = POKOPIA_PROMPTS_PLAYSTATION,
        .confirm = POKOPIA_CONFIRM_CIRCLE, .frame_cap = 60, .upscaler = POKOPIA_UPSCALER_FSR, .sharpness = 3,
        .render_height = 1080, .anonymous_logs = true, .link_play = true, .speaker_volume = 100,
        .rumble = POKOPIA_RUMBLE_HIGH,
    };
}

void pokopia_settings_load(PokopiaSettings *settings, const char *path)
{
    pokopia_settings_defaults(settings);
    FILE *file = fopen(path, "r");
    if (!file)
        return;
    char line[128];
    while (fgets(line, sizeof line, file)) {
        char key[48];
        unsigned value;
        if (sscanf(line, " %47[a-z_] = %u", key, &value) != 2)
            continue;
        if (!strcmp(key, "fps_counter"))
            settings->fps_counter = value != 0;
        else if (!strcmp(key, "debug_info"))
            settings->debug_info = value != 0;
        else if (!strcmp(key, "prompts") && value <= POKOPIA_PROMPTS_XBOX)
            settings->prompts = value;
        else if (!strcmp(key, "confirm") && value <= POKOPIA_CONFIRM_CROSS)
            settings->confirm = value;
        else if (!strcmp(key, "frame_cap") && (value == 0 || value == 30 || value == 60))
            settings->frame_cap = value;
        else if (!strcmp(key, "upscaler") && value <= POKOPIA_UPSCALER_BILINEAR)
            settings->upscaler = value;
        else if (!strcmp(key, "sharpness") && value < POKOPIA_SHARPNESS_LEVELS)
            settings->sharpness = value;
        else if (!strcmp(key, "render_height") && pokopia_settings_render_height_valid(value))
            settings->render_height = value;
        else if (!strcmp(key, "anonymous_logs"))
            settings->anonymous_logs = value != 0;
        /* "link_play" (1.2.8-1.2.9, hidden, written as 0 everywhere) is ignored: Link Play is on by default now */
        else if (!strcmp(key, "internet_link_play"))
            settings->link_play = value != 0;
        else if (!strcmp(key, "frame_generation") && value < POKOPIA_FRAMEGEN_KINDS)
            settings->frame_generation = value;
        else if (!strcmp(key, "controller_speaker") && pokopia_settings_speaker_valid(value))
            settings->speaker_volume = value;
        else if (!strcmp(key, "vibration") && value < POKOPIA_RUMBLE_LEVELS)
            settings->rumble = value;
    }
    fclose(file);
}

bool pokopia_settings_save(const PokopiaSettings *settings, const char *path)
{
    char temp[256];
    snprintf(temp, sizeof temp, "%s.tmp", path);
    FILE *file = fopen(temp, "w");
    if (!file)
        return false;
    fprintf(file,
            "# Pokopia PS5 port settings (hold the touch pad in game to change them)\n"
            "fps_counter = %u\ndebug_info = %u\n"
            "# prompts: 0 PlayStation, 1 Nintendo, 2 Xbox; confirm: 0 Circle, 1 Cross\n"
            "prompts = %u\nconfirm = %u\n"
            "# frame_cap: 60, 30 or 0 (uncapped); upscaler: 0 FSR 1, 1 bilinear; sharpness: 0-4\n"
            "frame_cap = %u\nupscaler = %u\nsharpness = %u\n"
            "# render_height: 720, 900, 1080, 1296 or 1440 (experimental); applies after a restart\n"
            "render_height = %u\n"
            "# anonymous_logs: 1 sends anonymous status, logs and screenshots to help fix the port, 0 sends nothing\n"
            "anonymous_logs = %u\n"
            "# internet_link_play: 1 lets the game's Link Play reach other players over the internet (PS5 and Recompia\n"
            "# on PC) through Recompia's relay, 0 turns it off\n"
            "internet_link_play = %u\n"
            "# frame_generation: a generated frame between every two (60 fps as 120, 30 as 60; with FSR): 1 MihawkGen,\n"
            "# 2 Lossless Scaling (needs your own Lossless.dll in the game's data folder), 0 off\n"
            "frame_generation = %u\n"
            "# controller_speaker: Pokemon sounds on the DualSense speaker at 25, 50, 75 or 100 (percent), 0 on the TV\n"
            "controller_speaker = %u\n"
            "# vibration: 0 high, 1 medium, 2 low\n"
            "vibration = %u\n",
            settings->fps_counter, settings->debug_info, settings->prompts, settings->confirm, settings->frame_cap,
            settings->upscaler, settings->sharpness, settings->render_height, settings->anonymous_logs,
            settings->link_play, settings->frame_generation, settings->speaker_volume, settings->rumble);
    const bool ok = fclose(file) == 0;
    return ok && rename(temp, path) == 0;
}

float pokopia_settings_rcas_stops(unsigned level)
{
    static const float stops[POKOPIA_SHARPNESS_LEVELS] = {2.0f, 1.0f, 0.5f, 0.25f, 0.0f};
    return stops[level < POKOPIA_SHARPNESS_LEVELS ? level : 3];
}
