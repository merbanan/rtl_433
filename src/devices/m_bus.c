/** @file
    Wireless M-Bus (EN 13757-4).

   Copyright (C) 2018 Tommy Vestermark

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.
*/
/**
Wireless M-Bus (EN 13757-4).

Implements the Physical layer (RF receiver) and Data Link layer of the
Wireless M-Bus protocol. Will return a data string (including the CI byte)
for further processing by an Application layer (outside this program).
*/
#include "decoder.h"
#include <math.h>

#define BLOCK1A_SIZE 12     // Size of Block 1, format A
#define BLOCK1B_SIZE 10     // Size of Block 1, format B
#define BLOCK2B_SIZE 118    // Maximum size of Block 2, format B
#define BLOCK1_2B_SIZE 128

// Convert two BCD encoded nibbles to an integer
static unsigned bcd2int(uint8_t bcd)
{
    return 10 * (bcd >> 4) + (bcd & 0xf);
}

// Mapping from 6 bits to 4 bits. "3of6" coding used for Mode T
static uint8_t m_bus_decode_3of6(uint8_t byte)
{
    uint8_t out = 0xF0; // Error
    //fprintf(stderr,"Decode %0d\n", byte);
    switch(byte) {
        case 22:    out = 0x00;  break;  // 0x16
        case 13:    out = 0x01;  break;  // 0x0D
        case 14:    out = 0x02;  break;  // 0x0E
        case 11:    out = 0x03;  break;  // 0x0B
        case 28:    out = 0x04;  break;  // 0x1C
        case 25:    out = 0x05;  break;  // 0x19
        case 26:    out = 0x06;  break;  // 0x1A
        case 19:    out = 0x07;  break;  // 0x13
        case 44:    out = 0x08;  break;  // 0x2C
        case 37:    out = 0x09;  break;  // 0x25
        case 38:    out = 0x0A;  break;  // 0x26
        case 35:    out = 0x0B;  break;  // 0x23
        case 52:    out = 0x0C;  break;  // 0x34
        case 49:    out = 0x0D;  break;  // 0x31
        case 50:    out = 0x0E;  break;  // 0x32
        case 41:    out = 0x0F;  break;  // 0x29
        default:    break;  // Error
    }
    return out;
}

// Decode input 6 bit nibbles to output 4 bit nibbles (packed in bytes). "3of6" coding used for Mode T
// Bad data must be handled with second layer CRC
static int m_bus_decode_3of6_buffer(uint8_t const *bits, unsigned bit_offset, uint8_t* output, unsigned num_bytes)
{
    int successful_contiguous_bytes = -1;
    for (unsigned n=0; n<num_bytes; ++n) {
        uint8_t nibble_h = m_bus_decode_3of6(bitrow_get_byte(bits, n*12+bit_offset) >> 2);
        uint8_t nibble_l = m_bus_decode_3of6(bitrow_get_byte(bits, n*12+bit_offset+6) >> 2);
        if (nibble_h > 0xf || nibble_l > 0xf) {
            // return -1;  // fail at first 3of6 decoding error
            nibble_l &= 0x0F;  // assume logical 0 nibble if 3of6 decoding error, let CRC fail decoding if necessary
            if (successful_contiguous_bytes < 0) successful_contiguous_bytes = n;  // return count found until the first error
        }
        output[n] = (nibble_h << 4) | nibble_l;
    }
    if (successful_contiguous_bytes < 0) successful_contiguous_bytes = num_bytes;  // if all data decoded successfully
    return successful_contiguous_bytes;
}

// Validate CRC
static int m_bus_crc_valid(r_device *decoder, const uint8_t *bytes, unsigned crc_offset)
{
    static const uint16_t CRC_POLY = 0x3D65;
    uint16_t crc_calc = ~crc16(bytes, crc_offset, CRC_POLY, 0);
    uint16_t crc_read = (((uint16_t)bytes[crc_offset] << 8) | bytes[crc_offset+1]);
    if (crc_calc != crc_read) {
        decoder_logf(decoder, 1, __func__, "M-Bus: CRC error: Calculated 0x%X, Read: 0x%X", (unsigned)crc_calc, (unsigned)crc_read);
        return 0;
    }
    return 1;
}

// Decode two bytes into three letters of five bits
static void m_bus_manuf_decode(uint16_t m_field, char *three_letter_code)
{
    three_letter_code[0] = (m_field >> 10 & 0x1F) + 0x40;
    three_letter_code[1] = (m_field >> 5 & 0x1F) + 0x40;
    three_letter_code[2] = (m_field & 0x1F) + 0x40;
    three_letter_code[3] = 0;
}

// Decode device type string
static char const *m_bus_device_type_str(uint8_t devType)
{
    char const *str = "";
    switch(devType) {
        case 0x00:  str = "Other";  break;
        case 0x01:  str = "Oil";  break;
        case 0x02:  str = "Electricity";  break;
        case 0x03:  str = "Gas";  break;
        case 0x04:  str = "Heat";  break;
        case 0x05:  str = "Steam";  break;
        case 0x06:  str = "Warm Water";  break;
        case 0x07:  str = "Water";  break;
        case 0x08:  str = "Heat Cost Allocator";  break;
        case 0x09:  str = "Compressed Air";  break;
        case 0x0A:
        case 0x0B:  str = "Cooling load meter";  break;
        case 0x0C:  str = "Heat";  break;
        case 0x0D:  str = "Heat/Cooling load meter";  break;
        case 0x0E:  str = "Bus/System component";  break;
        case 0x0F:  str = "Unknown";  break;
        case 0x15:  str = "Hot Water";  break;
        case 0x16:  str = "Cold Water";  break;
        case 0x17:  str = "Hot/Cold Water meter";  break;
        case 0x18:  str = "Pressure";  break;
        case 0x19:  str = "A/D Converter";  break;
        case 0x1A:  str = "Smoke detector"; break;
        case 0x1B:  str = "Room sensor"; break;
        case 0x1C:  str = "Gas detector"; break;
        case 0x20:  str = "Breaker (electricity)"; break;
        case 0x21:  str = "Valve (gas or water)"; break;
        case 0x28:  str = "Waste water meter"; break;
        case 0x29:  str = "Garbage"; break;
        case 0x2A:  str = "Carbon dioxide"; break;
        case 0x25:  str = "Customer unit (display device)";break;
        case 0x31:  str = "Communication controller";break;
        case 0x32:  str = "Unidirectional repeater";break;
        case 0x33:  str = "Bidirectional repeater";break;
        case 0x36:  str = "Radio converter (system side)";break;
        case 0x37:  str = "Radio converter (meter side)";break;
        default:    break;  // Unknown
    }
    return str;
}

// Data structure for application layer
typedef struct {
    uint8_t     CI;         // Control info
    uint8_t     AC;         // Access number
    uint8_t     ST;
    uint16_t    CW;         // Configuration word
    unsigned    pl_offset;  // Payload offset
    /* Extended Link Layer (EN 13757-4), when the frame has one: this
       wraps the actual Transport/Application Layer CI above, which is
       parsed from just after it once found not to be encrypted. */
    uint8_t     ell_ci;
    uint8_t     ell_cc;
    uint8_t     ell_acc;
    uint8_t     ell_sec_mode;
    /* KNX */
    uint8_t     knx_ctrl;
    uint16_t    src;
    uint16_t    dst;
    uint8_t     l_npci;
    uint8_t     tpci;
    uint8_t     apci;
    /* Q-walk_by */
    int         qds_walk_by; // QDS walk_by DRH found
} m_bus_block2_t;

// Data structure for block 1
typedef struct {
    uint8_t     L;        // Length
    uint8_t     C;        // Control
    char        M_str[4]; // Manufacturer (encoded as 2 bytes)
    uint32_t    A_ID;     // Address, ID
    uint8_t     A_Version;    // Address, Version
    uint8_t     A_DevType;    // Address, Device Type
    uint16_t    CRC;      // Optional (Only for Format A)
    m_bus_block2_t block2;
    int         knx_mode;
    uint8_t     knx_sn[6];
} m_bus_block1_t;

typedef struct {
    unsigned    length;
    uint8_t     data[512];
} m_bus_data_t;

static float const humidity_factor[2] = { 0.1f, 1.0f };

static char const *oms_hum[4][4] = {
{"humidity","average_humidity_1h","average_humidity_24h","error_04", },
{"maximum_humidity_1h","maximum_humidity_24h","error_13","error_14",},
{"minimum_humidity_1h","minimum_humidity_24h","error_23","error_24",},
{"error_31","error_32","error_33","error_34",}
};

static char const *oms_hum_el[4][4] = {
{"Humidity","Average Humidity 1h","Average Humidity 24h","Error [0][4]", },
{"Maximum Humidity 1h","Maximum Humidity 24h","Error [1][3]","Error [1][4]",},
{"Minimum Humidity 1h","Minimum Humidity 24h","Error [2][3]","Error [2][4]",},
{"Error 31","Error 32","Error 33","Error 34",}
};

static char const *history_hours[4] = {
        "1h", "24h", "err[2]", "err[3]",
};

static char const *history_months[12][2] = {
        {"m1", "of month -1"},
        {"m2", "of month -2"},
        {"m3", "of month -3"},
        {"m4", "of month -4"},
        {"m5", "of month -5"},
        {"m6", "of month -6"},
        {"m7", "of month -7"},
        {"m8", "of month -8"},
        {"m9", "of month -9"},
        {"m10", "of month -10"},
        {"m11", "of month -11"},
        {"m12", "of month -12"},
};

static char const *value_types_tab[4][2] = {
        {"inst", ""},
        {"max", "Max"},
        {"min", "Min"},
        {"err", "Err"},
};

enum UnitType {
    kEnergy_Wh = 0,
    kEnergy_J,
    kVolume,
    kMass,
    kPower_W,
    kPower_Jh,
    kVolumeFlow_h,
    kVolumeFlow_min,
    kVolumeFlow_s,
    kMassFlow,
    kTemperatureFlow,
    kTemperatureReturn,
    kTemperatureDiff,
    kTemperatureExtern,
    kPressure,
    kTimeDate,
    kDate,
    kHca,
    kOnTimeSec,
    kOnTimeMin,
    kOnTimeHours,
    kOnTimeDays,
    kOperTimeSec,
    kOperTimeMin,
    kOperTimeHours,
    kOperTimeDays,
};

static char const *unit_names[][3] = {
        /* 0 */ {"energy_wh", "Energy", "Wh"},
        /* 1 */ {"energy_j", "Energy", "J"},
        /* 2 */ {"volume", "Volume", "m3"},
        /* 3 */ {"mass", "Mass", "kg"},
        /* 4 */ {"power_w", "Power", "W"},
        /* 5 */ {"power_jh", "Power", "J/h"},
        /* 6 */ {"volume_flow_h", "Volume flow", "m3/h"},
        /* 7 */ {"volume_flow_min", "Volume flow", "m3/min"},
        /* 8 */ {"volume_flow_s", "Volume flow", "l/s"},
        /* 9 */ {"mass_flow", "Mass flow", "kg/h"},
        /*10 */ {"temperature_flow", "Flow temperature", "C"},
        /*11 */ {"temperature_return", "Return temperature", "C"},
        /*12 */ {"temperature_diff", "Temperature diff", "K"},
        /*13 */ {"temperature_ext", "Temperature extern", "C"},
        /*14 */ {"pressure", "Pressure", "bar"},
        /*15 */ {"timedate", "TimeDate", ""},
        /*16 */ {"date", "Date", ""},
        /*17 */ {"hca", "HCA", ""},
        /*18 */ {"ontime_s", "OnTime", "s"},
        /*19 */ {"ontime_m", "OnTime", "min"},
        /*20 */ {"ontime_h", "OnTime", "hours"},
        /*21 */ {"ontime_d", "OnTime", "days"},
        /*22 */ {"opertime_s", "OperTime", "s"},
        /*23 */ {"opertime_m", "OperTime", "min"},
        /*24 */ {"opertime_h", "OperTime", "hours"},
        /*25 */ {"opertime_d", "OperTime", "days"},
};

// exponent                    -3     -2    -1    0  1   2    3     4
// index                        0      1     2    3  4   5    6     7
static double const pow10_table[8] = { 0.001, 0.01, 0.1, 1, 10, 100, 1000, 10000 };

// Note: this should process and vif_combinable from a table
static data_t *append_str(data_t *data, enum UnitType unit_type, uint8_t value_type, uint8_t sn,
    char const *key_extra, char const *pretty_extra, char const *value)
{
    char key[100] = {0};
    char pretty[100] = {0};

    value_type &= 0x3;

    if (!key_extra || !*key_extra) {
        snprintf(key, sizeof(key), "%s_%s_%d", value_types_tab[value_type][0], unit_names[unit_type][0], sn);
    } else {
        snprintf(key, sizeof(key), "%s_%s_%s_%d", value_types_tab[value_type][0], unit_names[unit_type][0], key_extra, sn);
    }

    if (!pretty_extra || !*pretty_extra) {
        snprintf(pretty, sizeof(pretty), "%s %s[%d]", value_types_tab[value_type][1], unit_names[unit_type][1], sn);
    } else {
        snprintf(pretty, sizeof(pretty), "%s %s %s", value_types_tab[value_type][1], unit_names[unit_type][1], pretty_extra);
    }

    return data_str(data, key, pretty, NULL, value);

}

// key_extra and pretty_extra args only used for history_months and history_hours.
// Note: this should process and vif_combinable from a table
static data_t *append_val(data_t *data, enum UnitType unit_type, uint8_t value_type, uint8_t sn,
    char const *key_extra, char const *pretty_extra, int64_t val, int exp)
{
    char const *prefix = "";
    char buffer_val[256] = {0};

    if (exp < -6) {
        exp += 6;
        prefix = "u";
    } else if (exp < -3) {
        exp += 3;
        prefix = "m";
    } else if (exp <= 0) {
        prefix = "";
    } else if (exp <= 3) {
        exp -= 3;
        prefix = "k";
    } else if (exp <= 6) {
        exp -= 6;
        prefix = "M";
    } else if (exp <= 9) {
        exp -= 9;
        prefix = "G";
    }
    // adapt for table index
    exp += 3;
    if (exp < 0 || exp > 7) {
        fprintf(stderr, "M-Bus: Program error, exp (%d) is out of bounds", exp);
        return data;
    }
    double fvalue = val * pow10_table[exp];

    snprintf(buffer_val, sizeof(buffer_val), "%.3f %s%s", fvalue, prefix, unit_names[unit_type][2]);

    return append_str(data, unit_type, value_type, sn, key_extra, pretty_extra, buffer_val);
}

// output_size requirement is 18 bytes including terminating nul.
static size_t m_bus_tm_decode(const uint8_t *data, size_t data_size, char *output, size_t output_size)
{
    size_t out_len = 0;

    if (output == NULL) {
        return 0;
    }

    switch(data_size) {
        case 6:                // Type I = Compound CP48: Date and Time
            if ((data[1] & 0x80) != 0) { // Time valid ?
                out_len = snprintf(output, output_size, "invalid");
                break;
            }

            out_len = snprintf(output, output_size, "%02d-%02d-%02dT%02d:%02d:%02d",
                ((data[3] & 0xE0) >> 5) | ((data[4] & 0xF0) >> 1),
                data[4] & 0x0F,
                data[3] & 0x1F,
                data[2] & 0x1F,
                data[1] & 0x3F,
                data[0] & 0x3F
            );
            // (data[0] & 0x40) ? 1 : 0;  // day saving time
            break;
        case 4:           // Type F = Compound CP32: Date and Time
            if ((data[0] & 0x80) != 0) {    // Time valid ?
                out_len = snprintf(output, output_size, "invalid");
                break;
            }
            out_len = snprintf(output, output_size, "%02d-%02d-%02dT%02d:%02d:00",
                ((data[2] & 0xE0) >> 5) | ((data[3] & 0xF0) >> 1), // year
                data[3] & 0x0F, // mon
                data[2] & 0x1F, // mday
                data[1] & 0x1F, // hour
                data[0] & 0x3F // sec
            );
            // (data[1] & 0x80) ? 1 : 0;  // day saving time
            break;
        case 2:           // Type G: Compound CP16: Date
            if ((data[1] & 0x0F) > 12) { // Date valid ?
                out_len = snprintf(output, output_size, "invalid");
                break;
            }
            out_len = snprintf(output, output_size, "%02d-%02d-%02d",
                ((data[0] & 0xE0) >> 5) | ((data[1] & 0xF0) >> 1), // year
                data[1] & 0x0F, // mon
                data[0] & 0x1F  // mday
            );
            break;
        default:
            out_len = snprintf(output, output_size, "unknown");
            break;
    }
    return out_len;
}

/**
 * @brief decode value from the data stream
 *
 * @param b             data stream
 * @param dif_coding    type/size of value
 * @param out_value     pointer where value will be stored
 * @return size_t       number of consumed bytes. -1 if error or unknown coding
 */
static int m_bus_decode_val(const uint8_t *b, uint8_t dif_coding, int64_t *out_value)
{
    uint64_t val = 0;
    *out_value = 0;

    switch (dif_coding) {
        case 15: // special function
            return -1;
        case 14: // 12 digit BCD
            for (int i=5; i >= 0;--i) {
                *out_value = (*out_value * 10) + (b[i] >> 4);
                *out_value = (*out_value * 10) + (b[i] & 0xF);
            }
            return 6;
        case 13: // variable len
            // consume given bytes to skip ahead
            // LVAR = 00h .. BFh : ASCII string with LVAR characters
            if (b[0] <= 0xbf) {
                return b[0] + 1;
            }
            // LVAR = C0h .. CFh : positive BCD number with (LVAR - C0h) * 2 digits
            if (b[0] <= 0xcf) {
                return (b[0] - 0xc0) * 2;
            }
            // LVAR = D0h .. DFH : negative BCD number with (LVAR - D0h) * 2 digits
            if (b[0] <= 0xdf) {
                return (b[0] - 0xd0) * 2;
            }
            // LVAR = E0h .. EFh : binary number with (LVAR - E0h) bytes
            if (b[0] <= 0xef) {
                return b[0] - 0xe0;
            }
            // LVAR = F0h .. FAh : floating point number with (LVAR - F0h) bytes [to be defined]
            if (b[0] <= 0xfa) {
                return b[0] - 0xf0;
            }
            // LVAR = FBh .. FFh : Reserved
            return -1;
        case 12: // 8 digit BCD
            for (int i=3; i >= 0;--i) {
                *out_value = (*out_value * 10) + (b[i] >> 4);
                *out_value = (*out_value * 10) + (b[i] & 0xF);
            }
            return 4;
        case 11: // 6 digit BCD
            for (int i=2; i >= 0;--i) {
                *out_value = (*out_value * 10) + (b[i] >> 4);
                *out_value = (*out_value * 10) + (b[i] & 0xF);
            }
            return 3;
        case 10: // 4 digit BCD
            for (int i=1; i >= 0;--i) {
                *out_value = (*out_value * 10) + (b[i] >> 4);
                *out_value = (*out_value * 10) + (b[i] & 0xF);
            }
            return 2;
        case 9: // 2 digit BCD
            *out_value = (b[0] >> 4) * 10;
            *out_value += b[0] & 0xF;
            return 1;
        case 8: // Selection for Readout
            return -1;
        case 7: // 64bit
            for (int i=7; i >= 0;--i) {
                *out_value = (*out_value << 8) | b[i];
            }
            return 8;
        case 6: // 48bit
            if (b[5] & 0x80) {
                val = 0xFFFFFF;
            }
            for (int i=5; i >= 0;--i) {
                val = (val << 8) | b[i];
            }
            *out_value = (int64_t)val;
            return 6;
        case 5: { // 32bit float, IEEE-754 single precision, little-endian
            uint32_t bits = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
            float f;
            memcpy(&f, &bits, sizeof(f));
            // Same convention as every other coding here: out_value carries
            // the raw numeric magnitude, and the caller's VIF-derived
            // exponent scales it from there -- so round to the nearest
            // integer rather than trying to guess/cancel that scale here.
            *out_value = (int64_t)llround((double)f);
            return 4;
        }
        case 4: // 32bit
            *out_value = (int32_t)(b[3] << 24 | b[2] << 16 | b[1] << 8 | b[0]);
            return 4;
        case 3: // 24bit
            if (b[2] & 0x80) {
                val = 0xFFFFFFFFFF;
            }
            val = (val << 8) | b[2];
            val = (val << 8) | b[1];
            val = (val << 8) | b[0];
            *out_value = (int64_t)val;
            return 3;
        case 2: // 16bit
            *out_value = (int16_t)(b[1] << 8 |  b[0]);
            return 2;
        case 1: // 8bit
            *out_value = (int8_t)b[0];
            return 1;
        case 0: // no data
            return 0;
        default:
            break;
    }
    return -1;
}

/**
 * @brief decode wireless mbus records
 *
 * @param[in,out] inout_data    pointer to output data for decoded records
 * @param b             input buffer with records
 * @param dif_coding    Data Information - Length and coding of data (2=16bit,4=32bit, etc)
 * @param vif_linear    Value Information Field
 * @param vif_uam       Value Information Field - unit type + multiplier
 * @param vif_combinable    Value Information Field - combinable extension
 * @param dif_sn        Data Information Field - storage number
 * @param dif_ff        Data Information Field - function field (00b    Instantaneous value
 *                                                               01b    Maximum value
 *                                                               10b    Minimum value
 *                                                               11b    Value during error state)
 * @param dif_su        Data Information Field -
 * @return int
 */
static int m_bus_decode_records(data_t **inout_data, const uint8_t *b, uint8_t dif_coding, uint8_t vif_linear, uint8_t vif_uam, uint8_t vif_combinable, uint8_t dif_sn, uint8_t dif_ff, uint8_t dif_su)
{
    data_t *data = *inout_data;
    int ret = 0;
    int state;
    int64_t val = 0;

    ret = m_bus_decode_val(b, dif_coding, &val);

    // for reverse engineering
    // fprintf(stderr, "**decoding dif_coding=%d, vif=0x%02x, vif_uam=0x%02x, dif_ff=%d, dif_sn=%d, dif_su=%d, b[3]=0x%02X, b[2]=0x%02X,b[1]=0x%02X, b[0]=0x%02X, val=%lld**\n",
    //                  dif_coding, vif_linear, vif_uam, dif_ff, dif_sn, dif_su, b[3], b[2], b[1], b[0], val);

    switch (vif_linear) {
        case 0:
            if ((vif_uam&0xF8) == 0) {
                // E000 0nnn Energy 10^nnn-3 Wh  0.001Wh to 10000Wh
                data = append_val(data, kEnergy_Wh, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x7));
            } else if ((vif_uam&0xF8) == 0x08) {
                // E000 1nnn    Energy  10^nnn-3 J 0.001kJ to 10000kJ
                data = append_val(data, kEnergy_J, dif_ff, dif_sn, "", "", val, vif_uam&0x7);
            } else if ((vif_uam&0xF8) == 0x10) {
                // E001 0nnn    Volume  10^nnn-6 m3  0.001l to 10000l

                if (dif_sn < 8) {
                    data = append_val(data, kVolume, dif_ff, dif_sn, "", "", val, -6 + (vif_uam&0x7));
                } else if (dif_sn <= 19) {
                    dif_sn -= 8;
                    data = append_val(data, kVolume, dif_ff, dif_sn,
                        history_months[dif_sn][0], history_months[dif_sn][1], val, -6 + (vif_uam&0x7));
                }

            } else if ((vif_uam&0xF8) == 0x18) {
                // E001 1nnn    Mass    10^nnn-3 kg  0.001kg to 10000kg
                data = append_val(data, kEnergy_J, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x7));
            } else if ((vif_uam&0xFC) == 0x20) {
                /* E010 00nn    On Time nn = 00 seconds
                                        nn = 01 minutes
                                        nn = 10 hours
                                        nn = 11 days */
                switch (vif_uam&3) {
                    case 0: data = append_val(data, kOnTimeSec, dif_ff, dif_sn, "", "", val, 0); break;
                    case 1: data = append_val(data, kOnTimeMin, dif_ff, dif_sn, "", "", val, 0); break;
                    case 2: data = append_val(data, kOnTimeHours, dif_ff, dif_sn, "", "", val, 0); break;
                    case 3: data = append_val(data, kOnTimeDays, dif_ff, dif_sn, "", "", val, 0); break;
                    default: break;
                }
            } else if ((vif_uam&0xFC) == 0x24) {
                // E010 01nn    Operating Time  coded like OnTime
                switch (vif_uam&3) {
                    case 0: data = append_val(data, kOperTimeSec, dif_ff, dif_sn, "", "", val, 0); break;
                    case 1: data = append_val(data, kOperTimeMin, dif_ff, dif_sn, "", "", val, 0); break;
                    case 2: data = append_val(data, kOperTimeHours, dif_ff, dif_sn, "", "", val, 0); break;
                    case 3: data = append_val(data, kOperTimeDays, dif_ff, dif_sn, "", "", val, 0); break;
                    default: break;
                }
            } else if ((vif_uam&0xF8) == 0x28) {
                // E010 1nnn    Power  10n^nn-3 W    0.001W to 10000W
                data = append_val(data, kPower_W, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x7));
            } else if ((vif_uam&0xF8) == 0x30) {
                // E011 0nnn    Power   10^nnn J/h   0.001kJ/h to 10000kJ/h
                data = append_val(data, kPower_Jh, dif_ff, dif_sn, "", "", val, vif_uam&0x7);
            } else if ((vif_uam&0xF8) == 0x38) {
                // E011 1nnn    Volume Flow 10^nnn-6 m3/h   0.001l/h to 10000l/h
                data = append_val(data, kVolumeFlow_h, dif_ff, dif_sn, "", "", val, -6 + (vif_uam&0x7));
            } else if ((vif_uam&0xF8) == 0x40) {
                // E100 0nnn    Volume Flow ext.    10^nnn-7 m3/min  0.0001l/min to 1000l/min
                data = append_val(data, kVolumeFlow_min, dif_ff, dif_sn, "", "", val, -7 + (vif_uam&0x7));
            } else if ((vif_uam&0xF8) == 0x48) {
                // E100 1nnn    Volume Flow ext.   10^nnn-9 m³/s    0.001ml/s to 10000ml/s
                // in litres so exp -3
                data = append_val(data, kVolumeFlow_s, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x7));
            } else if ((vif_uam&0xF8) == 0x50) {
                // E101 0nnn    Mass flow   10^nnn-3 kg/h    0.001kg/h to 10000kg/h
                data = append_val(data, kMassFlow, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x7));
            } else if ((vif_uam&0xFC) == 0x58) {
                // E101 10nn    Flow Temperature 10^nn-3 °C 0.001°C to 1°C
                data = append_val(data, kTemperatureFlow, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x3));
            } else if ((vif_uam&0xFC) == 0x5C) {
                // E101 11nn    Return Temperature 10^nn-3 °C    0.001°C to 1°C
                data = append_val(data, kTemperatureReturn, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x3));
            } else if ((vif_uam&0xFC) == 0x60) {
                // E110 00nn    Temperature Difference  10^nn-3 K    1mK to 1000mK
                data = append_val(data, kTemperatureDiff, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x3));
            } else if ((vif_uam&0xFC) == 0x64) {
                // E110 01nn    External temperature    10^nn-3 ° C 0.001 ° C to 1 ° C
                data = append_val(data, kTemperatureExtern, dif_ff, dif_sn, "", history_hours[dif_sn&0x3], val, -3 + (vif_uam&0x3));
            } else if ((vif_uam&0xFC) == 0x68) {
                // E110 10nn    Pressure    10^nn-3 bar 1mbar to 1000mbar
                data = append_val(data, kPressure, dif_ff, dif_sn, "", "", val, -3 + (vif_uam&0x3));
            } else if ((vif_uam&0xFE) == 0x6C) {
                // E110 110n    Time Point  n = 0 date, n = 1 time & date
                char buff_time[18] = {0};

                if (vif_uam&1) {
                    if (m_bus_tm_decode(b, dif_coding, buff_time, sizeof(buff_time))) {
                        // 0x39 combinable vif (StartDateTimeOfAB)
                        if (vif_combinable == 0x39) {
                            data = append_str(data, kTimeDate, dif_ff, dif_sn, "start", "Start", buff_time);
                        } else {
                            data = append_str(data, kTimeDate, dif_ff, dif_sn, "", "", buff_time);
                        }
                    }
                } else {
                    if (m_bus_tm_decode(b, dif_coding, buff_time, sizeof(buff_time))) {
                        data = append_str(data, kDate, dif_ff, dif_sn, "", "", buff_time);
                    }
                }

            } else if (vif_uam == 0x6E) {
                // E110 1110    Units for H.C.A.        dimensionless
                data = append_val(data, kHca, dif_ff, dif_sn, "", "", val, 0);
            } else if ((vif_uam&0xFC) == 0x70) {
                // E111 00nn    Averaging Duration coded like OnTime
            } else if ((vif_uam&0xFC) == 0x74) {
                // E111 01nn    Actuality Duration coded like OnTime
            } else if (vif_uam == 0x78) {
                // E111 1000    Fabrication No
            } else if (vif_uam == 0x79) {
                // E111 1001    Enhanced Identification
            } else if (vif_uam == 0x7A) {
                // E111 1010    Bus Address     data type C (x=8)
            } else {
                // reserved
                data = data_str(data, "unknown", "Unknown", NULL, "none");
            }

            break;
        case 0x7B:
            switch(vif_uam>>1) {
                case 0xD:
                    data = data_dbl(data,
                            oms_hum[dif_ff&0x3][dif_sn&0x3], oms_hum_el[dif_ff&0x3][dif_sn&0x3], "%.1f %%", val*humidity_factor[vif_uam&0x1]);
                    break;
                default:
                    break;
            }
            break;
        case 0x7D:
            switch(vif_uam) {
                case 0x0c:
                    data  = data_int(data, "model_version", "Model/Version", NULL, val);
                    break;
                case 0x0d:
                    data = data_int(data, "hardware_version", "Hardware Version", NULL, val);
                    break;
                case 0x0e:
                    data = data_int(data, "firmware_version", "Firmware Version", NULL, val);
                    break;
                case 0x0f:
                    data = data_int(data, "software_version", "Software Version", NULL, val);
                    break;
                case 0x1b:
                    // If tamper is triggered the bit 0 and 4 is set
                    // Open  sets bits 2 and 6 to 1
                    // Close sets bits 2 and 6 to 0
                    state = b[0]&0x44;
                    data  = data_str(data, "switch", "Switch", NULL, (state == 0x44) ? "open" : "closed");
                    break;
                case 0x3a:
                    /* Only use 32 bits of 48 available */
                    data = data_int(data,
                            ((dif_su==0)?"counter_0":"counter_1"), ((dif_su==0)?"Counter 0":"Counter 1"), "%d", ((uint32_t)b[3]<<24|b[2]<<16|b[1]<<8|b[0]));
                    break;
                default:
                    break;
            }
            break;
        case 0x7F:
            // fprintf(stderr, "Manufacturer specific VIFE: %02x\n", vif_uam);
            break;
        default:
            break;
    }
    *inout_data = data;
    return ret;
}

static void parse_payload(data_t *data, const m_bus_block1_t *block1, const m_bus_data_t *out)
{
    // check for vendor specific non-standard payload

    // Q-walk_by
    // 000: CI:0x78 Vendor spec (not used by OMS)
    // 000: 0x780dff5f Magic for QUNDIS walk_by
    // 001: 0x0D DIF (variable length Instantaneous value)
    // 002: 0xFF VIF (Manufacturer specific)
    // 003: 0x5F VIFE (Manufacturer specific VIFE)
    // 004: 0x35 LVAR:53 Length of walk_by field
    // 005: 0x00 ST:0 Status 0= No Error
    // 006: 0x82 unknown
    // 007: AC AccessNumber, inc by 1 each message
    // 008: 0x0000 CW:0 no encryption
    // 015: 0xffff  V:total_follows
    // 017: 0x67452301 V:total - BCD LSB first -> 01234567 -- 0C13 total Volume
    // 021: 0xff2c  V:lastyear 31.12 follows -- 426C due Date
    // 023: 0x00000000 V:lastyear - BCD LSB first -- 4C13 due_date Volume
    // 027: e.g. 0x1e36 V:lastmonth 30.6 follows -- C2086C due_17 Date
    // 029: 0x00000000 V:lastmonth - BCD LSB first -- CC0813 due_17_date Volume
    // timestamps follow
    // 068: DRH:046d  DIF (32 Bit Integer/Binary Instantaneous value) VIF (Date and time type)
    // 070: 02090F37 ("meter_datetime":"2024-07-15 09:02")

    if (block1->block2.qds_walk_by) {
        uint8_t const *b = out->data + BLOCK1A_SIZE - 2; // start of block2

        if (block1->A_DevType == 6) {
            /* WarmWater */
            // Value factor is 0.001, e.g. 123.456 m3
            m_bus_decode_records(&data, &b[17], 0x0c, 0x00, 0x13, 0, 0, 0, 0); // DRH:0C13 total Volume
            m_bus_decode_records(&data, &b[21], 0x02, 0x00, 0x6c, 0, 1, 0, 0); // DRH:426C due Date
            m_bus_decode_records(&data, &b[23], 0x0c, 0x00, 0x13, 0, 1, 0, 0); // DRH:4C13 due_date Volume
            m_bus_decode_records(&data, &b[27], 0x02, 0x00, 0x6c, 0, 17, 0, 0); // DRH:C2086C due_17 Date
            m_bus_decode_records(&data, &b[29], 0x0c, 0x00, 0x13, 0, 17, 0, 0); // DRH:CC0813 due_17_date Volume
        }
        if (block1->A_DevType == 8) {
            /* Heat Cost Allocator */
            // Value factor is K (from an invoice), e.g. 123456*K kWh
            m_bus_decode_records(&data, &b[17], 0x0c, 0x00, 0x6e, 0, 0, 0, 0); // DRH:0C6E total Volume
            m_bus_decode_records(&data, &b[21], 0x02, 0x00, 0x6c, 0, 1, 0, 0); // DRH:426C due Date
            m_bus_decode_records(&data, &b[23], 0x0c, 0x00, 0x6e, 0, 1, 0, 0); // DRH:4C6E due_date Volume
            m_bus_decode_records(&data, &b[27], 0x02, 0x00, 0x6c, 0, 17, 0, 0); // DRH:C2086C due_17 Date
            m_bus_decode_records(&data, &b[29], 0x0c, 0x00, 0x6e, 0, 17, 0, 0); // DRH:CC086E due_17_date Volume
        }
    }

    // process standard payload

    // NOTE: off must not be a uint8_t. m_bus_decode_records() can return a
    // "consumed" value up to 192 (LVAR variable-length field), and adding
    // that to off several times can exceed 255. A uint8_t accumulator would
    // wrap around, and the wrapped (small) value can still satisfy
    // "off < block1->L", making the parser jump backward and re-process
    // already consumed bytes instead of terminating.
    unsigned off = block1->block2.pl_offset;
    const uint8_t *b = out->data;

    // Data Record Header DRH, contains Data Information Block DIB and Value Information Block VIB

    /* Align offset pointer, there might be 2 0x2F bytes */
    if (b[off] == 0x2F) off++;
    if (b[off] == 0x2F) off++;
    // DIF Function for Special Functions (data field = 1111b):
    // - 0Fh Start of manufacturer specific data structures to end of user data
    // - 1Fh Same meaning as DIF = 0Fh + More records follow in next telegram
    // - 2Fh Idle Filler (not to be interpreted), following byte = DIF
    // - 3Fh..6Fh Reserved
    // - 7Fh Global readout request (all storage#, units, tariffs, function fields)

// [02 65] 9f08 [42 65] 9e08 [8201 65] 8f08 [02 fb1a] 3601 [42 fb1a] 3701 [8201 fb1a] 3001

//[02 65] b408 [42 65] a008 [8201 65] 6408 [22 65] 9608 [12 65] ac08 [62 65] 2808 [52 65] 920802fb1a470142fb1a4a018201fb1a550122fb1a4a0112fb1a4a0162fb1a3c0152fb1a6c01066dbb3197902100

    /* Payload must start with a DIF */
    while (off < block1->L && off < out->length) {
        uint8_t dif;
        uint8_t dife_array[10] = {0};
        uint8_t dife_cnt;
        uint8_t dif_coding;
        uint8_t dif_sn;
        uint8_t dif_ff;
        uint8_t dif_su;
        uint8_t vif;
        uint8_t vife_array[10] = {0};
        uint8_t vife_cnt;
        uint8_t vif_uam;
        uint8_t vif_linear;
        uint8_t vif_combinable = 0;

        dife_cnt = 0;
        vife_cnt = 0;

        // Data Information Block (DIB)
        // The Data Information Block (DIB) contains as a minimum one Data Information Field (DIF).
        // This byte can be extended by a further 10 Data Information Field Extension Bytes (DIFE).
        // DIF is ESFFDDDD: Extension, Storage LSB, Function, Data
        // DIFE is EUTTSSSS: Extension, Unit, Tariff, Storage
        dif = b[off];
        dif_sn = (dif&0x40) >> 6;
        while (b[off]&0x80) {
            off++;
            dife_array[dife_cnt++] = b[off];
            if (dife_cnt >= 10) return;
        }
        // Only use first dife in dife_array
        dif_sn = ((dife_array[0]&0x0F) << 1) | dif_sn;
        dif_su = ((dife_array[0]&0x40) >> 6);
        off++;
        dif_coding = dif&0x0F;
        dif_ff = (dif&0x30) >> 4;

        // Value Information Block (VIB)
        // The Value Information Block (VIB) contains as a minimum one Value Information Field (VIF).
        // This byte can be extended by a further 10 Value Information Field Extension Bytes (VIFE).
        vif = b[off];

        while (b[off]&0x80) {
            off++;
            vife_array[vife_cnt++] = b[off]&0x7F;
            if (vife_cnt >= 10) return;
        }
        off++;
        /* Linear VIF-extension */
        if (vif == 0xFB) {
            vif_linear = 0x7B;
            vif_uam = vife_array[0];
        } else if (vif  == 0xFD) {
            vif_linear = 0x7D;
            vif_uam = vife_array[0];
        } else if (vif  == 0xFF) { // Manufacturer specific
            vif_linear = 0x7F;
            vif_uam = vife_array[0]; // Manufacturer specific VIFE
        } else {
            vif_linear = 0;
            vif_uam = vif&0x7F;
            vif_combinable = vife_array[0]; // Combinable (Orthogonal) VIFE-Code Extension table (Following primary VIF)
        }

        int consumed = m_bus_decode_records(&data, &b[off], dif_coding, vif_linear, vif_uam, vif_combinable, dif_sn, dif_ff, dif_su);
        if (consumed == -1) return;

        off +=consumed;
    }
}

// EN 13757-4 Extended Link Layer (ELL): an optional sub-header that can
// sit between the DLL and the real Transport/Application Layer CI this
// function otherwise expects, used for link-layer addressing and/or
// encryption. Byte layout after the CI byte (EN 13757-4 Table 44-47):
//
//     CI  CC  ACC [ M2(2) A2(4) VER TYPE ]  [ SN(4) PL_CRC(2) ]
//     I   (0x8C): CC, ACC only                                -- len 2
//     II  (0x8D): CC, ACC, then SN, PL_CRC                     -- len 8
//     III (0x8E): CC, ACC, then M2, A2, VER, TYPE               -- len 10
//     IV  (0x8F): CC, ACC, then M2, A2, VER, TYPE, SN, PL_CRC   -- len 16
//     V   (0x86): variable length, not handled here
//
// SN (Session Number, 4 bytes LE) bits 29-31 give the security mode: 0 =
// no encryption, in which case the real CI follows immediately after
// PL_CRC and is parsed by recursing into this same function; 1 = AES-128
// CTR, reported as encrypted like the Transport Layer case since there's
// no key management here to actually decrypt it; any other value is an
// unknown/reserved mode and is treated the same as encrypted (safest
// assumption -- we don't know the real layout either way).
static int m_bus_ell_len(uint8_t ci)
{
    switch (ci) {
    case 0x8C: return 2;
    case 0x8D: return 8;
    case 0x8E: return 10;
    case 0x8F: return 16;
    default:   return -1;
    }
}

// CI=0x72: long data header, CI=0x7a: short data header, CI=0x78: no data header.
// A short header contains: Access number (1 byte), Status (1 byte), Configuration (2 bytes)
// A long data header contains the secondary address of the meter in addition to all the fields of the short header.
// Long header for CI-fields 0x5B, 0x60, 0x64, 0x6C, 0x6D, 0x72, 0x7C, 0x7E, 0x80 and 0x8B.
// Short header for CI-fields 0x5A, 0x61, 0x65, 0x7A, 0x7D, 0x7F and 0x8A.
//
// `b` must point at the CI byte, with `remaining` bytes available from
// there. `pl_base` is added to the resulting pl_offset so callers can
// express it relative to their own buffer origin (a wireless M-Bus
// block1, or any other transport wrapping a plain CI frame, e.g. a wired
// M-Bus telegram embedded in RADIAN's payload).
static void m_bus_parse_ci(const uint8_t *b, unsigned remaining, unsigned pl_base, m_bus_block2_t *b2)
{
    if (remaining < 1) {
        return;
    }
    b2->CI = b[0];

    int ell_len = m_bus_ell_len(b2->CI);
    if (ell_len >= 0) {
        if (remaining < (unsigned)(1 + ell_len)) {
            return; // truncated capture, leave pl_offset at 0 (unparsed)
        }
        b2->ell_ci  = b[0];
        b2->ell_cc  = b[1];
        b2->ell_acc = b[2];

        int has_sn = (b2->CI == 0x8D || b2->CI == 0x8F);
        if (has_sn) {
            unsigned sn_off = (b2->CI == 0x8F) ? 11 : 3; // after M2/A2/VER/TYPE if present
            uint32_t sn = (uint32_t)b[sn_off] | (uint32_t)b[sn_off + 1] << 8
                    | (uint32_t)b[sn_off + 2] << 16 | (uint32_t)b[sn_off + 3] << 24;
            b2->ell_sec_mode = (sn >> 29) & 0x7;
        }
        else {
            b2->ell_sec_mode = 0; // ELL I/III carry no session number/security mode
        }

        if (b2->ell_sec_mode != 0) {
            // Encrypted (or an unrecognized mode) -- can't safely parse further.
            return;
        }

        // Not encrypted: the real Transport/Application Layer CI follows
        // immediately after this ELL sub-header. Recurse once to parse it;
        // this overwrites b2->CI/AC/ST/CW/pl_offset with the real values.
        m_bus_parse_ci(b + 1 + ell_len, remaining - 1 - ell_len, pl_base + 1 + ell_len, b2);
        return;
    }

    // AFL (Authentication and Fragmentation Layer, EN 13757-7): another
    // optional layer that can sit between ELL and the real TPL, used for
    // message authentication (CMAC) and/or fragmentation. Its internal
    // layout depends on flag bits in its own FC field, but it carries an
    // explicit length byte (total bytes following, excluding CI+LEN) --
    // enough to skip the whole thing without decoding those flags, since
    // there's no key to verify the MAC against here anyway.
    if (b2->CI == 0x90) {
        if (remaining < 2) {
            return;
        }
        unsigned afl_len = b[1];
        if (remaining < 2 + afl_len) {
            return; // truncated capture
        }
        m_bus_parse_ci(b + 2 + afl_len, remaining - 2 - afl_len, pl_base + 2 + afl_len, b2);
        return;
    }

    /* Short transport layer */
    if (b2->CI == 0x7A) {
        b2->AC = b[1];
        b2->ST = b[2];
        b2->CW = b[4]<<8 | b[3];
        b2->pl_offset = pl_base + 5;
    }
    /* Long transport layer: short header fields plus an 8-byte
       secondary address (ID, Manufacturer, Version, Medium) first. */
    else if (b2->CI == 0x72) {
        b2->AC = b[9];
        b2->ST = b[10];
        b2->CW = b[12]<<8 | b[11];
        b2->pl_offset = pl_base + 13;
    }
    /* No transport layer at all: no AC/ST/CW fields exist (so it can't
       be TPL-encrypted either), the DIF/VIF payload starts right after
       the CI byte. Overridden below for the Qundis walk_by sub-format,
       which reuses this same CI with its own fixed layout. */
    else if (b2->CI == 0x78) {
        b2->pl_offset = pl_base + 1;
    }

    // QDS walk_by
    // 000: CI:0x78   (no data header, not used by OMS)
    // 001: DIF:0x0D  (variable length Instantaneous value)
    // 002: VIF:0xFF  (Manufacturer specific)
    // 003: VIFE:0x5F (Manufacturer specific VIFE)
    // 004: LVAR:0x35 (53 bytes Length of walk_by field
    // 005: 0x00 ST:0 Status 0= No Error
    // 006: 0x82 unknown (maybe ST MSB),  0x8210 -> "Battery Voltage Low"
    // 007: AC AccessNumber, inc by 1 each message
    // 008: 0x0000 CW:0 no encryption
    if (b2->CI == 0x78 && b[1] == 0x0d && b[2] == 0xff && b[3] == 0x5f && b[4] == 0x35) {
        b2->AC          = b[7];
        b2->ST          = b[5];
        b2->CW          = (b[9] << 8) | (b[8]);
        b2->pl_offset   = pl_base + 1;
        b2->qds_walk_by = 1;
    }
//    fprintf(stderr, "Instantaneous Value: %02x%02x : %f\n",b[9],b[10],((b[10]<<8)|b[9])*0.01);
}

static int parse_block2(const m_bus_data_t *in, m_bus_block1_t *block1, unsigned block1_size, unsigned pl_base)
{
    m_bus_block2_t *b2 = &block1->block2;
    const uint8_t *b = in->data+block1_size;

    if (block1->knx_mode) {
        b2->knx_ctrl = b[0];
        b2->src = b[1]<< 8 | b[2];
        b2->dst = b[3]<< 8 | b[4];
        b2->l_npci = b[5];
        b2->tpci = b[6];
        b2->apci = b[7];
        /* data */
    } else {
        unsigned remaining = in->length > block1_size ? in->length - block1_size : 0;
        m_bus_parse_ci(b, remaining, pl_base, b2);
    }
    return 0;
}

static int m_bus_decode_format_a(r_device *decoder, const m_bus_data_t *in, m_bus_data_t *out, m_bus_block1_t *block1)
{
    // Get Block 1
    block1->L         = in->data[0];
    block1->C         = in->data[1];

    /* Check for KNX RF default values */
    if ((in->data[2]==0xFF) && (in->data[3]==0x03)) {
        block1->knx_mode = 1;
        memcpy(block1->knx_sn, &in->data[4], 6);
    } else {
        m_bus_manuf_decode((uint32_t)(in->data[3] << 8 | in->data[2]), block1->M_str);    // Decode Manufacturer
        block1->A_ID      = bcd2int(in->data[7])*1000000 + bcd2int(in->data[6])*10000 + bcd2int(in->data[5])*100 + bcd2int(in->data[4]);
        block1->A_Version = in->data[8];
        block1->A_DevType = in->data[9];
    }

    // Store length of data
    out->length      = block1->L-9 + BLOCK1A_SIZE-2;

    // Validate CRC
    if (!m_bus_crc_valid(decoder, in->data, 10)) return 0;

    // Check length of package is sufficient
    unsigned num_data_blocks = (block1->L-9+15)/16;      // Data blocks are 16 bytes long + 2 CRC bytes (not counted in L)
    if ((block1->L < 9) || ((block1->L-9)+num_data_blocks*2 > in->length-BLOCK1A_SIZE)) {   // add CRC bytes for each data block
        decoder_logf(decoder, 1, __func__, "M-Bus: Package (%u) too short for packet Length: %u", in->length, block1->L);
        decoder_logf(decoder, 1, __func__, "M-Bus: %u > %u", (block1->L-9)+num_data_blocks*2, in->length-BLOCK1A_SIZE);
        return 0;
    }

    memcpy(out->data, in->data, BLOCK1A_SIZE-2);
    // Get all remaining data blocks and concatenate into data array (removing CRC bytes)
    for (unsigned n=0; n < num_data_blocks; ++n) {
        const uint8_t *in_ptr   = in->data+BLOCK1A_SIZE+n*18;       // Pointer to where data starts. Each block is 18 bytes
        uint8_t *out_ptr        = out->data+n*16 + BLOCK1A_SIZE-2;                   // Pointer into block where data starts.
        uint8_t block_size      = MIN(block1->L-9-n*16, 16)+2;      // Maximum block size is 16 Data + 2 CRC

        // Validate CRC
        if (!m_bus_crc_valid(decoder, in_ptr, block_size-2)) return 0;

        // Get block data
        memcpy(out_ptr, in_ptr, block_size);
    }

    parse_block2(in, block1, BLOCK1A_SIZE, BLOCK1A_SIZE-2);

    return 1;
}

static int m_bus_decode_format_b(r_device *decoder, const m_bus_data_t *in, m_bus_data_t *out, m_bus_block1_t *block1)
{
    // Get Block 1
    block1->L         = in->data[0];
    block1->C         = in->data[1];
    m_bus_manuf_decode((uint32_t)(in->data[3] << 8 | in->data[2]), block1->M_str);    // Decode Manufacturer
    block1->A_ID      = bcd2int(in->data[7])*1000000 + bcd2int(in->data[6])*10000 + bcd2int(in->data[5])*100 + bcd2int(in->data[4]);
    block1->A_Version = in->data[8];
    block1->A_DevType = in->data[9];

    // Store length of data
    out->length      = block1->L-(9+2) + BLOCK1B_SIZE-2;

    // Check length of package is sufficient
    if ((block1->L < 12) || (block1->L+1 > (int)in->length)) {   // L includes all bytes except itself
        decoder_logf(decoder, 1, __func__, "M-Bus: Package too short for Length: %u", block1->L);
        return 0;
    }

    // Validate CRC
    if (!m_bus_crc_valid(decoder, in->data, MIN(block1->L-1, (BLOCK1B_SIZE+BLOCK2B_SIZE)-2))) return 0;

    // Get data from Block 2
    memcpy(out->data, in->data, (MIN(block1->L-11, BLOCK2B_SIZE-2))+BLOCK1B_SIZE);

    // Extract extra block for long telegrams
    uint8_t L_OFFSET = BLOCK1B_SIZE+BLOCK2B_SIZE-1;     // How much to subtract from L (127)
    if (block1->L > (L_OFFSET+2)) {        // Any more data? (besided 2 extra CRC)
        // Validate CRC
        if (!m_bus_crc_valid(decoder, in->data+BLOCK1B_SIZE+BLOCK2B_SIZE, block1->L-L_OFFSET-2)) return 0;

        // Get Block 3
        memcpy(out->data+(BLOCK1B_SIZE+BLOCK2B_SIZE-2), in->data+BLOCK1B_SIZE+BLOCK2B_SIZE, block1->L-L_OFFSET-2);

        out->length -= 2;   // Subtract the two extra CRC bytes
    }
    // Include the final CRC, for wmbusmeters to verify decryption
    out->length += 2;

    parse_block2(in, block1, BLOCK1B_SIZE, BLOCK1B_SIZE);

    return 1;
}

static int m_bus_output_data(r_device *decoder, bitbuffer_t *bitbuffer, const m_bus_data_t *out, const m_bus_block1_t *block1, char const *mode)
{
    (void)bitbuffer; // note: to match the common decoder function signature

    data_t  *data;

    // Output data
    if (block1->knx_mode) {
        char sn_str[7*2] = {0};
        for (unsigned n=0; n<6; n++) { sprintf(sn_str+n*2, "%02x", block1->knx_sn[n]); }

        /* clang-format off */
        data = data_new();
        data_str(data, "model",    "",             NULL,         "KNX-RF");
        data_str(data, "sn",       "SN",           NULL,         sn_str);
        data_int(data, "knx_ctrl", "KNX-Ctrl",     "0x%02X",     block1->block2.knx_ctrl);
        data_int(data, "src",      "Src",          "0x%04X",     block1->block2.src);
        data_int(data, "dst",      "Dst",          "0x%04X",     block1->block2.dst);
        data_int(data, "l_npci",   "L/NPCI",       "0x%02X",     block1->block2.l_npci);
        data_int(data, "tpci",     "TPCI",         "0x%02X",     block1->block2.tpci);
        data_int(data, "apci",     "APCI",         "0x%02X",     block1->block2.apci);
        /* clang-format on */
    } else {
        /* clang-format off */
        data = data_new();
        data_str(data, "model",    "",             NULL,         "Wireless-MBus");
        data_str(data, "mode",     "Mode",         NULL,         mode);
        data_str(data, "M",        "Manufacturer", NULL,         block1->M_str);
        data_int(data, "id",       "ID",           NULL,         block1->A_ID);
        data_int(data, "version",  "Version",      NULL,         block1->A_Version);
        data_int(data, "type",     "Device Type",  "0x%02X",     block1->A_DevType); // FIXME: this key is reserved and needs to be changed
        data_str(data, "type_string",  "Device Type String",   NULL,         m_bus_device_type_str(block1->A_DevType));
        data_int(data, "C",        "Control",      "0x%02X",     block1->C);
//                "L",        "Length",       DATA_INT,       block1->L,
        /* clang-format on */
    }
    data = data_hex(data, "data", "Data", NULL, out->data, out->length);

    if (block1->block2.ell_ci) {
        /* clang-format off */
        data = data_int(data, "ell_ci",  "ELL Control Info",   "0x%02X",   block1->block2.ell_ci);
        data = data_int(data, "ell_cc",  "ELL Comm Control",   "0x%02X",   block1->block2.ell_cc);
        data = data_int(data, "ell_acc", "ELL Access number",  "0x%02X",   block1->block2.ell_acc);
        /* clang-format on */
    }
    if (block1->block2.CI && block1->block2.CI != block1->block2.ell_ci) {
        /* clang-format off */
        data = data_int(data, "CI",     "Control Info",         "0x%02X",   block1->block2.CI);
        /* clang-format on */
        if (block1->block2.pl_offset) {
            /* clang-format off */
            data = data_int(data, "AC", "Access number",        "0x%02X",   block1->block2.AC);
            data = data_int(data, "ST", "Status",               "0x%02X",   block1->block2.ST);
            data = data_int(data, "CW", "Configuration Word",    "0x%04X",   block1->block2.CW);
            /* clang-format on */
        }
    }
    /* Encryption not supported. Also, only parse the payload if the CI byte
       was one of the header formats we actually recognize (pl_offset is 0
       otherwise) -- parsing from an unknown/zero offset just reads the
       link-layer header bytes as if they were data records, producing
       nonsense values rather than an honest "can't parse this". KNX mode
       doesn't go through CI/pl_offset at all (it has its own fixed header),
       so it's exempt from this check. */
    if (!block1->knx_mode && !block1->block2.pl_offset) {
        if (block1->block2.ell_ci && block1->block2.ell_sec_mode) {
            /* clang-format off */
            data = data_int(data, "payload_encrypted", "Payload Encrypted", NULL, 1);
            /* clang-format on */
        }
        /* else: header not recognized at all, leave "data" as the only output */
    } else if (block1->block2.CW&0x0500) {
        /* clang-format off */
        data = data_int(data, "payload_encrypted", "Payload Encrypted", NULL, 1);
        /* clang-format on */
    } else {
        parse_payload(data, block1, out);
    }

    data = data_str(data, "mic", "Integrity", NULL, "CRC");
    decoder_output_data(decoder, data);
    return 1;
}

/**
Wireless M-Bus, Mode C&T.
@sa m_bus_output_data()
*/
static int m_bus_mode_c_t_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    static const uint8_t PREAMBLE_T[]  = {0x54, 0x3D};      // Mode T Preamble (always format A - 3of6 encoded)
//  static const uint8_t PREAMBLE_CA[] = {0x55, 0x54, 0x3D, 0x54, 0xCD};  // Mode C, format A Preamble
//  static const uint8_t PREAMBLE_CB[] = {0x55, 0x54, 0x3D, 0x54, 0x3D};  // Mode C, format B Preamble

    m_bus_data_t    data_in     = {0};  // Data from Physical layer decoded to bytes
    m_bus_data_t    data_out    = {0};  // Data from Data Link layer
    m_bus_block1_t  block1      = {0};  // Block1 fields from Data Link layer
    char const *mode;

    // Validate package length
    if (bitbuffer->bits_per_row[0] < (32+13*8) || bitbuffer->bits_per_row[0] > (64+256*12)) {  // Min/Max (Preamble + payload)
        return DECODE_ABORT_LENGTH;
    }

    // Find a Mode T or C data package
    unsigned bit_offset = bitbuffer_search(bitbuffer, 0, 0, PREAMBLE_T, sizeof(PREAMBLE_T)*8);
    if (bit_offset + 13*8 >= bitbuffer->bits_per_row[0]) {  // Did not find a big enough package
        return DECODE_ABORT_EARLY;
    }

    decoder_logf_bitbuffer(decoder, 1, __func__, bitbuffer, "PREAMBLE_T: found at: %u", bit_offset);
    bit_offset += sizeof(PREAMBLE_T)*8;     // skip preamble

    uint8_t next_byte = bitrow_get_byte(bitbuffer->bb[0], bit_offset);
    bit_offset += 8;
    // Mode C
    if (next_byte == 0x54) {
        mode = "C";
        next_byte = bitrow_get_byte(bitbuffer->bb[0], bit_offset);
        bit_offset += 8;
        // Format A
        if (next_byte == 0xCD) {
            decoder_log(decoder, 1, __func__, "M-Bus: Mode C, Format A");
            // Extract data
            data_in.length = (bitbuffer->bits_per_row[0]-bit_offset)/8;
            bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, data_in.data, data_in.length*8);
            // Decode
            if (!m_bus_decode_format_a(decoder, &data_in, &data_out, &block1))
                return DECODE_FAIL_SANITY;
        }
        // Format B
        else if (next_byte == 0x3D) {
            decoder_log(decoder, 1, __func__, "M-Bus: Mode C, Format B");
            // Extract data
            data_in.length = (bitbuffer->bits_per_row[0]-bit_offset)/8;
            bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, data_in.data, data_in.length*8);
            // Decode
            if (!m_bus_decode_format_b(decoder, &data_in, &data_out, &block1))
                return DECODE_FAIL_SANITY;
        }
        // Unknown Format
        else {
            decoder_logf_bitbuffer(decoder, 1, __func__, bitbuffer, "M-Bus: Mode C, Unknown format: 0x%X", next_byte);
            return 0;
        }
    }   // Mode C
    // Mode T
    else {
        mode = "T";
        bit_offset -= 8; // Rewind offset to start of telegram
        decoder_log(decoder, 1, __func__, "M-Bus: Mode T");
        decoder_log(decoder, 1, __func__, "Experimental - Not tested");
        // Extract data

        data_in.length = (bitbuffer->bits_per_row[0]-bit_offset)/12;    // Each byte is encoded into 12 bits

        decoder_logf(decoder, 1, __func__, "MBus telegram length: %u", data_in.length);
        if (m_bus_decode_3of6_buffer(bitbuffer->bb[0], bit_offset, data_in.data, data_in.length) < 0) {
            decoder_log(decoder, 1, __func__, "M-Bus: Decoding error");
            return DECODE_FAIL_SANITY;
        }
        // Decode
        if (!m_bus_decode_format_a(decoder, &data_in, &data_out, &block1)) {
            decoder_log_bitrow(decoder, 1, __func__, data_in.data, data_in.length, "MBus telegram unknown format");
            return DECODE_FAIL_SANITY;
        }
    }   // Mode T

    m_bus_output_data(decoder, bitbuffer, &data_out, &block1, mode);
    return 1;
}

/**
Wireless M-Bus, Mode R.
@sa m_bus_output_data()
*/
static int m_bus_mode_r_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    static const uint8_t PREAMBLE_RA[]  = {0x55, 0x54, 0x76, 0x96};      // Mode R, format A (B not supported)

    m_bus_data_t    data_in     = {0};  // Data from Physical layer decoded to bytes
    m_bus_data_t    data_out    = {0};  // Data from Data Link layer
    m_bus_block1_t  block1      = {0};  // Block1 fields from Data Link layer

    // Validate package length
    if (bitbuffer->bits_per_row[0] < (32+13*8) || bitbuffer->bits_per_row[0] > (64+256*8)) {  // Min/Max (Preamble + payload)
        return 0;
    }

    // Find a data package
    unsigned bit_offset = bitbuffer_search(bitbuffer, 0, 0, PREAMBLE_RA, sizeof(PREAMBLE_RA)*8);
    if (bit_offset + 13*8 >= bitbuffer->bits_per_row[0]) {  // Did not find a big enough package
        return 0;
    }
    bit_offset += sizeof(PREAMBLE_RA)*8;     // skip preamble

    decoder_log(decoder, 1, __func__, "M-Bus: Mode R, Format A");
    decoder_log(decoder, 1, __func__, "Experimental - Not tested");
    // Extract data
    data_in.length = (bitbuffer->bits_per_row[0]-bit_offset)/8;
    bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, data_in.data, data_in.length*8);
    // Decode
    if (!m_bus_decode_format_a(decoder, &data_in, &data_out, &block1))    return 0;

    m_bus_output_data(decoder, bitbuffer, &data_out, &block1, "R");
    return 1;
}

/**
Wireless M-Bus, Mode F and Mode N, NRZ coded with the same sync words.
@sa m_bus_output_data()

- Format A: sync word 0xF68D
- Format B: sync word 0xF672, also used by Wize meters (WM2400 and WM4800)
*/
static int m_bus_mode_f_n_decode(r_device *decoder, bitbuffer_t *bitbuffer, char const *mode)
{
    static const uint8_t PREAMBLE_FN[] = {0x55, 0x55, 0xF6}; // the next byte is the format

    int ret = DECODE_ABORT_EARLY;
    for (unsigned row = 0; row < bitbuffer->num_rows; ++row) {
        unsigned bit_offset = 0;
        while ((bit_offset = bitbuffer_search(bitbuffer, row, bit_offset, PREAMBLE_FN, sizeof(PREAMBLE_FN) * 8))
                + sizeof(PREAMBLE_FN) * 8 + 8 + 13 * 8 <= bitbuffer->bits_per_row[row]) {
            bit_offset += sizeof(PREAMBLE_FN) * 8;
            uint8_t format = bitrow_get_byte(bitbuffer->bb[row], bit_offset);
            if (format != 0x8D && format != 0x72) {
                continue;
            }

            m_bus_data_t   data_in  = {0}; // Data from Physical layer decoded to bytes
            m_bus_data_t   data_out = {0}; // Data from Data Link layer
            m_bus_block1_t block1   = {0}; // Block1 fields from Data Link layer

            data_in.length = MIN((bitbuffer->bits_per_row[row] - bit_offset - 8) / 8, sizeof(data_in.data));
            bitbuffer_extract_bytes(bitbuffer, row, bit_offset + 8, data_in.data, data_in.length * 8);

            int valid = format == 0x8D
                    ? m_bus_decode_format_a(decoder, &data_in, &data_out, &block1)
                    : m_bus_decode_format_b(decoder, &data_in, &data_out, &block1);
            if (valid) {
                return m_bus_output_data(decoder, bitbuffer, &data_out, &block1, mode);
            }
            ret = DECODE_FAIL_MIC;
        }
    }
    return ret;
}

/// Wireless M-Bus, Mode F and Mode N at 2.4 kbps, @sa m_bus_mode_f_n_decode()
static int m_bus_mode_f_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    return m_bus_mode_f_n_decode(decoder, bitbuffer, "F/N");
}

/// Wireless M-Bus, Mode N at 4.8 kbps, @sa m_bus_mode_f_n_decode()
static int m_bus_mode_n_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    return m_bus_mode_f_n_decode(decoder, bitbuffer, "N");
}

/**
Wireless M-Bus, Mode S.
@sa m_bus_output_data()
*/
static int m_bus_mode_s_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    static const uint8_t PREAMBLE_S[]  = {0x54, 0x76, 0x96};  // Mode S Preamble
    static const uint8_t PREAMBLE_T_DN[] = {0xaa, 0xab, 0x32};  // Mode T Downlink Preamble
    bitbuffer_t packet_bits = {0};
    m_bus_data_t    data_in     = {0};  // Data from Physical layer decoded to bytes
    m_bus_data_t    data_out    = {0};  // Data from Data Link layer
    m_bus_block1_t  block1      = {0};  // Block1 fields from Data Link layer

    // Validate package length
    if (bitbuffer->bits_per_row[0] < (32+13*8) || bitbuffer->bits_per_row[0] > (64+256*8)) {
        return DECODE_ABORT_LENGTH;
    }

    // Find a Mode T-downlink data package
    unsigned offset = bitbuffer_search(bitbuffer, 0, 0, PREAMBLE_T_DN, sizeof(PREAMBLE_T_DN) * 8);
    offset += sizeof(PREAMBLE_T_DN) * 8;
    if (offset < bitbuffer->bits_per_row[0]) { // Did find a big enough package
        bitbuffer_invert(bitbuffer);
        decoder_logf_bitbuffer(decoder, 1, __func__, bitbuffer, "M-Bus: Mode T Downlink");
        return DECODE_ABORT_EARLY;
    }

    // Find a Mode S data package
    unsigned bit_offset = bitbuffer_search(bitbuffer, 0, 0, PREAMBLE_S, sizeof(PREAMBLE_S)*8);
    bit_offset += sizeof(PREAMBLE_S) * 8;
    if (bit_offset >= bitbuffer->bits_per_row[0]) { // Did not find a big enough package
        return DECODE_ABORT_EARLY;
    }
    bitbuffer_manchester_decode(bitbuffer, 0, bit_offset, &packet_bits, 800);
    data_in.length = (bitbuffer->bits_per_row[0]);
    bitbuffer_extract_bytes(&packet_bits, 0, 0, data_in.data, data_in.length);

    if (!m_bus_decode_format_a(decoder, &data_in, &data_out, &block1))    return 0;

    m_bus_output_data(decoder, bitbuffer, &data_out, &block1, "S");

    return 1;
}

// NOTE: we'd need to add "value_types_tab X unit_names X n" fields
static char const *const output_fields[] = {
        "model",
        "mode",
        "id",
        "version",
        "type",
        "type_string",
        "ell_ci",
        "ell_cc",
        "ell_acc",
        "CI",
        "AC",
        "ST",
        "CW",
        "payload_encrypted",
        "sn",
        "knx_ctrl",
        "src",
        "dst",
        "l_npci",
        "tpci",
        "apci",
        "crc",
        "M",
        "C",
        "data_length",
        "data",
        "mic",
        "temperature_C",
        "average_temperature_1h_C",
        "average_temperature_24h_C",
        "humidity",
        "average_humidity_1h",
        "average_humidity_24h",
        "minimum_temperature_1h_C",
        "maximum_temperature_1h_C",
        "minimum_temperature_24h_C",
        "maximum_temperature_24h_C",
        "minimum_humidity_1h",
        "maximum_humidity_1h",
        "minimum_humidity_24h",
        "maximum_humidity_24h",
        "switch",
        "counter_0",
        "counter_1",
        NULL,
};

// Mode C1, C2 (Meter TX), T1, T2 (Meter TX),
// Frequency 868.95 MHz, Bitrate 100 kbps (uplink), Modulation NRZ FSK
r_device const m_bus_mode_c_t = {
        .name        = "Wireless M-Bus, Mode C&T, 100kbps (-f 868.95M -s 1200k)", // Minimum samplerate = 1.2 MHz (12 samples of 100kb/s)
        .modulation  = FSK_PULSE_PCM,
        .short_width = 10,  // Bit rate: 100 kb/s
        .long_width  = 10,  // NRZ encoding (bit width = pulse width)
        .reset_limit = 500, //
        .decode_fn   = &m_bus_mode_c_t_callback,
        .fields      = output_fields,
};

// Mode T communication in downlink direction at 32.768 kbps
r_device const m_bus_mode_c_t_downlink = {
        .name        = "Wireless M-Bus, Mode T, 32.768kbps (-f 868.3M -s 1000k)", // Minimum samplerate = 1 MHz (15 samples of 32kb/s manchester coded)
        .modulation  = FSK_PULSE_PCM,
        .short_width = (1000.0 / 32.768), // ~31 us per bit
        .long_width  = (1000.0 / 32.768),
        .reset_limit = ((1000.0 / 32.768) * 9), // 9 bit periods
        .decode_fn   = &m_bus_mode_c_t_callback,
        .fields      = output_fields,
};

// Mode S1, S1-m, S2, T2 (Meter RX),    (Meter RX not so interesting)
// Frequency 868.3 MHz, Bitrate 32.768 kbps, Modulation Manchester FSK
r_device const m_bus_mode_s = {
        .name        = "Wireless M-Bus, Mode S, 32.768kbps (-f 868.3M -s 1000k)", // Minimum samplerate = 1 MHz (15 samples of 32kb/s manchester coded)
        .modulation  = FSK_PULSE_PCM,
        .short_width = (1000.0 / 32.768), // ~31 us per bit
        .long_width  = (1000.0 / 32.768),
        .reset_limit = ((1000.0 / 32.768) * 9), // 9 bit periods
        .decode_fn   = &m_bus_mode_s_callback,
        .fields      = output_fields,
};

// Mode C2 (Meter RX)
// Frequency 869.525 MHz, Bitrate 50 kbps, Modulation Manchester
//      Note: Not so interesting, as it is only Meter RX

// Mode R2
// Frequency 868.33 MHz, Bitrate 4.8 kbps, Modulation Manchester FSK
//      Preamble {0x55, 0x54, 0x76, 0x96} (Format A) (B not supported)
// Untested stub!!! (Need samples)
r_device const m_bus_mode_r = {
        .name        = "Wireless M-Bus, Mode R, 4.8kbps (-f 868.33M)",
        .modulation  = FSK_PULSE_MANCHESTER_ZEROBIT,
        .short_width = (1000.0f / 4.8f / 2),    // ~208 us per bit -> clock half period ~104 us
        .long_width  = 0,                       // Unused
        .reset_limit = (1000.0f / 4.8f * 1.5f), // 3 clock half periods
        .decode_fn   = &m_bus_mode_r_callback,
        .disabled    = 1, // Disable per default, as it runs on non-standard frequency
};

// Mode N
// Frequency 169.400 MHz to 169.475 MHz in 12.5/25/50 kHz bands
// Bitrate 2.4/4.8 kbps, Modulation GFSK with 2.4 kHz deviation, NRZ
//      Preamble {0x55, 0xF6, 0x8D} (Format A)
//      Preamble {0x55, 0xF6, 0x72} (Format B)
// Bitrate 19.2 kbps, Modulation 4 GFSK (9600 BAUD)
//      Note: Not currently possible with rtl_433
// Needs a low sample rate and FM filter because of the small deviation.

// Mode F2
// Frequency 433.82 MHz, Bitrate 2.4 kbps, Modulation NRZ FSK
//      Preamble {0x55, 0xF6, 0x8D} (Format A)
//      Preamble {0x55, 0xF6, 0x72} (Format B)
//      Note: same as Mode N 2.4 kbps, no samples of Mode F yet
r_device const m_bus_mode_f = {
        .name        = "Wireless M-Bus, Mode F&N, 2.4kbps (-f 169.47M -s 250k -Y minmax,filter=200)",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 1000.0f / 2.4f, // ~417 us
        .long_width  = 1000.0f / 2.4f, // NRZ encoding (bit width = pulse width)
        .reset_limit = 1000.0f / 2.4f * 128, // not whitened, runs of 75 zero bits are common
        .decode_fn   = &m_bus_mode_f_callback,
        .disabled    = 1, // Disable per default, as it runs on non-standard frequency
        .fields      = output_fields,
};

r_device const m_bus_mode_n = {
        .name        = "Wireless M-Bus, Mode N, 4.8kbps (-f 169.47M -s 250k -Y minmax,filter=200)",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 1000.0f / 4.8f, // ~208 us
        .long_width  = 1000.0f / 4.8f, // NRZ encoding (bit width = pulse width)
        .reset_limit = 1000.0f / 4.8f * 128, // not whitened, long runs of zero bits are common
        .decode_fn   = &m_bus_mode_n_callback,
        .disabled    = 1, // Disable per default, as it runs on non-standard frequency
        .fields      = output_fields,
};

#define RADIAN_MAX_FRAME_BYTES 256
#define RADIAN_MIN_FRAME_BYTES 6

static char const *radian_control_string(uint8_t control)
{
    switch (control) {
    case 0x06:
        return "ack";
    case 0x10:
        return "request";
    case 0x11:
        return "response";
    default:
        return "unknown";
    }
}

static void radian_hex(char *dst, size_t dst_len, uint8_t const *src, unsigned src_len)
{
    unsigned pos = 0;

    if (!dst_len)
        return;

    dst[0] = '\0';

    for (unsigned i = 0; i < src_len && pos + 3 <= dst_len; ++i) {
        pos += snprintf(&dst[pos], dst_len - pos, "%02x", src[i]);
    }
}

// RADIAN's payload wraps a complete wired M-Bus (EN 13757-2) telegram:
// START(0x68) L L START(0x68) C A CI ... user data ... checksum STOP(0x16).
// Find it by its self-verifying markers (repeated length, matching checksum,
// stop byte) rather than assuming a fixed offset, and hand back a pointer to
// the C byte plus the declared length (covering C, A, CI and user data, not
// the wired-frame checksum/stop).
static uint8_t const *radian_find_wmbus_frame(uint8_t const *body, unsigned body_len, unsigned *out_len)
{
    for (unsigned i = 0; i + 4 <= body_len; ++i) {
        if (body[i] != 0x68 || body[i + 3] != 0x68 || body[i + 1] != body[i + 2])
            continue;

        unsigned wlen = body[i + 1];
        if (i + 4 + wlen + 2 > body_len)
            continue; // declared length runs past the body, not a real match

        uint8_t const *c_frame = &body[i + 4];
        uint8_t checksum       = 0;
        for (unsigned j = 0; j < wlen; ++j)
            checksum += c_frame[j];

        if (checksum != c_frame[wlen] || c_frame[wlen + 1] != 0x16)
            continue; // checksum or stop byte mismatch, not a real match

        *out_len = wlen;
        return c_frame;
    }
    return NULL;
}

/**
Decode one RADIAN / RADIAN0 bitbuffer row.

The registered decoder wrapper scans all rows and delegates accepted rows here,
where the RADIAN UART frame is decoded and the JSON output is emitted.
*/
static int radian_decode_row(r_device *decoder, bitbuffer_t *bitbuffer, unsigned row)
{
    // Sync tail seen in the #3408 sample: low bits followed by high idle bits.
    // Start decoding after this and let extract_bytes_uart_8n2() skip leading
    // idle 1 bits until the first UART start bit.
    static uint8_t const sync_tail[] = {0x0f, 0xff, 0xff, 0xff, 0xf0}; // {36}0x0ffffffff

    uint8_t frame[RADIAN_MAX_FRAME_BYTES] = {0};
    unsigned row_bits = bitbuffer->bits_per_row[row];
    unsigned pos      = bitbuffer_search(bitbuffer, row, 0, sync_tail, 36);

    if (pos >= row_bits) {
        decoder_log(decoder, 2, __func__, "RADIAN sync tail not found");
        return DECODE_ABORT_EARLY;
    }

    pos += 36;
    if (pos >= row_bits) {
        decoder_log(decoder, 2, __func__, "RADIAN row ends at sync tail");
        return DECODE_ABORT_LENGTH;
    }

    unsigned avail_bits = row_bits - pos;
    unsigned max_bits   = MIN(avail_bits, RADIAN_MAX_FRAME_BYTES * 11);
    unsigned frame_len  = extract_bytes_uart_8n2(bitbuffer->bb[row], pos, max_bits, frame);

    if (frame_len < RADIAN_MIN_FRAME_BYTES) {
        decoder_logf(decoder, 2, __func__, "UART decode too short: %u bytes", frame_len);
        return DECODE_ABORT_LENGTH;
    }

    unsigned declared_len = frame[0];
    if (declared_len < RADIAN_MIN_FRAME_BYTES || declared_len > RADIAN_MAX_FRAME_BYTES) {
        decoder_logf(decoder, 2, __func__, "Bad RADIAN length byte: %u", declared_len);
        return DECODE_FAIL_SANITY;
    }

    if (frame_len < declared_len) {
        decoder_logf(decoder, 2, __func__, "UART decode truncated: got %u need %u", frame_len, declared_len);
        return DECODE_ABORT_LENGTH;
    }

    uint16_t crc_rx   = (uint16_t)frame[declared_len - 2] | (uint16_t)frame[declared_len - 1] << 8;
    uint16_t crc_calc = crc16lsb(frame, declared_len - 2, 0x8408, 0x0000);

    if (crc_calc != crc_rx) {
        decoder_logf(decoder, 2, __func__, "CRC fail: calc=%04x rx=%04x", crc_calc, crc_rx);
        return DECODE_FAIL_MIC;
    }

    uint8_t control = frame[1];

    // Variant A described in the recovered notes uses zero spacers:
    //   L C 00 rx[5] 00 tx[5] 00 body crc
    // The #3408 RADIAN0 sample does not match those spacer positions, so
    // default to the observed compact variant:
    //   L C rx[5] tx[5] body crc
    unsigned addr_off   = 2;
    unsigned body_off   = 12;
    unsigned spaced_hdr = 0;

    if (declared_len >= 18 && frame[2] == 0x00 && frame[8] == 0x00 && frame[14] == 0x00) {
        addr_off   = 3;
        body_off   = 15;
        spaced_hdr = 1;
    }

    if (body_off + 2 > declared_len) {
        decoder_logf(decoder, 2, __func__, "Header longer than frame: body_off=%u len=%u", body_off, declared_len);
        return DECODE_FAIL_SANITY;
    }

    unsigned body_len = declared_len - body_off - 2;

    char receiver[11];
    char sender[11];
    char body[RADIAN_MAX_FRAME_BYTES * 2 + 1];
    char frame_hex[RADIAN_MAX_FRAME_BYTES * 2 + 1];

    radian_hex(receiver, sizeof(receiver), &frame[addr_off], 5);
    radian_hex(sender, sizeof(sender), &frame[addr_off + 5 + spaced_hdr], 5);
    radian_hex(body, sizeof(body), &frame[body_off], body_len);
    radian_hex(frame_hex, sizeof(frame_hex), frame, declared_len);

    decoder_log_bitrow(decoder, 1, __func__, frame, declared_len * 8, "UART decoded frame");

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",          "",                NULL,         "RADIAN");
    data_int(data, "len",            "Length",          NULL,         declared_len);
    data_int(data, "control",        "Control",         "0x%02x",     control);
    data_str(data, "control_string", "Control type",    NULL,         radian_control_string(control));
    data_str(data, "header_variant", "Header variant",  NULL,         spaced_hdr ? "spaced" : "compact");
    data_str(data, "receiver_id",    "Receiver ID",     NULL,         receiver);
    data_str(data, "sender_id",      "Sender ID",       NULL,         sender);
    data_int(data, "body_len",       "Body length",     NULL,         body_len);
    data_str(data, "body",           "Body",            NULL,         body);
    data_int(data, "crc",            "CRC",             "0x%04x",     crc_rx);
    data_str(data, "data",           "Data",            NULL,         frame_hex);
    /* clang-format on */

    unsigned wmbus_len;
    uint8_t const *wmbus = radian_find_wmbus_frame(&frame[body_off], body_len, &wmbus_len);
    if (wmbus) {
        m_bus_block1_t block1 = {0};
        block1.L              = wmbus_len;

        m_bus_data_t wmbus_data = {0};
        wmbus_data.length       = MIN(wmbus_len, sizeof(wmbus_data.data));
        memcpy(wmbus_data.data, wmbus, wmbus_data.length);

        unsigned wmbus_remaining = wmbus_data.length > 2 ? wmbus_data.length - 2 : 0;
        m_bus_parse_ci(&wmbus_data.data[2], wmbus_remaining, 2, &block1.block2); // data: C A CI ...
        if (block1.block2.CI == 0x72 || block1.block2.CI == 0x7A) {
            parse_payload(data, &block1, &wmbus_data);
        }
    }

    data = data_str(data, "mic", "Integrity", NULL, "CRC");
    decoder_output_data(decoder, data);
    return 1;
}

/**
RADIAN / RADIAN0 meter.

The physical/link layer is based on rtl_433 issue #3408 and the recovered
RADIAN notes attached there:

- FSK PCM at 2400 baud, nominal symbol width 416 us.
- Preamble is alternating 0101... followed by a long low/high sync region.
- Payload is UART 8N2: start=0, 8 data bits LSB-first, no parity, two stops=1.
- Decoded frame has a length byte at byte 0.
- Trailer is CRC-16/KERMIT over all bytes except the final two CRC bytes,
  stored little-endian.

The response body wraps a complete wired M-Bus (EN 13757-2) telegram --
START(0x68) L L START(0x68) C A CI ... checksum STOP(0x16), found via its
self-verifying length/checksum/stop-byte markers -- so its CI/AC/ST/CW and
DIF/DIFE/VIF/VIFE records are decoded by the same code wireless M-Bus uses
(m_bus_parse_ci(), parse_payload()). The wired-frame addressing
(manufacturer/ID/version/medium) is reported as raw hex in "body" rather
than decoded, since it doesn't look like standard BCD and the meaning of
the RADIAN-specific 4-byte prefix ahead of the wired frame isn't pinned
down either.

Confirmed on the #3408 sample: software_version, a timedate, 19
storage-numbered H.C.A. units records, two flow/external temperatures,
two dates, and an energy field all decode correctly, including a
32-bit float record among them (rounded to the nearest integer before
the caller's usual VIF-derived scaling, same as every other coding).

@sa radian_decode_row()

Known flex equivalent for the #3408 sample:

    rtl_433 -R 0 -X 'n=RADIAN,m=FSK_PCM,s=416,l=416,r=20000,preamble={36}0x0ffffffff,decode_uart=8n2'
*/
static int radian_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    int events = 0;
    int aborts = 0;
    int fails = 0;

    for (unsigned row = 0; row < bitbuffer->num_rows; ++row) {
        // Need enough bits for sync tail plus a minimum UART frame.
        if (bitbuffer->bits_per_row[row] < 36 + RADIAN_MIN_FRAME_BYTES * 11) {
            ++aborts;
            continue;
        }

        int ret = radian_decode_row(decoder, bitbuffer, row);
        if (ret > 0) {
            events += ret;
        }
        else if (ret == DECODE_FAIL_MIC || ret == DECODE_FAIL_SANITY) {
            ++fails;
        }
        else {
            ++aborts;
        }
    }

    if (events)
        return events;
    if (fails)
        return DECODE_FAIL_MIC;
    if (aborts)
        return DECODE_ABORT_EARLY;
    return DECODE_ABORT_LENGTH;
}

// NOTE: same caveat as m_bus's own output_fields -- storage-numbered DIF
// records (e.g. "inst_hca_0") produce dynamic key names not listed here,
// so CSV output will drop them; JSON output is unaffected.
static char const *const radian_output_fields[] = {
        "model",
        "len",
        "control",
        "control_string",
        "header_variant",
        "receiver_id",
        "sender_id",
        "body_len",
        "body",
        "crc",
        "mic",
        "data",
        "model_version",
        "hardware_version",
        "firmware_version",
        "software_version",
        "temperature_C",
        "average_temperature_1h_C",
        "average_temperature_24h_C",
        "humidity",
        "average_humidity_1h",
        "average_humidity_24h",
        "switch",
        "counter_0",
        "counter_1",
        NULL,
};

r_device const radian = {
        .name        = "RADIAN/RADIAN0 meter",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 416,
        .long_width  = 416,
        .reset_limit = 20000,
        .decode_fn   = &radian_decode,
        .fields      = radian_output_fields,
};
