/* Portraits and token icons read from the user's DS cartridge. */
#include "camp.h"
#include "nitro/romfs.h"
#include "rom.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *data;
    unsigned size;
} Bytes;

static unsigned u16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static unsigned u32(const uint8_t *p)
{
    return u16(p) | u16(p + 2) << 16;
}

static Bytes slice(Bytes b, unsigned from, unsigned size)
{
    return from <= b.size && size <= b.size - from ? (Bytes){b.data + from, size} : (Bytes){0};
}

static int unpack(Bytes src, uint8_t *out, unsigned size)
{
    if (src.size < 4 || (src.data[0] != 0x10 && src.data[0] != 0x11))
        return 0;
    const int extended = src.data[0] == 0x11;
    unsigned at = 4, pos = 0;
    while (pos < size && at < src.size) {
        const unsigned flags = src.data[at++];
        for (unsigned bit = 128; bit && pos < size; bit >>= 1) {
            if (at >= src.size)
                return 0;
            const unsigned a = src.data[at++];
            if (!(flags & bit)) {
                out[pos++] = a;
                continue;
            }
            unsigned length = (a >> 4) + (extended ? 1 : 3), d = a & 15;
            if (extended && length <= 2) {
                const int big = length == 2;
                if (src.size - at < (unsigned)(big ? 3 : 2))
                    return 0;
                length = d;
                if (big)
                    length = (length << 8) | src.data[at++];
                length = (length << 4) | (src.data[at] >> 4);
                d = src.data[at++] & 15;
                length += big ? 0x111 : 0x11;
            }
            if (at >= src.size)
                return 0;
            const unsigned distance = (d << 8 | src.data[at++]) + 1;
            if (distance > pos)
                return 0;
            for (unsigned n = 0; n < length && pos < size; ++n, ++pos)
                out[pos] = out[pos - distance];
        }
    }
    return pos == size;
}

static Bytes resource(Bytes pack, unsigned slot, unsigned index)
{
    if (pack.size < 40 || memcmp(pack.data, "D2KP", 4))
        return (Bytes){0};
    const unsigned offset = u32(pack.data + 8 + slot * 4);
    const Bytes group = slice(pack, offset, 4);
    if (!group.data)
        return (Bytes){0};
    const unsigned count = u32(group.data);
    if (index >= count || count > 32)
        return (Bytes){0};
    const Bytes entries = slice(pack, offset + 4, count * 8);
    if (!entries.data)
        return (Bytes){0};
    return slice(pack, u32(entries.data + index * 4),
                 u32(entries.data + (count + index) * 4));
}

static uint32_t rgba(unsigned rgb)
{
    const unsigned r = rgb & 31, g = (rgb >> 5) & 31, b = (rgb >> 10) & 31;
    return 0xff000000u | ((b << 3 | b >> 2) << 16) |
           ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2);
}

static int portrait(Bytes pack, int character, uint32_t out[48 * 48])
{
    /* The Organization and its guests are in the same order as status_&.s. */
    const unsigned bank = character >= 13;
    const unsigned icon = character - bank * 13;
    const Bytes pal = resource(pack, 0, bank), tile = resource(pack, 1, bank);
    if (pal.size < 0x28 || tile.size < 0x30 || memcmp(pal.data, "RLCN", 4) ||
        memcmp(tile.data, "RGCN", 4) || u32(tile.data + 0x1c) != 3)
        return 0;
    const unsigned data_offset = u32(tile.data + 0x2c);
    if (data_offset > tile.size)
        return 0;
    const Bytes colours = slice(pal, 0x28 + 0x20 + icon * 0x20, 32);
    const Bytes chars = slice(tile, 0x18 + data_offset + 0x120 + icon * 0x6c0, 5 * 0x120 + 0xc0);
    if (!colours.data || !chars.data)
        return 0;
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 48; ++x) {
            const unsigned packed = chars.data[(y / 8) * 0x120 + (x / 8) * 32 + (y % 8) * 4 + (x % 8) / 2];
            const unsigned index = (packed >> (4 * (x & 1))) & 15;
            /* The game's HUD assigns colour 15 to the player's slot marker. */
            out[y * 48 + x] = index == 0 || index == 15 ? 0 : rgba(u16(colours.data + index * 2));
        }
    return 1;
}

static Bytes p2_entry(const char *path, unsigned index)
{
    uint32_t off, size;
    uint8_t header[16];
    if (!kh_romfs_find(path, &off, &size) || size < sizeof(header) ||
        rom_read(off, header, sizeof(header)) != sizeof(header) || memcmp(header, "P2", 2))
        return (Bytes){0};
    const unsigned entries = u16(header + 2);
    const unsigned sizes = 16 + ((entries + 1) / 2) * 4;
    uint8_t sector[2], encoded_size[4];
    if (index >= entries || sizes > size || (size - sizes) / 4 <= index ||
        rom_read(off + 16 + index * 2, sector, 2) != 2 ||
        rom_read(off + sizes + index * 4, encoded_size, 4) != 4)
        return (Bytes){0};
    const unsigned base = u32(header + 12), rel = u16(sector) * 512;
    const unsigned compressed = u32(encoded_size) & 0x80000000u;
    const unsigned len = u32(encoded_size) & 0x7fffffffu;
    if (base > size || rel > size - base || len > size - base - rel || len < 4 || len > 0x20000)
        return (Bytes){0};
    uint8_t *raw = malloc(len);
    if (!raw)
        return (Bytes){0};
    if (rom_read(off + base + rel, raw, len) != (int)len) {
        free(raw);
        return (Bytes){0};
    }
    if (!compressed)
        return (Bytes){raw, len};
    const unsigned decoded_size = u32(raw) >> 8;
    uint8_t *decoded = decoded_size && decoded_size <= 0x20000 ? malloc(decoded_size) : NULL;
    const int ok = decoded && unpack((Bytes){raw, len}, decoded, decoded_size);
    free(raw);
    if (!ok) {
        free(decoded);
        return (Bytes){0};
    }
    return (Bytes){decoded, decoded_size};
}

int kh_camp_portrait(int character, uint32_t out[48 * 48])
{
    static Bytes bank;
    if (character < 0 || character >= 19)
        return 0;
    /* The portrait bank used by Ov002_LoadPanelSlots. */
    if (!bank.data)
        bank = p2_entry("/UI/btl/main.p2", 1);
    return portrait(bank, character, out);
}

/* Both menu symbols are a single 16 x 16 OBJ in an 8bpp cell. */
static int token_cell(Bytes pack, unsigned index, uint32_t *out)
{
    const Bytes pal = resource(pack, 0, 0), tile = resource(pack, 1, 0), cell = resource(pack, 3, 0);
    if (pal.size < 0x228 || tile.size < 0x30 || cell.size < 0x24 ||
        memcmp(pal.data, "RLCN", 4) || memcmp(tile.data, "RGCN", 4) ||
        memcmp(cell.data, "RECN", 4) ||
        u32(pal.data + 0x18) != 4 || u32(tile.data + 0x1c) != 4 || u32(cell.data + 0x20) != 2)
        return 0;
    const unsigned count = u16(cell.data + 0x18);
    const unsigned offset = u32(cell.data + 0x1c);
    const unsigned stride = u16(cell.data + 0x1a) == 1 ? 16 : 8;
    if (index >= count || offset > cell.size)
        return 0;
    const Bytes records = slice(cell, 0x18 + offset, count * stride);
    if (!records.data || u16(records.data + index * stride) != 1)
        return 0;
    const Bytes objects = slice(cell, 0x18 + offset + records.size,
                               cell.size - (0x18 + offset + records.size));
    const Bytes obj = slice(objects, u32(records.data + index * stride + 4), 6);
    if (!obj.data || (u16(obj.data) & 0xe300) != 0x2000 ||
        (u16(obj.data + 2) & 0xf000) != 0x4000)
        return 0;
    const unsigned data_off = u32(tile.data + 0x2c);
    if (data_off > tile.size)
        return 0;
    const unsigned first_tile = (u16(obj.data + 4) & 0x3ff) * 2;
    const Bytes pixels = slice(tile, 0x18 + data_off + first_tile * 64, 4 * 64);
    if (!pixels.data)
        return 0;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const unsigned pen = pixels.data[(y / 8 * 2 + x / 8) * 64 + (y % 8) * 8 + x % 8];
            out[y * 16 + x] = pen ? rgba(u16(pal.data + 0x28 + pen * 2)) : 0;
        }
    }
    return 1;
}

int kh_camp_token(int crown, uint32_t out[16 * 16])
{
    /* The trial sigil from mission results and the crown from the save menu. */
    const Bytes pack = crown ? p2_entry("/UI/cm/cmo_en.p2", 3)
                             : p2_entry("/UI/srslt/res.p2", 2);
    const int ok = token_cell(pack, crown ? 39 : 45, out);
    free((void *)pack.data);
    return ok;
}
