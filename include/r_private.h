/** @file
    Definition of r_private state structure.
*/

#ifndef INCLUDE_R_PRIVATE_H_
#define INCLUDE_R_PRIVATE_H_

#include <stdint.h>
#include <time.h>
#include "list.h"
#include "baseband.h"
#include "pulse_detect.h"
#include "pulse_detect_fsk.h"
#include "fileformat.h"
#include "samp_grab.h"
#include "am_analyze.h"
#include "rtl_433.h"
#include "compat_time.h"
#include "lora.h"
#include "lora_fm.h"
#include "psk_demod.h"
#include "signal_filter.h"

/// Minimum detection level in dB if not set with an option.
#define DEFAULT_MIN_LEVEL -12.1442f

/// Signals to remember as decoded.
#define DECODED_SIGNALS 16

/// Samples to filter at once.
#define FILTERED_SAMPLES 4096

/// Pulse detection of a stream of samples.
typedef struct {
    pulse_detect_t *pulse_detect;
    pulse_detect_fsk_t pulse_detect_fsk[FSK_PULSE_DETECTOR_COUNT];
    pulse_data_t pulse_data;
    pulse_data_t fsk_pulse_data;
    pulse_data_t fsk_pulse_data_all[FSK_PULSE_DETECTOR_COUNT];
    unsigned fsk_ready;
    int fsk_rejected;
} detect_state_t;

struct dm_state {
    float auto_level;
    float squelch_offset;
    float level_limit;
    float noise_level;
    float min_level_auto;
    float min_level;
    float min_snr;
    float fm_low_pass;
    int use_mag_est;
    int detect_verbosity;

    int16_t am_buf[MAXIMAL_BUF_LENGTH];  // AM demodulated signal (for OOK decoding)
    union {
        // These buffers aren't used at the same time, so let's use a union to save some memory
        int16_t fm[MAXIMAL_BUF_LENGTH];  // FM demodulated signal (for FSK decoding)
        uint16_t temp[MAXIMAL_BUF_LENGTH];  // Temporary buffer (to be optimized out..)
    } buf;
    uint8_t u8_buf[MAXIMAL_BUF_LENGTH]; // format conversion buffer
    float f32_buf[MAXIMAL_BUF_LENGTH]; // format conversion buffer
    int sample_size; // CU8: 2, CS16: 4
    pulse_detect_t *pulse_detect;
    pulse_detect_fsk_t pulse_detect_fsk[FSK_PULSE_DETECTOR_COUNT];
    lora_fm_demod_t *lora_fm_demod;
    int16_t lora_fm_history[512]; // discriminator pre-roll across input blocks
    size_t lora_fm_history_count;
    uint64_t lora_fm_history_end;
    unsigned lora_fm_tail; // discriminator samples still to pass after a segment
    unsigned lora_fm_segment; // 0: none, 1: started, no samples yet, 2: active
    filter_state_t lowpass_filter_state;
    demodfm_state_t demod_FM_state;
    int enable_FM_demod;
    int run_fm;        ///< FM samples are used for this buffer
    unsigned fm_start; ///< first FM sample of the buffer that is demodulated
    psk_demod_t *psk_demod; // only allocated if there are PSK decoders
    pulse_data_t psk_pulse_data;
    signal_filter_t *signal_filter; ///< filters signals that did not decode, NULL if disabled
    int no_retry;                   ///< don't filter and try again
    int is_filtered;                ///< a filtered signal is processed
    int filtered_min_level;         ///< minimum magnitude of filtered signals
    pulse_detect_t *filtered_pulse_detect;
    int16_t filtered_am[FILTERED_SAMPLES];
    int16_t filtered_fm[FILTERED_SAMPLES];
    detect_state_t detect_state;                 ///< pulse detection to continue after a filtered signal
    uint64_t decoded_start[DECODED_SIGNALS];     ///< positions of the last decoded signals
    uint64_t decoded_end[DECODED_SIGNALS];
    unsigned decoded_count;
    samp_grab_t *samp_grab;
    am_analyze_t *am_analyze;
    int analyze_pulses;
    file_info_t load_info;
    list_t dumper;

    /* Protocol states */
    list_t r_devs;

    pulse_data_t    pulse_data;
    pulse_data_t    fsk_pulse_data; ///< FSK pulse data of the current package as given to the decoders
    pulse_data_t    fsk_pulse_data_all[FSK_PULSE_DETECTOR_COUNT]; ///< FSK pulse data of each detector
    unsigned        fsk_ready;    ///< Bitmask of detectors with a complete current FSK package
    int             fsk_rejected; ///< Current FSK package did not decode, auto mode keeps the OOK package
    unsigned        lora_start_ago;        ///< Start of the LoRa packet being dispatched, in samples ago.
    unsigned        lora_spreading_factor; ///< SF of the LoRa packet being dispatched.
    uint32_t        lora_bandwidth;        ///< Bandwidth of the LoRa packet being dispatched.
    unsigned        lora_coding_rate;      ///< Coding-rate suffix: 1 means 4/5, 4 means 4/8.
    unsigned        lora_sync_word;        ///< Sync word of the LoRa packet being dispatched.
    uint64_t input_pos;
    unsigned frame_event_count;
    int frame_quality;
    unsigned frame_start_ago;
    unsigned frame_end_ago;
    struct timeval now;
    float sample_file_pos;

    /* parameters copied in for each frame  */
    uint32_t center_frequency;
    uint32_t samp_rate;
    int fsk_pulse_detect_mode;
    int grab_mode; ///< Signal grabber mode: 0=off, 1=all, 2=unknown, 3=known, 4=undecoded
    int raw_mode; ///< Raw pulses printing mode: 0=off, 1=all, 2=unknown, 3=known
    int verbosity; ///< 0=normal, 1=verbose, 2=verbose decoders, 3=debug decoders, 4=trace decoding.
    int report_noise;
    list_t *raw_handler;

    /* global stats */
    time_t running_since;          ///< program start time statistic
    unsigned total_frames_count;   ///< total frames recieved statistic
    unsigned total_frames_squelch; ///< total frames with noise only statistic
    unsigned total_frames_ook;     ///< total frames with ook demod statistic
    unsigned total_frames_fsk;     ///< total frames with fsk demod statistic
    unsigned total_frames_events;  ///< total frames with decoder events statistic

    /* per report interval stats */
    time_t frames_since;    ///< time at start of report interval statistic
    unsigned frames_ook;    ///< counter of ook demods for report interval statistic
    unsigned frames_fsk;    ///< counter of fsk demods for report interval statistic
    unsigned frames_events; ///< counter of decoder events for report interval statistic
};

#endif /* INCLUDE_R_PRIVATE_H_ */
