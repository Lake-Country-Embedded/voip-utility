/*
 * voip-utility - SIP VoIP Testing Utility
 * Analyze command implementation
 */

#include "cli/cli.h"
#include "audio/analyzer.h"
#include "audio/beep_detector.h"
#include "util/json_output.h"
#include "util/log.h"
#include <cJSON.h>
#include <stdio.h>

int vu_cmd_analyze(const vu_cli_args_t *args, vu_config_t *config)
{
    if (!args) return 1;

    const vu_analyze_opts_t *opts = &args->cmd.analyze;
    const bool json = args->global.json_output;

    if (!opts->input_file) {
        VU_LOG_ERROR("Input file is required. Usage: voip-utility analyze <file>");
        return 1;
    }

    VU_LOG_INFO("Analyzing audio file: %s", opts->input_file);

    /* Analyze the file for frequencies */
    vu_analyzer_config_t analyzer_config = vu_analyzer_default_config();
    /* Use config values if available */
    if (config) {
        analyzer_config.min_level_db = config->beep.min_level_db;
        analyzer_config.freq_tolerance_hz = config->beep.freq_tolerance_hz;
    }

    vu_analysis_t analysis;
    if (!vu_analyzer_analyze_file_full(opts->input_file, &analyzer_config, &analysis)) {
        VU_LOG_ERROR("Failed to analyze file (unsupported format or read error): %s",
                     opts->input_file);
        return 1;
    }

    vu_freq_result_t *results = analysis.frames;
    size_t result_count = analysis.count;
    double frame_duration = vu_analysis_frame_duration_sec(&analysis);

    VU_LOG_INFO("Analyzed %zu frames (%u Hz, fft=%d)",
                result_count, analysis.sample_rate, analysis.fft_size);

    /* Structured result for scripting (`-j`). Emitted once at the end so a
     * consumer never has to parse the human-readable log lines. */
    cJSON *jroot = NULL;
    cJSON *jbeeps = NULL;
    if (json) {
        jroot = vu_json_event_create("analysis");
        cJSON_AddStringToObject(jroot, "file", opts->input_file);
        cJSON_AddNumberToObject(jroot, "sample_rate", analysis.sample_rate);
        cJSON_AddNumberToObject(jroot, "fft_size", analysis.fft_size);
        cJSON_AddNumberToObject(jroot, "frame_count", (double)result_count);
    }

    /* Show frequency statistics. Also computed (and attached to the JSON) in
     * scripting mode regardless of the flag, so one call yields everything. */
    if (opts->show_stats || json || (!opts->show_beeps && !opts->show_dtmf)) {
        /* Find dominant frequencies */
        float freq_sum = 0;
        float level_sum = 0;
        float max_level = -200;
        int valid_count = 0;

        for (size_t i = 0; i < result_count; i++) {
            if (results[i].magnitude_db > max_level) {
                max_level = results[i].magnitude_db;
            }
            if (results[i].valid) {
                freq_sum += results[i].frequency;
                level_sum += results[i].magnitude_db;
                valid_count++;
            }
        }

        double avg_freq = valid_count > 0 ? freq_sum / valid_count : 0.0;
        double avg_level = valid_count > 0 ? level_sum / valid_count : 0.0;

        if (opts->show_stats || (!opts->show_beeps && !opts->show_dtmf)) {
            VU_LOG_INFO("Audio statistics:");
            VU_LOG_INFO("  Total frames: %zu", result_count);
            VU_LOG_INFO("  Valid frames (above threshold): %d", valid_count);
            VU_LOG_INFO("  Peak level: %.1f dB", max_level);
            VU_LOG_INFO("  Threshold: %.1f dB", analyzer_config.min_level_db);

            /* Show first few frame details for debugging */
            VU_LOG_DEBUG("First 5 frames:");
            for (size_t i = 0; i < result_count && i < 5; i++) {
                VU_LOG_DEBUG("  Frame %zu: freq=%.1f Hz, level=%.1f dB, valid=%d",
                            i, results[i].frequency, results[i].magnitude_db, results[i].valid);
            }
            if (valid_count > 0) {
                VU_LOG_INFO("  Average frequency: %.1f Hz", avg_freq);
                VU_LOG_INFO("  Average level: %.1f dB", avg_level);
            }
        }

        if (json) {
            cJSON *jstats = cJSON_AddObjectToObject(jroot, "stats");
            cJSON_AddNumberToObject(jstats, "total_frames", (double)result_count);
            cJSON_AddNumberToObject(jstats, "valid_frames", valid_count);
            cJSON_AddNumberToObject(jstats, "peak_db", max_level);
            cJSON_AddNumberToObject(jstats, "avg_frequency_hz", avg_freq);
            cJSON_AddNumberToObject(jstats, "avg_level_db", avg_level);
        }
    }

    /* Detect beeps. Run in scripting mode too so the JSON always carries a
     * beep_count for `analyze -j`. */
    if (opts->show_beeps || json) {
        if (json) {
            jbeeps = cJSON_AddArrayToObject(jroot, "beeps");
        }

        vu_beep_config_t beep_config = config ? config->beep : (vu_beep_config_t){
            .min_level_db = -40,
            .min_duration_sec = 0.05,
            .max_duration_sec = 2.0,
            .target_freq_hz = 0,
            .freq_tolerance_hz = 50,
            .gap_duration_sec = 0.1
        };

        /* Drive the detector at the file's actual sample rate. */
        vu_beep_detector_t *detector = vu_beep_detector_create(&beep_config, analysis.sample_rate);
        if (detector) {
            vu_level_result_t level = {0};

            for (size_t i = 0; i < result_count; i++) {
                double time = i * frame_duration;
                level.rms_db = results[i].magnitude_db;
                level.is_silence = !results[i].valid;

                vu_beep_event_t event;
                if (vu_beep_detector_process(detector, &results[i], &level, time, &event)) {
                    if (opts->show_beeps) {
                        VU_LOG_INFO("  Beep #%d: %.3fs - %.3fs (%.0fms) @ %.0fHz, %.1fdB",
                                    event.beep_index + 1,
                                    event.start_time_sec,
                                    event.end_time_sec,
                                    event.duration_sec * 1000,
                                    event.frequency_hz,
                                    event.avg_level_db);
                    }
                    if (jbeeps) {
                        cJSON *jb = cJSON_CreateObject();
                        cJSON_AddNumberToObject(jb, "index", event.beep_index + 1);
                        cJSON_AddNumberToObject(jb, "start_sec", event.start_time_sec);
                        cJSON_AddNumberToObject(jb, "end_sec", event.end_time_sec);
                        cJSON_AddNumberToObject(jb, "duration_ms", event.duration_sec * 1000);
                        cJSON_AddNumberToObject(jb, "frequency_hz", event.frequency_hz);
                        cJSON_AddNumberToObject(jb, "level_db", event.avg_level_db);
                        cJSON_AddItemToArray(jbeeps, jb);
                    }
                }
            }

            /* Emit a beep that was still active at the end of the file. */
            vu_beep_event_t tail;
            if (vu_beep_detector_flush(detector, result_count * frame_duration, &tail)) {
                if (opts->show_beeps) {
                    VU_LOG_INFO("  Beep #%d: %.3fs - %.3fs (%.0fms) @ %.0fHz, %.1fdB",
                                tail.beep_index + 1, tail.start_time_sec, tail.end_time_sec,
                                tail.duration_sec * 1000, tail.frequency_hz, tail.avg_level_db);
                }
                if (jbeeps) {
                    cJSON *jb = cJSON_CreateObject();
                    cJSON_AddNumberToObject(jb, "index", tail.beep_index + 1);
                    cJSON_AddNumberToObject(jb, "start_sec", tail.start_time_sec);
                    cJSON_AddNumberToObject(jb, "end_sec", tail.end_time_sec);
                    cJSON_AddNumberToObject(jb, "duration_ms", tail.duration_sec * 1000);
                    cJSON_AddNumberToObject(jb, "frequency_hz", tail.frequency_hz);
                    cJSON_AddNumberToObject(jb, "level_db", tail.avg_level_db);
                    cJSON_AddItemToArray(jbeeps, jb);
                }
            }

            const vu_beep_result_t *result = vu_beep_detector_get_result(detector);
            if (opts->show_beeps) {
                VU_LOG_INFO("Detected beeps: %d", result->valid_beep_count);
            }
            if (json) {
                cJSON_AddNumberToObject(jroot, "beep_count", result->valid_beep_count);
            }

            vu_beep_detector_destroy(detector);
        }
    }

    if (opts->show_dtmf) {
        VU_LOG_INFO("DTMF detection: (not yet implemented)");
    }

    if (json) {
        /* Takes ownership of jroot and writes one JSON object to stdout. */
        vu_json_output(jroot);
    }

    vu_analysis_free(&analysis);
    return 0;
}
