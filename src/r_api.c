/** @file
    Generic RF data receiver and decoder for ISM band devices using RTL-SDR and SoapySDR.

    Copyright (C) 2019 Christian W. Zuckschwerdt <zany@triq.net>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

#include "r_api.h"
#include "r_util.h"
#include "rtl_433.h"
#include "r_private.h"
#include "rtl_433_devices.h"
#include "r_device.h"
#include "pulse_slicer.h"
#include "pulse_detect_fsk.h"
#include "bitbuffer.h"
#include "decoder_util.h"
#include "sdr.h"
#include "data.h"
#include "data_tag.h"
#include "list.h"
#include "optparse.h"
#include "output_file.h"
#include "output_log.h"
#include "output_udp.h"
#include "output_mqtt.h"
#include "output_influx.h"
#include "output_trigger.h"
#include "output_rtltcp.h"
#include "write_sigrok.h"
#include "sigmf.h"
#include "mongoose.h"
#include "compat_time.h"
#include "logger.h"
#include "fatal.h"
#include "http_server.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#ifdef _MSC_VER
#define F_OK 0
#endif
#endif
#ifndef _MSC_VER
#include <unistd.h>
#endif

#ifndef _MSC_VER
#include <getopt.h>
#else
#include "getopt/getopt.h"
#endif

/* helper */

struct mg_mgr *get_mgr(r_cfg_t *cfg)
{
    if (!cfg->mgr) {
        cfg->mgr = calloc(1, sizeof(*cfg->mgr));
        if (!cfg->mgr)
            FATAL_CALLOC("get_mgr()");
        mg_mgr_init(cfg->mgr, NULL);
    }

    return cfg->mgr;
}

void set_center_freq(r_cfg_t *cfg, uint32_t center_freq)
{
    cfg->frequencies = 1;
    cfg->frequency_index = 0;
    cfg->frequency[0] = center_freq;
    cfg->hop_rates = 0; // no more hopping: keep the rate that is running (or is set next)
    // cfg->center_frequency = center_freq; // actually applied in the sdr event
    sdr_set_center_freq(cfg->dev, center_freq, 1);
}

int set_freq_correction(r_cfg_t *cfg, int freq_correction)
{
    // no device open: start_sdr() applies it when one is
    int r = cfg->dev ? sdr_set_freq_correction(cfg->dev, freq_correction, 0) : 0;
    if (r >= 0) {
        // the sdr event does not update it: this is what get_ppm_error reports and a restart applies
        cfg->ppm_error = freq_correction;
    }
    return r;
}

int set_sample_rate(r_cfg_t *cfg, uint32_t sample_rate)
{
    if (!cfg->dev) {
        cfg->samp_rate = sample_rate; // no device open: start_sdr() applies it when one is
        cfg->hop_rates = 0;           // a rate set by hand applies to every frequency
        return 0;
    }
    // cfg->samp_rate = sample_rate; // actually applied in the sdr event
    int r = sdr_set_sample_rate(cfg->dev, sample_rate, 0);
    if (r >= 0) {
        cfg->hop_rates = 0; // a rate set by hand applies to every frequency (a refused one changes nothing)
    }
    return r;
}

void set_gain_str(struct r_cfg *cfg, char const *gain_str)
{
    free(cfg->gain_str);
    if (!gain_str) {
        cfg->gain_str = NULL; // auto gain
    }
    else {
        cfg->gain_str = strdup(gain_str);
        if (!cfg->gain_str)
            WARN_STRDUP("set_gain_str()");
    }
    sdr_set_tuner_gain(cfg->dev, gain_str, 0);
}

/* general */

void r_init_cfg(r_cfg_t *cfg)
{
    cfg->out_block_size  = DEFAULT_BUF_LENGTH;
    cfg->samp_rate       = DEFAULT_SAMPLE_RATE;
    cfg->conversion_mode = CONVERT_NATIVE;
    cfg->fsk_pulse_detect_mode = FSK_PULSE_DETECT_AUTO;
    // Default log level is to show all LOG_FATAL, LOG_ERROR, LOG_WARNING
    // abnormal messages and LOG_CRITICAL information.
    cfg->verbosity = LOG_WARNING;

    list_ensure_size(&cfg->in_files, 100);
    list_ensure_size(&cfg->output_handler, 16);

    // collect devices list, this should be a module
    // a table of pointers: a table of r_device values would be a ~40 KB stack frame
    static r_device const *const r_devices[] = {
#define DECL(name) &name,
            DEVICES
#undef DECL
    };

    cfg->num_r_devices = sizeof(r_devices) / sizeof(*r_devices);
    cfg->devices = malloc(cfg->num_r_devices * sizeof(*cfg->devices));
    if (!cfg->devices)
        FATAL_CALLOC("r_init_cfg()");

    for (unsigned i = 0; i < cfg->num_r_devices; i++) {
        cfg->devices[i] = *r_devices[i];
        cfg->devices[i].protocol_num = i + 1;
    }

    cfg->demod = calloc(1, sizeof(*cfg->demod));
    if (!cfg->demod)
        FATAL_CALLOC("r_init_cfg()");

    cfg->demod->level_limit = 0.0f;
    cfg->demod->min_level = -12.1442f;
    cfg->demod->min_snr = 9.0f;
    // Pulse detect will only print LOG_NOTICE and lower.
    cfg->demod->detect_verbosity = LOG_WARNING;

    // note: this should be optional
    cfg->demod->pulse_detect = pulse_detect_create();
    for (unsigned i = 0; i < FSK_PULSE_DETECTOR_COUNT; ++i) {
        pulse_detect_fsk_init(&cfg->demod->pulse_detect_fsk[i]);
    }
    cfg->demod->lora_fm_demod = lora_fm_demod_create();
    if (!cfg->demod->lora_fm_demod)
        FATAL_CALLOC("lora_fm_demod_create()");
    // initialize tables
    baseband_init();

    time(&cfg->demod->running_since);
    time(&cfg->demod->frames_since);
    get_time_now(&cfg->demod->now);

    list_ensure_size(&cfg->demod->r_devs, 100);
    list_ensure_size(&cfg->demod->dumper, 32);
}

r_cfg_t *r_create_cfg(void)
{
    r_cfg_t *cfg = calloc(1, sizeof(*cfg));
    if (!cfg)
        FATAL_CALLOC("r_create_cfg()");

    r_init_cfg(cfg);

    return cfg;
}

static void silenced_handler(struct mg_connection *nc, int ev, void *ev_data)
{
    UNUSED(nc);
    UNUSED(ev);
    UNUSED(ev_data);
}

static void close_dumper(file_info_t *dumper)
{
    if (!dumper) {
        return;
    }
    if (dumper->container == FILEFMT_SIGMF && dumper->file_aux) {
        sigmf_writer_close((sigmf_t *)dumper->file_aux);
        sigmf_free_items((sigmf_t *)dumper->file_aux);
        free(dumper->file_aux);
        dumper->file_aux = NULL;
        dumper->file = NULL;
    }

    if (dumper->file && (dumper->file != stdout)) {
        fclose(dumper->file);
        dumper->file = NULL;
    }
}

void r_free_cfg(r_cfg_t *cfg)
{
    if (cfg->dev) {
        sdr_deactivate(cfg->dev);
        sdr_close(cfg->dev);
        cfg->dev = NULL;
    }

    free(cfg->gain_str);
    cfg->gain_str = NULL;

    free(cfg->dedup_cache);
    cfg->dedup_cache = NULL;

    for (void **iter = cfg->demod->dumper.elems; iter && *iter; ++iter) {
        close_dumper(*iter);
    }
    list_free_elems(&cfg->demod->dumper, free);

    list_free_elems(&cfg->demod->r_devs, (list_elem_free_fn)free_protocol);

    if (cfg->demod->am_analyze)
        am_analyze_free(cfg->demod->am_analyze);
    cfg->demod->am_analyze = NULL;

    pulse_detect_free(cfg->demod->pulse_detect);
    cfg->demod->pulse_detect = NULL;
    psk_demod_free(cfg->demod->psk_demod);
    cfg->demod->psk_demod = NULL;

    lora_fm_demod_free(cfg->demod->lora_fm_demod);
    cfg->demod->lora_fm_demod = NULL;

    list_free_elems(&cfg->raw_handler, (list_elem_free_fn)raw_output_free);

    r_logger_set_log_handler(NULL, NULL);

    list_free_elems(&cfg->output_handler, (list_elem_free_fn)data_output_free);

    list_free_elems(&cfg->data_tags, (list_elem_free_fn)data_tag_free);

    list_free_elems(&cfg->in_files, NULL);

    free(cfg->demod);
    cfg->demod = NULL;

    free(cfg->devices);
    cfg->devices = NULL;

    // mg_mgr_free() polls once more and closes every connection through its handler, but the state
    // those handlers use (outputs, the demod, cfg's timer) is freed by now: silence them first
    if (cfg->mgr) {
        for (struct mg_connection *nc = mg_next(cfg->mgr, NULL); nc != NULL; nc = mg_next(cfg->mgr, nc)) {
            nc->handler = silenced_handler;
        }
    }
    mg_mgr_free(cfg->mgr);
    free(cfg->mgr);
    cfg->mgr = NULL;

    //free(cfg);
}

/* device decoder protocols */

void register_protocol(r_cfg_t *cfg, r_device const *r_dev, char *arg)
{
    // use arg of 'v', 'vv', 'vvv' as device verbosity
    int dev_verbose = 0;
    if (arg && *arg == 'v') {
        for (; *arg == 'v'; ++arg) {
            dev_verbose++;
        }
        if (*arg) {
            arg++; // skip separator
        }
    }

    // use any other arg as device parameter
    r_device *p;
    if (r_dev->create_fn) {
        p = r_dev->create_fn(arg);
    }
    else {
        if (arg && *arg) {
            fprintf(stderr, "Protocol [%u] \"%s\" does not take arguments \"%s\"!\n", r_dev->protocol_num, r_dev->name, arg);
        }
        p  = malloc(sizeof(*p));
        if (!p)
            FATAL_CALLOC("register_protocol()");
        *p = *r_dev; // copy
    }

    p->verbose      = dev_verbose ? dev_verbose : (cfg->verbosity > 4 ? cfg->verbosity - 5 : 0);
    p->verbose_bits = cfg->verbose_bits;
    p->log_fn       = log_device_handler;

    p->output_fn  = data_acquired_handler;
    p->output_ctx = cfg;

    list_push(&cfg->demod->r_devs, p);

    if (cfg->verbosity >= LOG_INFO) {
        fprintf(stderr, "Registering protocol [%u] \"%s\"\n", r_dev->protocol_num, r_dev->name);
    }
}

void free_protocol(r_device *r_dev)
{
    free(r_dev->decode_ctx);
    free(r_dev);
}

void unregister_protocol(r_cfg_t *cfg, r_device *r_dev)
{
    if (!cfg || !cfg->demod || !r_dev || !r_dev->name) {
        return;
    }
    for (size_t i = 0; i < cfg->demod->r_devs.len; ++i) { // list might contain NULLs
        r_device *p = cfg->demod->r_devs.elems[i];
        if (!p || !p->name)
            continue;
        if (!strcmp(p->name, r_dev->name)) {
            list_remove(&cfg->demod->r_devs, i, (list_elem_free_fn)free_protocol);
            i--; // so we don't skip the next elem now shifted down
        }
    }
}

void register_all_protocols(r_cfg_t *cfg, unsigned disabled)
{
    for (int i = 0; i < cfg->num_r_devices; i++) {
        // register all device protocols that are not disabled
        if (cfg->devices[i].disabled <= disabled) {
            register_protocol(cfg, &cfg->devices[i], NULL);
        }
    }
}

/* output helper */

char *time_pos_str(r_cfg_t *cfg, unsigned samples_ago, char *buf)
{
    if (cfg->report_time == REPORT_TIME_SAMPLES) {
        double s_per_sample = 1.0f / cfg->samp_rate;
        return sample_pos_str(cfg->demod->sample_file_pos - samples_ago * s_per_sample, buf);
    }
    else {
        struct timeval ago = cfg->demod->now;
        double us_per_sample = 1e6 / cfg->samp_rate;
        unsigned usecs_ago   = samples_ago * us_per_sample;
        while (ago.tv_usec < (int)usecs_ago) {
            ago.tv_sec -= 1;
            ago.tv_usec += 1000000;
        }
        ago.tv_usec -= usecs_ago;

        char const *format = NULL;
        if (cfg->report_time == REPORT_TIME_UNIX)
            format = "%s";
        else if (cfg->report_time == REPORT_TIME_ISO)
            format = "%Y-%m-%dT%H:%M:%S";

        if (cfg->report_time_hires)
            return usecs_time_str(buf, format, cfg->report_time_tz, &ago);
        else
            return format_time_str(buf, format, cfg->report_time_tz, ago.tv_sec);
    }
}

// well-known fields "time", "msg" and "codes" are used to output general decoder messages
// well-known field "bits" is only used when verbose bits (-M bits) is requested
// well-known field "tag" is only used when output tagging is requested
// well-known field "protocol" is only used when model protocol is requested
// well-known field "description" is only used when model description is requested
// well-known fields "mod", "freq", "freq1", "freq2", "rssi", "snr", "noise",
// "sf", "bw", "cr", and "sync" are used by the meta report option
char const **well_known_output_fields(r_cfg_t *cfg)
{
    list_t field_list = {0};
    list_ensure_size(&field_list, 15);

    list_push(&field_list, "time");
    list_push(&field_list, "msg");
    list_push(&field_list, "codes");

    if (cfg->verbose_bits)
        list_push(&field_list, "bits");

    for (void **iter = cfg->data_tags.elems; iter && *iter; ++iter) {
        data_tag_t *tag = *iter;
        if (tag->key) {
            list_push(&field_list, (void *)tag->key);
        }
        else {
            list_push_all(&field_list, (void **)tag->includes);
        }
    }

    if (cfg->report_protocol)
        list_push(&field_list, "protocol");
    if (cfg->report_description)
        list_push(&field_list, "description");
    if (cfg->report_meta) {
        list_push(&field_list, "mod");
        list_push(&field_list, "freq");
        list_push(&field_list, "freq1");
        list_push(&field_list, "freq2");
        list_push(&field_list, "rssi");
        list_push(&field_list, "snr");
        list_push(&field_list, "noise");
        list_push(&field_list, "sf");
        list_push(&field_list, "bw");
        list_push(&field_list, "cr");
        list_push(&field_list, "sync");
    }

    return (char const **)field_list.elems;
}

/** Convert CSV keys according to selected conversion mode. Replacement is static but in-place. */
static char const **convert_csv_fields(r_cfg_t *cfg, char const **fields)
{
    if (cfg->conversion_mode == CONVERT_SI) {
        for (char const **p = fields; *p; ++p) {
            if (!strcmp(*p, "temperature_F")) *p = "temperature_C";
            else if (!strcmp(*p, "pressure_PSI")) *p = "pressure_kPa";
            else if (!strcmp(*p, "rain_in")) *p = "rain_mm";
            else if (!strcmp(*p, "rain_rate_in_h")) *p = "rain_rate_mm_h";
            else if (!strcmp(*p, "wind_avg_mi_h")) *p = "wind_avg_km_h";
            else if (!strcmp(*p, "wind_max_mi_h")) *p = "wind_max_km_h";
        }
    }

    if (cfg->conversion_mode == CONVERT_CUSTOMARY) {
        for (char const **p = fields; *p; ++p) {
            if (!strcmp(*p, "temperature_C")) *p = "temperature_F";
            else if (!strcmp(*p, "temperature_1_C")) *p = "temperature_1_F";
            else if (!strcmp(*p, "temperature_2_C")) *p = "temperature_2_F";
            else if (!strcmp(*p, "setpoint_C")) *p = "setpoint_F";
            else if (!strcmp(*p, "pressure_hPa")) *p = "pressure_inHg";
            else if (!strcmp(*p, "pressure_kPa")) *p = "pressure_PSI";
            else if (!strcmp(*p, "rain_mm")) *p = "rain_in";
            else if (!strcmp(*p, "rain_rate_mm_h")) *p = "rain_rate_in_h";
            else if (!strcmp(*p, "wind_avg_km_h")) *p = "wind_avg_mi_h";
            else if (!strcmp(*p, "wind_max_km_h")) *p = "wind_max_mi_h";
            else if (!strcmp(*p, "wind_avg_m_s")) *p = "wind_avg_mi_h";
            else if (!strcmp(*p, "wind_max_m_s")) *p = "wind_max_mi_h";
        }
    }
    return fields;
}

// find the fields output for CSV
char const **determine_csv_fields(r_cfg_t *cfg, char const *const *well_known, int *num_fields)
{
    list_t field_list = {0};
    list_ensure_size(&field_list, 100);

    // always add well-known fields
    list_push_all(&field_list, (void **)well_known);

    list_t *r_devs = &cfg->demod->r_devs;
    for (void **iter = r_devs->elems; iter && *iter; ++iter) {
        r_device *r_dev = *iter;
        if (r_dev->fields)
            list_push_all(&field_list, (void **)r_dev->fields);
        else
            fprintf(stderr, "rtl_433: warning: %u \"%s\" does not support CSV output\n",
                    r_dev->protocol_num, r_dev->name);
    }
    convert_csv_fields(cfg, (char const **)field_list.elems);

    if (num_fields)
        *num_fields = (int)field_list.len;
    return (char const **)field_list.elems;
}

int run_ook_demods(list_t *r_devs, pulse_data_t *pulse_data)
{
    int p_events = 0;

    unsigned next_priority = 0; // next smallest on each loop through decoders
    // run all decoders of each priority, stop if an event is produced
    for (unsigned priority = 0; !p_events && priority < UINT_MAX; priority = next_priority) {
        next_priority = UINT_MAX;
        for (void **iter = r_devs->elems; iter && *iter; ++iter) {
            r_device *r_dev = *iter;

            // Find next smallest priority
            if (r_dev->priority > priority && r_dev->priority < next_priority)
                next_priority = r_dev->priority;
            // Run only current priority
            if (r_dev->priority != priority)
                continue;

            switch (r_dev->modulation) {
            case OOK_PULSE_PCM:
            // case OOK_PULSE_RZ:
                p_events += pulse_slicer_pcm(pulse_data, r_dev);
                break;
            case OOK_PULSE_PPM:
                p_events += pulse_slicer_ppm(pulse_data, r_dev);
                break;
            case OOK_PULSE_PWM:
                p_events += pulse_slicer_pwm(pulse_data, r_dev);
                break;
            case OOK_PULSE_MANCHESTER_ZEROBIT:
                p_events += pulse_slicer_manchester_zerobit(pulse_data, r_dev);
                break;
            case OOK_PULSE_PIWM_RAW:
                p_events += pulse_slicer_piwm_raw(pulse_data, r_dev);
                break;
            case OOK_PULSE_PIWM_DC:
                p_events += pulse_slicer_piwm_dc(pulse_data, r_dev);
                break;
            case OOK_PULSE_DMC:
                p_events += pulse_slicer_dmc(pulse_data, r_dev);
                break;
            case OOK_PULSE_PWM_OSV1:
                p_events += pulse_slicer_osv1(pulse_data, r_dev);
                break;
            case OOK_PULSE_NRZS:
                p_events += pulse_slicer_nrzs(pulse_data, r_dev);
                break;
            case OOK_PULSE_RZI:
                p_events += pulse_slicer_rzi(pulse_data, r_dev);
                break;
            // PSK and FSK decoders
            case PSK_PULSE_DBPSK:
            case FSK_PULSE_PCM:
            case FSK_PULSE_PWM:
            case FSK_PULSE_MANCHESTER_ZEROBIT:
            case LORA:
                break;
            default:
                fprintf(stderr, "Unknown modulation %u in protocol!\n", r_dev->modulation);
            }
        }
    }

    return p_events;
}

void init_psk_demod(r_cfg_t *cfg)
{
    struct dm_state *demod = cfg->demod;

    for (void **iter = demod->r_devs.elems; iter && *iter; ++iter) {
        r_device const *r_dev = *iter;
        if (r_dev->modulation != PSK_PULSE_DBPSK) {
            continue;
        }
        if (!demod->psk_demod) {
            demod->psk_demod = psk_demod_create();
            if (!demod->psk_demod) {
                FATAL_CALLOC("init_psk_demod()");
            }
        }
        if (!psk_demod_add_rate(demod->psk_demod, (unsigned)(r_dev->long_width * 1000.0f + 0.5f))) {
            print_logf(LOG_WARNING, "Protocol", "No PSK demodulation for \"%s\", too many bit rates", r_dev->name);
        }
    }
}

int run_psk_demods(list_t *r_devs, pulse_data_t *pulse_data)
{
    int p_events = 0;

    for (void **iter = r_devs->elems; iter && *iter; ++iter) {
        r_device *r_dev = *iter;
        if (r_dev->modulation == PSK_PULSE_DBPSK) {
            p_events += pulse_slicer_dbpsk(pulse_data, r_dev);
        }
    }

    return p_events;
}

int run_fsk_demods(list_t *r_devs, pulse_data_t *fsk_pulse_data)
{
    int p_events = 0;

    unsigned next_priority = 0; // next smallest on each loop through decoders
    // run all decoders of each priority, stop if an event is produced
    for (unsigned priority = 0; !p_events && priority < UINT_MAX; priority = next_priority) {
        next_priority = UINT_MAX;
        for (void **iter = r_devs->elems; iter && *iter; ++iter) {
            r_device *r_dev = *iter;

            // Find next smallest priority
            if (r_dev->priority > priority && r_dev->priority < next_priority)
                next_priority = r_dev->priority;
            // Run only current priority
            if (r_dev->priority != priority)
                continue;

            switch (r_dev->modulation) {
            // OOK decoders
            case OOK_PULSE_PCM:
            // case OOK_PULSE_RZ:
            case OOK_PULSE_PPM:
            case OOK_PULSE_PWM:
            case OOK_PULSE_MANCHESTER_ZEROBIT:
            case OOK_PULSE_PIWM_RAW:
            case OOK_PULSE_PIWM_DC:
            case OOK_PULSE_DMC:
            case OOK_PULSE_PWM_OSV1:
            case OOK_PULSE_NRZS:
            case OOK_PULSE_RZI:
            case PSK_PULSE_DBPSK:
                break;
            case FSK_PULSE_PCM:
                p_events += pulse_slicer_pcm(fsk_pulse_data, r_dev);
                break;
            case FSK_PULSE_PWM:
                p_events += pulse_slicer_pwm(fsk_pulse_data, r_dev);
                break;
            case FSK_PULSE_MANCHESTER_ZEROBIT:
                p_events += pulse_slicer_manchester_zerobit(fsk_pulse_data, r_dev);
                break;
            case LORA:
                break;
            default:
                fprintf(stderr, "Unknown modulation %u in protocol!\n", r_dev->modulation);
            }
        }
    }

    return p_events;
}

int get_lora_params(list_t *r_devs, unsigned *spreading_factor,
        uint32_t *bandwidth, unsigned *sync_word)
{
    int found = 0;
    for (void **iter = r_devs->elems; iter && *iter; ++iter) {
        r_device const *r_dev = *iter;
        if (r_dev->modulation == LORA) {
            if (!found) {
                *spreading_factor = r_dev->lora_spreading_factor;
                *bandwidth = r_dev->lora_bandwidth;
                *sync_word = r_dev->lora_sync_word;
                found = 1;
            }
            else {
                if (*spreading_factor != r_dev->lora_spreading_factor) {
                    *spreading_factor = 0;
                }
                if (*bandwidth != r_dev->lora_bandwidth) {
                    *bandwidth = 0;
                }
                if (*sync_word != r_dev->lora_sync_word) {
                    *sync_word = 0;
                }
            }
        }
    }
    return found;
}

static int account_lora_event(r_device *device, bitbuffer_t *bits)
{
    int ret = device->decode_fn ? device->decode_fn(device, bits) : 0;
    device->decode_events += 1;
    if (ret > 0) {
        device->decode_ok += 1;
        device->decode_messages += ret;
    }
    else if (ret >= DECODE_FAIL_SANITY) {
        device->decode_fails[-ret] += 1;
        ret = 0;
    }
    else {
        print_logf(LOG_ERROR, __func__, "Decoder \"%s\" gave invalid return value %d: notify maintainer",
                device->name, ret);
        exit(1);
    }

    if (!device->decode_fn || (device->verbose && ret > 0) || device->verbose > 1) {
        decoder_log_bitbuffer(device, ret > 0 ? 1 : 2, __func__, bits, device->name);
    }
    return ret;
}

int run_lora_demods(list_t *r_devs, uint8_t const *payload,
        unsigned payload_len, unsigned spreading_factor,
        uint32_t bandwidth, unsigned sync_word)
{
    bitbuffer_t bits = {0};
    bits.num_rows = 1;
    // Long payloads spill over into the following rows, see BITBUF_MAX_ROW_BITS.
    if (payload_len > sizeof(bits.bb)) {
        payload_len = sizeof(bits.bb);
    }
    bits.bits_per_row[0] = payload_len * 8;
    memcpy(bits.bb, payload, payload_len);

    int events = 0;
    unsigned next_priority = 0;
    for (unsigned priority = 0; !events && priority < UINT_MAX; priority = next_priority) {
        next_priority = UINT_MAX;
        for (void **iter = r_devs->elems; iter && *iter; ++iter) {
            r_device *r_dev = *iter;
            if (r_dev->priority > priority && r_dev->priority < next_priority) {
                next_priority = r_dev->priority;
            }
            if (r_dev->priority != priority || r_dev->modulation != LORA
                    || (r_dev->lora_spreading_factor
                            && r_dev->lora_spreading_factor != spreading_factor)
                    || (r_dev->lora_bandwidth
                            && r_dev->lora_bandwidth != bandwidth)
                    || (r_dev->lora_sync_word
                            && r_dev->lora_sync_word != sync_word)) {
                continue;
            }
            events += account_lora_event(r_dev, &bits);
        }
    }
    return events;
}

/* handlers */

static void log_handler(log_level_t level, char const *src, char const *msg, void *userdata)
{
    r_cfg_t *cfg = userdata;

    if (cfg->verbosity < (int)level) {
        return;
    }
    /* clang-format off */
    data_t *data = NULL;
    data = data_str(data, "src",    "",     NULL,   src);
    data = data_int(data, "lvl",    "",     NULL,   level);
    data = data_str(data, "msg",    "",     NULL,   msg);
    /* clang-format on */

    // prepend "time" if requested
    if (cfg->report_time != REPORT_TIME_OFF) {
        char time_str[LOCAL_TIME_BUFLEN];
        time_pos_str(cfg, 0, time_str);
        data = data_prepend(data,
                data_str(NULL, "time", "", NULL, time_str));
    }

    for (size_t i = 0; i < cfg->output_handler.len; ++i) { // list might contain NULLs
        data_output_t *output = cfg->output_handler.elems[i];
        if (output && output->log_level >= (int)level) {
            data_output_print(output, data);
        }
    }
    data_free(data);
}

void r_redirect_logging(r_cfg_t *cfg)
{
    r_logger_set_log_handler(log_handler, cfg);
}

/** Pass the data structure to all output handlers. Frees data afterwards. */
void event_occurred_handler(r_cfg_t *cfg, data_t *data)
{
    // prepend "time" if requested
    if (cfg->report_time != REPORT_TIME_OFF) {
        char time_str[LOCAL_TIME_BUFLEN];
        time_pos_str(cfg, 0, time_str);
        data = data_prepend(data,
                data_str(NULL, "time", "", NULL, time_str));
    }

    for (size_t i = 0; i < cfg->output_handler.len; ++i) { // list might contain NULLs
        data_output_t *output = cfg->output_handler.elems[i];
        data_output_print(output, data);
    }
    data_free(data);
}

/// Samples since the start of the package a decoder decoded from.
/// An FSK package can start later than its OOK envelope package, e.g. after a lead-in.
static unsigned package_start_ago(r_cfg_t const *cfg, r_device const *r_dev)
{
    if (r_dev->modulation >= LORA_DEMOD_MIN_VAL) {
        return cfg->demod->lora_start_ago;
    }
    if (r_dev->modulation >= FSK_DEMOD_MIN_VAL) {
        return cfg->demod->fsk_pulse_data.start_ago;
    }
    return cfg->demod->pulse_data.start_ago;
}

/** Pass the data structure to all output handlers. Frees data afterwards. */
void log_device_handler(r_device *r_dev, int level, data_t *data)
{
    r_cfg_t *cfg = r_dev->output_ctx;

    // prepend "time" if requested
    if (cfg->report_time != REPORT_TIME_OFF) {
        char time_str[LOCAL_TIME_BUFLEN];
        time_pos_str(cfg, package_start_ago(cfg, r_dev), time_str);
        data = data_prepend(data,
                data_str(NULL, "time", "", NULL, time_str));
    }

    for (size_t i = 0; i < cfg->output_handler.len; ++i) { // list might contain NULLs
        data_output_t *output = cfg->output_handler.elems[i];
        if (output && output->log_level >= level) {
            data_output_print(output, data);
        }
    }
    data_free(data);
}

#define DEDUP_CACHE_SIZE 64

struct dedup_entry {
    r_device const *r_dev;
    uint64_t hash;
    double time; ///< start of the package in seconds, by the number of samples
};

/// Check if the same decoder had the same message a short time ago.
/// The time starts with the first message, repeats do not extend it.
static int is_repeated_message(r_cfg_t *cfg, r_device const *r_dev, data_t *data)
{
    if (!cfg->dedup_cache) {
        cfg->dedup_cache = calloc(DEDUP_CACHE_SIZE, sizeof(*cfg->dedup_cache));
        if (!cfg->dedup_cache) {
            WARN_CALLOC("is_repeated_message()");
            return 0;
        }
    }
    char *json = data_print_jsons_dup(data);
    if (!json) {
        return 0;
    }
    uint64_t hash = 0xcbf29ce484222325; // FNV-1a
    for (char const *p = json; *p; ++p) {
        hash = (hash ^ (uint8_t)*p) * 0x100000001b3;
    }
    free(json);

    struct dm_state const *demod = cfg->demod;
    double const time            = demod->samp_rate ? ((double)demod->input_pos - package_start_ago(cfg, r_dev)) / demod->samp_rate : 0.0;

    struct dedup_entry *oldest = cfg->dedup_cache;
    for (unsigned i = 0; i < DEDUP_CACHE_SIZE; ++i) {
        struct dedup_entry *entry = &cfg->dedup_cache[i];
        // the time starts again with each input file, and changes with the sample rate
        if (entry->r_dev == r_dev && entry->hash == hash
                && time >= entry->time && time - entry->time < cfg->dedup_time) {
            return 1;
        }
        if (!entry->r_dev || entry->time > time) {
            entry->r_dev = NULL;
            entry->time  = -1.0e9;
        }
        if (entry->time < oldest->time) {
            oldest = entry;
        }
    }
    oldest->r_dev = r_dev;
    oldest->hash  = hash;
    oldest->time  = time;
    return 0;
}

/** Pass the data structure to all output handlers. Frees data afterwards. */
void data_acquired_handler(r_device *r_dev, data_t *data)
{
    r_cfg_t *cfg = r_dev->output_ctx;

#ifndef NDEBUG
    // check for undeclared csv fields
    for (data_t *d = data; d; d = d->next) {
        if (!d->key) {
            continue;
        }
        int found = 0;
        for (char const *const *p = r_dev->fields; *p; ++p) {
            if (!strcmp(d->key, *p)) {
                found = 1;
                break;
            }
        }
        if (!found) {
            fprintf(stderr, "WARNING: Undeclared field \"%s\" in [%u] \"%s\"\n", d->key, r_dev->protocol_num, r_dev->name);
        }
    }
#endif

    if (cfg->dedup_time > 0.0f && is_repeated_message(cfg, r_dev, data)) {
        data_free(data);
        return;
    }

    if (cfg->conversion_mode == CONVERT_SI) {
        for (data_t *d = data; d; d = d->next) {
            // Convert double type fields ending in _F to _C
            if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_F")) {
                d->value.v_dbl = fahrenheit2celsius(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_F", "_C");
                free(d->key);
                d->key = new_label;
                char *pos;
                if (d->format && (pos = strrchr(d->format, 'F'))) {
                    *pos = 'C';
                }
            }
            // Convert double type fields ending in _mi_h to _km_h
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_mi_h")) {
                d->value.v_dbl = mph2kmph(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_mi_h", "_km_h");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "mi/h", "km/h");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _in to _mm
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_in")) {
                d->value.v_dbl = inch2mm(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_in", "_mm");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "in", "mm");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _in_h to _mm_h
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_in_h")) {
                d->value.v_dbl = inch2mm(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_in_h", "_mm_h");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "in/h", "mm/h");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _inHg to _hPa
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_inHg")) {
                d->value.v_dbl = inhg2hpa(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_inHg", "_hPa");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "inHg", "hPa");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _PSI to _kPa
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_PSI")) {
                d->value.v_dbl = psi2kpa(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_PSI", "_kPa");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "PSI", "kPa");
                free(d->format);
                d->format = new_format_label;
            }
        }
    }
    if (cfg->conversion_mode == CONVERT_CUSTOMARY) {
        for (data_t *d = data; d; d = d->next) {
            // Convert double type fields ending in _C to _F
            if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_C")) {
                d->value.v_dbl = celsius2fahrenheit(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_C", "_F");
                free(d->key);
                d->key = new_label;
                char *pos;
                if (d->format && (pos = strrchr(d->format, 'C'))) {
                    *pos = 'F';
                }
            }
            // Convert double type fields ending in _km_h to _mi_h
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_km_h")) {
                d->value.v_dbl = kmph2mph(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_km_h", "_mi_h");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "km/h", "mi/h");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _m_s to _mi_h
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_m_s")) {
                d->value.v_dbl = mps2mph(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_m_s", "_mi_h");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "m/s", "mi/h");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _mm to _in
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_mm")) {
                d->value.v_dbl = mm2inch(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_mm", "_in");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "mm", "in");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _mm_h to _in_h
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_mm_h")) {
                d->value.v_dbl = mm2inch(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_mm_h", "_in_h");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "mm/h", "in/h");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _hPa to _inHg
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_hPa")) {
                d->value.v_dbl = hpa2inhg(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_hPa", "_inHg");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "hPa", "inHg");
                free(d->format);
                d->format = new_format_label;
            }
            // Convert double type fields ending in _kPa to _PSI
            else if ((d->type == DATA_DOUBLE) && str_endswith(d->key, "_kPa")) {
                d->value.v_dbl = kpa2psi(d->value.v_dbl);
                char *new_label = str_replace(d->key, "_kPa", "_PSI");
                free(d->key);
                d->key = new_label;
                char *new_format_label = str_replace(d->format, "kPa", "PSI");
                free(d->format);
                d->format = new_format_label;
            }
        }
    }

    // prepend "description" if requested
    if (cfg->report_description) {
        data = data_prepend(data,
                data_str(NULL, "description", "Description", NULL, r_dev->name));
    }

    // prepend "protocol" if requested
    if (cfg->report_protocol && r_dev->protocol_num) {
        data = data_prepend(data,
                data_int(NULL, "protocol", "Protocol", NULL, r_dev->protocol_num));
    }

    if (cfg->report_meta && cfg->demod->lora_spreading_factor) {
        char coding_rate[4];
        snprintf(coding_rate, sizeof(coding_rate), "4/%u",
                cfg->demod->lora_coding_rate + 4);
        data = data_str(data, "mod",  "Modulation",       NULL,         "LoRa");
        data = data_dbl(data, "freq", "Freq",             "%.1f MHz",   cfg->demod->center_frequency / 1000000.0);
        data = data_int(data, "sf",   "Spreading factor", NULL,         cfg->demod->lora_spreading_factor);
        data = data_dbl(data, "bw",   "Bandwidth",        "%.1f kHz",   cfg->demod->lora_bandwidth / 1000.0);
        data = data_str(data, "cr",   "Coding rate",      NULL,         coding_rate);
        data = data_int(data, "sync", "Sync word",        "0x%02x",     cfg->demod->lora_sync_word);
    }
    else if (cfg->report_meta && cfg->demod->fsk_pulse_data.fsk_f2_est) {
        data = data_str(data, "mod",   "Modulation",  NULL,         "FSK");
        data = data_dbl(data, "freq1", "Freq1",       "%.1f MHz",   cfg->demod->fsk_pulse_data.freq1_hz / 1000000.0);
        data = data_dbl(data, "freq2", "Freq2",       "%.1f MHz",   cfg->demod->fsk_pulse_data.freq2_hz / 1000000.0);
        data = data_dbl(data, "rssi",  "RSSI",        "%.1f dB",    cfg->demod->fsk_pulse_data.rssi_db);
        data = data_dbl(data, "snr",   "SNR",         "%.1f dB",    cfg->demod->fsk_pulse_data.snr_db);
        data = data_dbl(data, "noise", "Noise",       "%.1f dB",    cfg->demod->fsk_pulse_data.noise_db);
    }
    else if (cfg->report_meta) {
        data = data_str(data, "mod",   "Modulation",  NULL,         "ASK");
        data = data_dbl(data, "freq",  "Freq",        "%.1f MHz",   cfg->demod->pulse_data.freq1_hz / 1000000.0);
        data = data_dbl(data, "rssi",  "RSSI",        "%.1f dB",    cfg->demod->pulse_data.rssi_db);
        data = data_dbl(data, "snr",   "SNR",         "%.1f dB",    cfg->demod->pulse_data.snr_db);
        data = data_dbl(data, "noise", "Noise",       "%.1f dB",    cfg->demod->pulse_data.noise_db);
    }

    // prepend "time" if requested
    if (cfg->report_time != REPORT_TIME_OFF) {
        char time_str[LOCAL_TIME_BUFLEN];
        time_pos_str(cfg, package_start_ago(cfg, r_dev), time_str);
        data = data_prepend(data,
                data_str(NULL, "time", "", NULL, time_str));
    }

    // apply all tags
    for (void **iter = cfg->data_tags.elems; iter && *iter; ++iter) {
        data_tag_t *tag = *iter;
        data            = data_tag_apply(tag, data, cfg->in_filename);
    }

    for (size_t i = 0; i < cfg->output_handler.len; ++i) { // list might contain NULLs
        data_output_t *output = cfg->output_handler.elems[i];
        data_output_print(output, data);
    }
    data_free(data);
}

// level 0: report only totals, 1: report successful devices, 2: report active devices, 3: report all
data_t *create_report_data(r_cfg_t *cfg, int level)
{
    list_t *r_devs = &cfg->demod->r_devs;
    list_t dev_data_list = {0};
    list_ensure_size(&dev_data_list, r_devs->len);

    for (void **iter = r_devs->elems; iter && *iter; ++iter) {
        r_device *r_dev = *iter;
        if (level <= 2 && r_dev->decode_events == 0)
            continue;
        if (level <= 1 && r_dev->decode_ok == 0)
            continue;
        if (level <= 0)
            continue;

        /* clang-format off */
        data_t *data = NULL;
        data = data_int(data, "device",       "", NULL, r_dev->protocol_num);
        data = data_str(data, "name",         "", NULL, r_dev->name);
        data = data_int(data, "events",       "", NULL, r_dev->decode_events);
        data = data_int(data, "ok",           "", NULL, r_dev->decode_ok);
        data = data_int(data, "messages",     "", NULL, r_dev->decode_messages);
        /* clang-format on */

        if (r_dev->decode_fails[-DECODE_FAIL_OTHER])
            data = data_int(data, "fail_other",   "", NULL, r_dev->decode_fails[-DECODE_FAIL_OTHER]);
        if (r_dev->decode_fails[-DECODE_ABORT_LENGTH])
            data = data_int(data, "abort_length", "", NULL, r_dev->decode_fails[-DECODE_ABORT_LENGTH]);
        if (r_dev->decode_fails[-DECODE_ABORT_EARLY])
            data = data_int(data, "abort_early",  "", NULL, r_dev->decode_fails[-DECODE_ABORT_EARLY]);
        if (r_dev->decode_fails[-DECODE_FAIL_MIC])
            data = data_int(data, "fail_mic",     "", NULL, r_dev->decode_fails[-DECODE_FAIL_MIC]);
        if (r_dev->decode_fails[-DECODE_FAIL_SANITY])
            data = data_int(data, "fail_sanity",  "", NULL, r_dev->decode_fails[-DECODE_FAIL_SANITY]);

        list_push(&dev_data_list, data);
    }

    /* clang-format off */
    data_t *ndata = NULL;
    ndata = data_int(ndata, "count",          "", NULL, cfg->demod->frames_ook);
    ndata = data_int(ndata, "fsk",            "", NULL, cfg->demod->frames_fsk);
    ndata = data_int(ndata, "events",         "", NULL, cfg->demod->frames_events);
    /* clang-format on */

    char since_str[LOCAL_TIME_BUFLEN];
    format_time_str(since_str, "%Y-%m-%dT%H:%M:%S", cfg->report_time_tz, cfg->demod->frames_since);

    /* clang-format off */
    data_t *data = NULL;
    data = data_int(data, "enabled",        "", NULL, r_devs->len);
    data = data_str(data, "since",          "", NULL, since_str);
    data = data_dat(data, "frames",         "", NULL, ndata);
    data = data_ary(data, "stats",          "", NULL, data_array((int)dev_data_list.len, DATA_DATA, dev_data_list.elems));
    /* clang-format on */

    list_free_elems(&dev_data_list, NULL);
    return data;
}

void flush_report_data(r_cfg_t *cfg)
{
    list_t *r_devs = &cfg->demod->r_devs;

    time(&cfg->demod->frames_since);
    cfg->demod->frames_ook = 0;
    cfg->demod->frames_fsk = 0;
    cfg->demod->frames_events = 0;

    for (void **iter = r_devs->elems; iter && *iter; ++iter) {
        r_device *r_dev = *iter;

        r_dev->decode_events = 0;
        r_dev->decode_ok = 0;
        r_dev->decode_messages = 0;
        r_dev->decode_fails[0] = 0;
        r_dev->decode_fails[1] = 0;
        r_dev->decode_fails[2] = 0;
        r_dev->decode_fails[3] = 0;
        r_dev->decode_fails[4] = 0;
    }
}

/* setup */

static int lvlarg_param(char **param, int default_verb)
{
    if (!param || !*param) {
        return default_verb;
    }
    // parse ", v = %d"
    char *p = *param;
    if (*p != ',') {
        return default_verb;
    }
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != 'v') {
        fprintf(stderr, "Unknown output option \"%s\"\n", *param);
        exit(1);
    }
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '=') {
        fprintf(stderr, "Unknown output option \"%s\"\n", *param);
        exit(1);
    }
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    char *endptr;
    int val = strtol(p, &endptr, 10);
    if (p == endptr) {
        fprintf(stderr, "Invalid output option \"%s\"\n", *param);
        exit(1);
    }
    *param = endptr;
    return val;
}

/// Returns the path @p param by removing leading `,` and `:` from path name.
static char const *param_output_path(char const *param)
{
    if (!param || !*param) {
        return NULL; // No path given
    }
    while (*param == ',') {
        param++; // Skip all leading `,`
    }
    if (*param == ':') {
        param++; // Skip one leading `:`
    }
    if (*param == '-' && param[1] == '\0') {
        return NULL; // STDOUT requested
    }
    return param;
}

void add_json_output(r_cfg_t *cfg, char *param)
{
    int log_level = lvlarg_param(&param, 0);
    list_push(&cfg->output_handler, data_output_json_create(log_level, param_output_path(param)));
}

void add_csv_output(r_cfg_t *cfg, char *param)
{
    int log_level = lvlarg_param(&param, 0);
    list_push(&cfg->output_handler, data_output_csv_create(log_level, param_output_path(param)));
}

void start_outputs(r_cfg_t *cfg, char const *const *well_known)
{
    int num_output_fields;
    char const **output_fields = determine_csv_fields(cfg, well_known, &num_output_fields);

    for (size_t i = 0; i < cfg->output_handler.len; ++i) { // list might contain NULLs
        data_output_t *output = cfg->output_handler.elems[i];
        data_output_start(output, output_fields, num_output_fields);
    }

    free((void *)output_fields);
}

void add_log_output(r_cfg_t *cfg, char *param)
{
    int log_level = lvlarg_param(&param, LOG_TRACE);
    list_push(&cfg->output_handler, data_output_log_create(log_level, param_output_path(param)));
}

void add_kv_output(r_cfg_t *cfg, char *param)
{
    int log_level = lvlarg_param(&param, LOG_TRACE);
    list_push(&cfg->output_handler, data_output_kv_create(log_level, param_output_path(param)));
}

void add_mqtt_output(r_cfg_t *cfg, char *param)
{
    list_push(&cfg->output_handler, data_output_mqtt_create(get_mgr(cfg), param, cfg->dev_query));
}

void add_influx_output(r_cfg_t *cfg, char *param)
{
    list_push(&cfg->output_handler, data_output_influx_create(get_mgr(cfg), param));
}

void add_syslog_output(r_cfg_t *cfg, char *param)
{
    int log_level = lvlarg_param(&param, LOG_WARNING);
    char const *host = "localhost";
    char const *port = "514";
    char const *extra = hostport_param(param, &host, &port);
    if (extra && *extra) {
        print_logf(LOG_FATAL, "Syslog UDP", "Unknown parameters \"%s\"", extra);
    }
    print_logf(LOG_CRITICAL, "Syslog UDP", "Sending datagrams to %s port %s", host, port);

    list_push(&cfg->output_handler, data_output_syslog_create(log_level, host, port));
}

void add_http_output(r_cfg_t *cfg, char *param)
{
    // Note: no log_level, the HTTP-API consumes all log levels.
    char const *host = "0.0.0.0";
    char const *port = "8433";
    char const *extra = hostport_param(param, &host, &port);
    if (extra && *extra) {
        print_logf(LOG_FATAL, "HTTP server", "Unknown parameters \"%s\"", extra);
    }
    print_logf(LOG_CRITICAL, "HTTP server", "Starting HTTP server at %s port %s", host, port);

    list_push(&cfg->output_handler, data_output_http_create(get_mgr(cfg), host, port, cfg));
}

void add_trigger_output(r_cfg_t *cfg, char *param)
{
    // Note: no log_level, we never trigger on logs.
    list_push(&cfg->output_handler, data_output_trigger_create(param_output_path(param)));
}

void add_null_output(r_cfg_t *cfg, char *param)
{
    UNUSED(param);
    list_push(&cfg->output_handler, NULL);
}

void add_rtltcp_output(r_cfg_t *cfg, char *param)
{
    char const *host = "localhost";
    char const *port = "1234";
    char const *extra = hostport_param(param, &host, &port);
    if (extra && *extra) {
        print_logf(LOG_FATAL, "rtl_tcp server", "Unknown parameters \"%s\"", extra);
    }
    print_logf(LOG_CRITICAL, "rtl_tcp server", "Starting rtl_tcp server at %s port %s", host, port);

    list_push(&cfg->raw_handler, raw_output_rtltcp_create(host, port, extra, cfg));
}

void reopen_outputs(struct r_cfg *cfg)
{
    for (size_t i = 0; i < cfg->output_handler.len; ++i) { // list might contain NULLs
        data_output_t *output = cfg->output_handler.elems[i];
        data_output_reopen(output);
    }
}

void add_sr_dumper(r_cfg_t *cfg, char const *spec, int overwrite)
{
    // create channels
    add_dumper(cfg, "U8:LOGIC:logic-1-1", overwrite);
    add_dumper(cfg, "F32:I:analog-1-8-1", overwrite);
    add_dumper(cfg, "F32:Q:analog-1-9-1", overwrite);
    add_dumper(cfg, "F32:AM:analog-1-10-1", overwrite);
    add_dumper(cfg, "F32:FM:analog-1-11-1", overwrite);
    cfg->sr_filename = spec;
    cfg->sr_execopen = overwrite;
}

// Construct a file name if no base filename given
static void generate_dumper_path(r_cfg_t *cfg, file_info_t const *dumper, char *path, unsigned path_size)
{
    char const *datatype = file_info_to_ext(dumper);
    uint32_t freq_hz     = (cfg->frequencies == 0) ? DEFAULT_FREQUENCY : cfg->frequency[0];
    double freq_mhz      = freq_hz / 1000000.0;
    double rate_khz      = cfg->samp_rate / 1000.0;
    for (unsigned cnt = 1;; ++cnt) {
        // TODO: maybe use something like format_time_str(...);
        snprintf(path, path_size, "rec%03u_%gM_%gk.%s", cnt, freq_mhz, rate_khz, datatype);
        if (access(path, F_OK) == -1) {
            break;
        }
    }
}

void reopen_dumpers(struct r_cfg *cfg)
{
#ifndef _WIN32
    for (void **iter = cfg->demod->dumper.elems; iter && *iter; ++iter) {
        file_info_t *dumper = *iter;
        if (dumper->file && (dumper->file != stdout)) {
            // Construct a file name if no base filename given
            char path_tmp[64]       = {0};
            char const *dumper_path = dumper->path;
            if (!dumper->path || !*dumper->path) {
                generate_dumper_path(cfg, dumper, path_tmp, sizeof(path_tmp));
                dumper_path = path_tmp;
            }

            // Get current file inode
            struct stat old_st = {0};
            int ret = fstat(fileno(dumper->file), &old_st);
            if (ret) {
                fprintf(stderr, "Failed to fstat %s (%d)\n", dumper_path, errno);
                exit(1);
            }

            // Get new path inode if available
            struct stat new_st = {0};
            stat(dumper_path, &new_st);
            // ok for stat() to fail, the file might not exist
            if (old_st.st_ino == new_st.st_ino) {
                continue;
            }

            // Reopen the file
            print_logf(LOG_INFO, "Dumper", "Reopening \"%s\"", dumper_path);
            if (dumper->container == FILEFMT_SIGMF) {
                sigmf_t *sigmf =(sigmf_t *)dumper->file_aux;
                sigmf_writer_close(sigmf);
                dumper->file = NULL;
                int r = sigmf_writer_open(sigmf, dumper_path, 0);
                if (r) {
                    fprintf(stderr, "Failed to open %s\n", dumper_path);
                    return;
                }
                dumper->file = sigmf->mtar.stream;
            }
            else {
                fclose(dumper->file);
                dumper->file = fopen(dumper_path, "wb");
            }
            if (!dumper->file) {
                fprintf(stderr, "Failed to open %s\n", dumper_path);
                exit(1);
            }
            if (dumper->format == VCD_LOGIC) {
                pulse_data_print_vcd_header(dumper->file, cfg->samp_rate);
            }
            if (dumper->format == PULSE_OOK) {
                pulse_data_print_pulse_header(dumper->file);
            }
        }
    }
#endif
}

void close_dumpers(struct r_cfg *cfg)
{
    for (void **iter = cfg->demod->dumper.elems; iter && *iter; ++iter) {
        close_dumper(*iter);
    }

    char const *labels[] = {
            "FRAME", // probe1
            "ASK", // probe2
            "FSK", // probe3
            "FSK-classic", // probe4
            "FSK-minmax", // probe5
            "FSK-hysteresis", // probe6
            "FSK-median", // probe7
            "I", // analog8
            "Q", // analog9
            "AM", // analog10
            "FM", // analog11
    };
    if (cfg->sr_filename) {
        write_sigrok(cfg->sr_filename, cfg->samp_rate, 7, 4, labels);
    }
    if (cfg->sr_execopen) {
        open_pulseview(cfg->sr_filename);
    }
}

void add_dumper(r_cfg_t *cfg, char const *spec, int overwrite)
{
    size_t spec_len = strlen(spec);
    if (spec_len >= 3 && !strcmp(&spec[spec_len - 3], ".sr")) {
        add_sr_dumper(cfg, spec, overwrite);
        return;
    }

    file_info_t *dumper = calloc(1, sizeof(*dumper));
    if (!dumper) {
        FATAL_CALLOC("add_dumper()");
    }

    file_info_parse_filename(dumper, spec);

    // Construct a file name if no base filename given
    char path_tmp[64]  = {0};
    if (!dumper->path || !*dumper->path) {
        generate_dumper_path(cfg, dumper, path_tmp, sizeof(path_tmp));
        file_info_parse_filename(dumper, path_tmp); // Note: this leaks path_buf
        dumper->spec = spec; // restore original spec
    }

    // Open the output
    if (dumper->container == FILEFMT_SIGMF) {
        sigmf_t *sigmf = calloc(1, sizeof(*sigmf));
        if (!sigmf) {
            FATAL_CALLOC("add_dumper()");
        }

        char *datatype = strdup(file_info_to_sigmf_type(dumper));
        if (!datatype) {
            WARN_STRDUP("add_dumper()");
        }
        char *recorder = strdup("rtl_433");
        if (!recorder) {
            WARN_STRDUP("add_dumper()");
        }
        char *description = strdup("Sample written by rtl_433");
        if (!description) {
            WARN_STRDUP("add_dumper()");
        }

        struct timeval tv;
        get_time_now(&tv);

        sigmf->datatype           = datatype;
        sigmf->sample_rate        = dumper->sample_rate;
        sigmf->recorder           = recorder;
        sigmf->description        = description;
        sigmf->first_sample_start = 0;
        sigmf->first_frequency    = dumper->center_frequency;
        sigmf->mtime              = tv.tv_sec;
        sigmf->data_len           = 0; // Unknown length

        int r = sigmf_writer_open(sigmf, dumper->path, overwrite);
        if (r) {
            fprintf(stderr, "Failed to open %s\n", dumper->path);
            sigmf_free_items(sigmf);
            free(sigmf);
            free(dumper);
            return;
        }
        dumper->file = sigmf->mtar.stream;
        dumper->file_aux = sigmf;
    }
    else if (strcmp(dumper->path, "-") == 0) { /* Write samples to stdout */
        dumper->file = stdout;
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
    }
    else {
        if (access(dumper->path, F_OK) == 0 && !overwrite) {
            fprintf(stderr, "Output file %s already exists, exiting\n", spec);
            exit(1);
        }
        dumper->file = fopen(dumper->path, "wb");
        if (!dumper->file) {
            fprintf(stderr, "Failed to open %s\n", spec);
            exit(1);
        }
    }
    if (dumper->path == path_tmp) {
        dumper->path = NULL; // don't leak the local string
    }
    if (dumper->format == VCD_LOGIC) {
        pulse_data_print_vcd_header(dumper->file, cfg->samp_rate);
    }
    if (dumper->format == PULSE_OOK) {
        pulse_data_print_pulse_header(dumper->file);
    }
    list_push(&cfg->demod->dumper, dumper);
}

void add_infile(r_cfg_t *cfg, char *in_file)
{
    list_push(&cfg->in_files, in_file);
}

void add_data_tag(struct r_cfg *cfg, char *param)
{
    list_push(&cfg->data_tags, data_tag_create(param, get_mgr(cfg)));
}
