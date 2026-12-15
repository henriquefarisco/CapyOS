#include "internal/capyfs_v3_internal.h"
#ifndef UNIT_TEST
#include "arch/x86_64/timebase.h"
#endif

#define V3_DOM_SUPER   1u
#define V3_DOM_ROOTMAC 2u
#define V3_DOM_AGHDR   3u
#define V3_DOM_BMAP    4u
#define V3_DOM_REFCNT  5u
#define V3_DOM_INODE   6u
#define V3_DOM_BTREE   7u
#define V3_DOM_DIR     8u

void v3_memzero(void *dst, size_t len) {
    if (dst && len) __builtin_memset(dst, 0, len);
}

void v3_memcpy(void *dst, const void *src, size_t len) {
    if (dst && src && len) __builtin_memcpy(dst, src, len);
}

int v3_memcmp_ct(const void *a, const void *b, size_t len) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    uint8_t diff = 0u;
    for (size_t i = 0; i < len; ++i) diff |= (uint8_t)(pa[i] ^ pb[i]);
    return diff != 0u ? 1 : 0;
}

size_t v3_strlen(const char *s) {
    size_t n = 0;
    while (s && s[n]) ++n;
    return n;
}

void v3_strcpy_bounded(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (src) {
        for (; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    }
    dst[i] = '\0';
}

uint64_t v3_now_ns(void) {
#ifndef UNIT_TEST
    return x64_timebase_now_ns();
#else
    static uint64_t g_test_ns = 1700000000000000000ULL;
    g_test_ns += 1000ULL;
    return g_test_ns;
#endif
}

static const uint32_t v3_crc32c_tbl[256] = {
    0x00000000u, 0xf26b8303u, 0xe13b70f7u, 0x1350f3f4u, 0xc79a971fu, 0x35f1141cu, 0x26a1e7e8u, 0xd4ca64ebu,
    0x8ad958cfu, 0x78b2dbccu, 0x6be22838u, 0x9989ab3bu, 0x4d43cfd0u, 0xbf284cd3u, 0xac78bf27u, 0x5e133c24u,
    0x105ec76fu, 0xe235446cu, 0xf165b798u, 0x030e349bu, 0xd7c45070u, 0x25afd373u, 0x36ff2087u, 0xc494a384u,
    0x9a879fa0u, 0x68ec1ca3u, 0x7bbcef57u, 0x89d76c54u, 0x5d1d08bfu, 0xaf768bbcu, 0xbc267848u, 0x4e4dfb4bu,
    0x20bd8edeu, 0xd2d60dddu, 0xc186fe29u, 0x33ed7d2au, 0xe72719c1u, 0x154c9ac2u, 0x061c6936u, 0xf477ea35u,
    0xaa64d611u, 0x580f5512u, 0x4b5fa6e6u, 0xb93425e5u, 0x6dfe410eu, 0x9f95c20du, 0x8cc531f9u, 0x7eaeb2fau,
    0x30e349b1u, 0xc288cab2u, 0xd1d83946u, 0x23b3ba45u, 0xf779deaeu, 0x05125dadu, 0x1642ae59u, 0xe4292d5au,
    0xba3a117eu, 0x4851927du, 0x5b016189u, 0xa96ae28au, 0x7da08661u, 0x8fcb0562u, 0x9c9bf696u, 0x6ef07595u,
    0x417b1dbcu, 0xb3109ebfu, 0xa0406d4bu, 0x522bee48u, 0x86e18aa3u, 0x748a09a0u, 0x67dafa54u, 0x95b17957u,
    0xcba24573u, 0x39c9c670u, 0x2a993584u, 0xd8f2b687u, 0x0c38d26cu, 0xfe53516fu, 0xed03a29bu, 0x1f682198u,
    0x5125dad3u, 0xa34e59d0u, 0xb01eaa24u, 0x42752927u, 0x96bf4dccu, 0x64d4cecfu, 0x77843d3bu, 0x85efbe38u,
    0xdbfc821cu, 0x2997011fu, 0x3ac7f2ebu, 0xc8ac71e8u, 0x1c661503u, 0xee0d9600u, 0xfd5d65f4u, 0x0f36e6f7u,
    0x61c69362u, 0x93ad1061u, 0x80fde395u, 0x72966096u, 0xa65c047du, 0x5437877eu, 0x4767748au, 0xb50cf789u,
    0xeb1fcbadu, 0x197448aeu, 0x0a24bb5au, 0xf84f3859u, 0x2c855cb2u, 0xdeeedfb1u, 0xcdbe2c45u, 0x3fd5af46u,
    0x7198540du, 0x83f3d70eu, 0x90a324fau, 0x62c8a7f9u, 0xb602c312u, 0x44694011u, 0x5739b3e5u, 0xa55230e6u,
    0xfb410cc2u, 0x092a8fc1u, 0x1a7a7c35u, 0xe811ff36u, 0x3cdb9bddu, 0xceb018deu, 0xdde0eb2au, 0x2f8b6829u,
    0x82f63b78u, 0x709db87bu, 0x63cd4b8fu, 0x91a6c88cu, 0x456cac67u, 0xb7072f64u, 0xa457dc90u, 0x563c5f93u,
    0x082f63b7u, 0xfa44e0b4u, 0xe9141340u, 0x1b7f9043u, 0xcfb5f4a8u, 0x3dde77abu, 0x2e8e845fu, 0xdce5075cu,
    0x92a8fc17u, 0x60c37f14u, 0x73938ce0u, 0x81f80fe3u, 0x55326b08u, 0xa759e80bu, 0xb4091bffu, 0x466298fcu,
    0x1871a4d8u, 0xea1a27dbu, 0xf94ad42fu, 0x0b21572cu, 0xdfeb33c7u, 0x2d80b0c4u, 0x3ed04330u, 0xccbbc033u,
    0xa24bb5a6u, 0x502036a5u, 0x4370c551u, 0xb11b4652u, 0x65d122b9u, 0x97baa1bau, 0x84ea524eu, 0x7681d14du,
    0x2892ed69u, 0xdaf96e6au, 0xc9a99d9eu, 0x3bc21e9du, 0xef087a76u, 0x1d63f975u, 0x0e330a81u, 0xfc588982u,
    0xb21572c9u, 0x407ef1cau, 0x532e023eu, 0xa145813du, 0x758fe5d6u, 0x87e466d5u, 0x94b49521u, 0x66df1622u,
    0x38cc2a06u, 0xcaa7a905u, 0xd9f75af1u, 0x2b9cd9f2u, 0xff56bd19u, 0x0d3d3e1au, 0x1e6dcdeeu, 0xec064eedu,
    0xc38d26c4u, 0x31e6a5c7u, 0x22b65633u, 0xd0ddd530u, 0x0417b1dbu, 0xf67c32d8u, 0xe52cc12cu, 0x1747422fu,
    0x49547e0bu, 0xbb3ffd08u, 0xa86f0efcu, 0x5a048dffu, 0x8ecee914u, 0x7ca56a17u, 0x6ff599e3u, 0x9d9e1ae0u,
    0xd3d3e1abu, 0x21b862a8u, 0x32e8915cu, 0xc083125fu, 0x144976b4u, 0xe622f5b7u, 0xf5720643u, 0x07198540u,
    0x590ab964u, 0xab613a67u, 0xb831c993u, 0x4a5a4a90u, 0x9e902e7bu, 0x6cfbad78u, 0x7fab5e8cu, 0x8dc0dd8fu,
    0xe330a81au, 0x115b2b19u, 0x020bd8edu, 0xf0605beeu, 0x24aa3f05u, 0xd6c1bc06u, 0xc5914ff2u, 0x37faccf1u,
    0x69e9f0d5u, 0x9b8273d6u, 0x88d28022u, 0x7ab90321u, 0xae7367cau, 0x5c18e4c9u, 0x4f48173du, 0xbd23943eu,
    0xf36e6f75u, 0x0105ec76u, 0x12551f82u, 0xe03e9c81u, 0x34f4f86au, 0xc69f7b69u, 0xd5cf889du, 0x27a40b9eu,
    0x79b737bau, 0x8bdcb4b9u, 0x988c474du, 0x6ae7c44eu, 0xbe2da0a5u, 0x4c4623a6u, 0x5f16d052u, 0xad7d5351u};

uint32_t v3_crc32c(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc = (crc >> 8) ^ v3_crc32c_tbl[(crc ^ p[i]) & 0xFFu];
    }
    return ~crc;
}

static inline uint64_t rotl64(uint64_t x, int b) {
    return (x << b) | (x >> (64 - b));
}

static inline uint64_t load_le64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= ((uint64_t)p[i]) << (i * 8);
    return v;
}

#define SIPROUND()           \
    do {                     \
        v0 += v1;            \
        v1 = rotl64(v1, 13); \
        v1 ^= v0;            \
        v0 = rotl64(v0, 32); \
        v2 += v3;            \
        v3 = rotl64(v3, 16); \
        v3 ^= v2;            \
        v0 += v3;            \
        v3 = rotl64(v3, 21); \
        v3 ^= v0;            \
        v2 += v1;            \
        v1 = rotl64(v1, 17); \
        v1 ^= v2;            \
        v2 = rotl64(v2, 32); \
    } while (0)

uint64_t v3_siphash24(const uint8_t key[16], const void *data, size_t len) {
    const uint8_t *in = (const uint8_t *)data;
    uint64_t k0 = load_le64(key);
    uint64_t k1 = load_le64(key + 8);
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
    uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
    uint64_t v3 = 0x7465646279746573ULL ^ k1;
    uint64_t b = ((uint64_t)len) << 56;
    size_t full = len & ~(size_t)7u;

    for (size_t i = 0; i < full; i += 8) {
        uint64_t m = load_le64(in + i);
        v3 ^= m;
        SIPROUND();
        SIPROUND();
        v0 ^= m;
    }
    for (size_t rem = len & 7u; rem > 0; --rem) {
        b |= ((uint64_t)in[full + rem - 1]) << ((rem - 1) * 8);
    }
    v3 ^= b;
    SIPROUND();
    SIPROUND();
    v0 ^= b;
    v2 ^= 0xFFULL;
    SIPROUND();
    SIPROUND();
    SIPROUND();
    SIPROUND();
    return v0 ^ v1 ^ v2 ^ v3;
}

void v3_derive_keys(const uint8_t volume_uuid[16], uint8_t k_meta[32],
                    uint8_t k_data[32], uint8_t k_dir[16], int *out_keyed) {
    uint8_t dir_full[32];
    if (capyfs_journal_derive_domain_key("capyfs-v3-meta", volume_uuid, 16u, k_meta) == 0 &&
        capyfs_journal_derive_domain_key("capyfs-v3-data", volume_uuid, 16u, k_data) == 0 &&
        capyfs_journal_derive_domain_key("capyfs-v3-dir", volume_uuid, 16u, dir_full) == 0) {
        v3_memcpy(k_dir, dir_full, 16u);
        v3_memzero(dir_full, sizeof(dir_full));
        if (out_keyed) *out_keyed = 1;
        return;
    }
    static const uint8_t fallback_seed[] = "capyfs-v3-unkeyed-merkle-domain!";
    uint8_t ctx[32];
    v3_memcpy(ctx, volume_uuid, 16u);
    v3_memcpy(ctx + 16u, "META-V3-KEY-DER!", 16u);
    crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), k_meta);
    v3_memcpy(ctx + 16u, "DATA-V3-KEY-DER!", 16u);
    crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), k_data);
    v3_memcpy(ctx + 16u, "DIRH-V3-KEY-DER!", 16u);
    crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), dir_full);
    v3_memcpy(k_dir, dir_full, 16u);
    v3_memzero(dir_full, sizeof(dir_full));
    v3_memzero(ctx, sizeof(ctx));
    if (out_keyed) *out_keyed = 0;
}

static void put_le64_local(uint8_t *dst, uint64_t v) {
    for (int i = 0; i < 8; ++i) dst[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

static void put_le32_local(uint8_t *dst, uint32_t v) {
    for (int i = 0; i < 4; ++i) dst[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

void v3_compute_meta_mac16(const struct capyfs_v3_mount *mnt,
                           uint32_t domain, uint64_t id,
                           const void *buf, size_t len, uint8_t out16[16]) {
    struct sha256_ctx inner;
    struct sha256_ctx outer;
    uint8_t k_ipad[64];
    uint8_t k_opad[64];
    uint8_t prefix[12];
    uint8_t inner_hash[32];
    uint8_t full_mac[32];

    for (size_t i = 0; i < 64; ++i) {
        uint8_t kb = (i < 32u) ? mnt->k_meta[i] : 0u;
        k_ipad[i] = (uint8_t)(kb ^ 0x36u);
        k_opad[i] = (uint8_t)(kb ^ 0x5Cu);
    }
    put_le32_local(prefix, domain);
    put_le64_local(prefix + 4, id);

    sha256_init(&inner);
    sha256_update(&inner, k_ipad, sizeof(k_ipad));
    sha256_update(&inner, prefix, sizeof(prefix));
    sha256_update(&inner, (const uint8_t *)buf, len);
    sha256_final(&inner, inner_hash);

    sha256_init(&outer);
    sha256_update(&outer, k_opad, sizeof(k_opad));
    sha256_update(&outer, inner_hash, sizeof(inner_hash));
    sha256_final(&outer, full_mac);

    v3_memcpy(out16, full_mac, 16u);
    v3_memzero(k_ipad, sizeof(k_ipad));
    v3_memzero(k_opad, sizeof(k_opad));
    v3_memzero(inner_hash, sizeof(inner_hash));
    v3_memzero(full_mac, sizeof(full_mac));
}

void v3_compute_data_mac8(const struct capyfs_v3_mount *mnt,
                          uint64_t phys_block, uint32_t block_count,
                          const void *data, uint8_t out8[8]) {
    struct sha256_ctx inner;
    struct sha256_ctx outer;
    uint8_t k_ipad[64];
    uint8_t k_opad[64];
    uint8_t hdr[12];
    uint8_t inner_hash[32];
    uint8_t full_mac[32];

    for (size_t i = 0; i < 64; ++i) {
        uint8_t kb = (i < 32u) ? mnt->k_data[i] : 0u;
        k_ipad[i] = (uint8_t)(kb ^ 0x36u);
        k_opad[i] = (uint8_t)(kb ^ 0x5Cu);
    }
    put_le64_local(hdr + 0, phys_block);
    put_le32_local(hdr + 8, block_count);

    sha256_init(&inner);
    sha256_update(&inner, k_ipad, sizeof(k_ipad));
    sha256_update(&inner, hdr, sizeof(hdr));
    sha256_update(&inner, (const uint8_t *)data,
                  (size_t)block_count * CAPYFS_V3_BLOCK_SIZE);
    sha256_final(&inner, inner_hash);

    sha256_init(&outer);
    sha256_update(&outer, k_opad, sizeof(k_opad));
    sha256_update(&outer, inner_hash, sizeof(inner_hash));
    sha256_final(&outer, full_mac);

    v3_memcpy(out8, full_mac, 8u);
    v3_memzero(k_ipad, sizeof(k_ipad));
    v3_memzero(k_opad, sizeof(k_opad));
    v3_memzero(inner_hash, sizeof(inner_hash));
    v3_memzero(full_mac, sizeof(full_mac));
}

static void super_seal(const uint8_t k_meta[32], struct capy_super_v3 *sb) {
    struct capy_super_v3 copy = *sb;
    copy.crc32c = 0u;
    v3_memzero(copy.super_mac, sizeof(copy.super_mac));
    sb->crc32c = v3_crc32c(&copy, sizeof(copy));
    copy.crc32c = sb->crc32c;
    crypt_hmac_sha256(k_meta, 32u, (const uint8_t *)&copy, sizeof(copy), sb->super_mac);
    v3_memzero(&copy, sizeof(copy));
}

static int super_verify(const struct capy_super_v3 *sb, uint64_t dev_blocks) {
    if (!sb || sb->magic != CAPYFS_V3_MAGIC || sb->version != CAPYFS_V3_VERSION ||
        sb->block_size != CAPYFS_V3_BLOCK_SIZE) {
        return 0;
    }
    if (sb->block_count < 16ULL || sb->block_count > dev_blocks) return 0;
    if (sb->intent_start != CAPYFS_V3_INTENT_START || sb->intent_blocks < 4u) return 0;
    if (sb->ag_start != (uint64_t)sb->intent_start + (uint64_t)sb->intent_blocks) return 0;
    if (sb->ag_start + CAPYFS_V3_AG_META_BLOCKS + CAPYFS_V3_INODE_CHUNK_BLOCKS >=
        sb->block_count - 1ULL) {
        return 0;
    }
    if (sb->ag_blocks != CAPYFS_V3_AG_BLOCKS || sb->ag_count == 0u) return 0;
    uint64_t data_span = (sb->block_count - 1ULL) - sb->ag_start;
    uint64_t expect_ags = (data_span + sb->ag_blocks - 1ULL) / sb->ag_blocks;
    if ((uint64_t)sb->ag_count != expect_ags) return 0;
    if (sb->root_ino != CAPYFS_V3_ROOT_INO) return 0;

    struct capy_super_v3 copy = *sb;
    copy.crc32c = 0u;
    v3_memzero(copy.super_mac, sizeof(copy.super_mac));
    if (v3_crc32c(&copy, sizeof(copy)) != sb->crc32c) {
        return 0;
    }
    copy.crc32c = sb->crc32c;

    uint8_t k_meta[32], k_data[32], k_dir[16], expect_mac[32];
    int keyed = 0;
    v3_derive_keys(sb->volume_uuid, k_meta, k_data, k_dir, &keyed);
    if ((sb->flags & CAPYFS_V3_SUPER_FLAG_AUTH_MAC) && !keyed) {
        v3_memzero(k_meta, sizeof(k_meta));
        v3_memzero(k_data, sizeof(k_data));
        v3_memzero(k_dir, sizeof(k_dir));
        return 0;
    }
    if (!(sb->flags & CAPYFS_V3_SUPER_FLAG_AUTH_MAC) && keyed) {
        /* Unkeyed volume mounted while root secret happens to be set: verify with unkeyed domain */
        static const uint8_t fallback_seed[] = "capyfs-v3-unkeyed-merkle-domain!";
        uint8_t ctx[32];
        v3_memcpy(ctx, sb->volume_uuid, 16u);
        v3_memcpy(ctx + 16u, "META-V3-KEY-DER!", 16u);
        crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), k_meta);
        v3_memzero(ctx, sizeof(ctx));
    }
    crypt_hmac_sha256(k_meta, 32u, (const uint8_t *)&copy, sizeof(copy), expect_mac);
    int ok = (v3_memcmp_ct(expect_mac, sb->super_mac, 32u) == 0);
    v3_memzero(k_meta, sizeof(k_meta));
    v3_memzero(k_data, sizeof(k_data));
    v3_memzero(k_dir, sizeof(k_dir));
    v3_memzero(expect_mac, sizeof(expect_mac));
    return ok;
}

int capyfs_v3_super_bytes_valid(const uint8_t *block0_or_1, uint64_t visible_blocks) {
    if (!block0_or_1) return 0;
    const struct capy_super_v3 *sb = (const struct capy_super_v3 *)block0_or_1;
    return super_verify(sb, visible_blocks);
}

int capyfs_v3_probe_super(struct block_device *dev, struct capy_super_v3 *out_sb) {
    uint8_t raw[CAPYFS_V3_BLOCK_SIZE];
    struct capy_super_v3 best;
    int found = 0;

    if (!dev || dev->block_size != CAPYFS_V3_BLOCK_SIZE || dev->block_count < 16u) {
        return -1;
    }
    uint32_t candidates[3] = {0u, 1u, dev->block_count - 1u};
    v3_memzero(&best, sizeof(best));

    for (int i = 0; i < 3; ++i) {
        if (block_device_read(dev, candidates[i], raw) != 0) continue;
        const struct capy_super_v3 *cand = (const struct capy_super_v3 *)raw;
        if (!super_verify(cand, (uint64_t)dev->block_count)) continue;
        if (!found || cand->txg > best.txg) {
            best = *cand;
            found = 1;
        }
    }
    v3_memzero(raw, sizeof(raw));
    if (!found) return -1;
    if (out_sb) *out_sb = best;
    return 0;
}

int v3_refresh_root_tree_mac(struct capyfs_v3_mount *mnt) {
    struct sha256_ctx sha;
    uint8_t ag_digest[32];
    struct capy_ag_header_v3 *hdr = NULL;
    if (!mnt || mnt->super.ag_count == 0u) return -1;

    if (mnt->ag_macs) {
        sha256_init(&sha);
        sha256_update(&sha, mnt->ag_macs, (size_t)mnt->super.ag_count * 16u);
        sha256_final(&sha, ag_digest);
        v3_compute_meta_mac16(mnt, V3_DOM_ROOTMAC, mnt->super.txg,
                              ag_digest, sizeof(ag_digest),
                              mnt->super.root_tree_mac);
        v3_memzero(ag_digest, sizeof(ag_digest));
        return 0;
    }

    hdr = (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;
    uint8_t *mac_cache = (uint8_t *)kalloc((size_t)mnt->super.ag_count * 16u);

    sha256_init(&sha);
    for (uint32_t ag = 0; ag < mnt->super.ag_count; ++ag) {
        if (v3_ag_read_header(mnt, ag, hdr) != 0) {
            if (mac_cache) kfree(mac_cache);
            kfree(hdr);
            return -1;
        }
        if (mac_cache) {
            v3_memcpy(mac_cache + (size_t)ag * 16u, hdr->ag_mac, 16u);
        }
        sha256_update(&sha, hdr->ag_mac, sizeof(hdr->ag_mac));
    }
    sha256_final(&sha, ag_digest);
    v3_compute_meta_mac16(mnt, V3_DOM_ROOTMAC, mnt->super.txg,
                          ag_digest, sizeof(ag_digest), mnt->super.root_tree_mac);
    v3_memzero(ag_digest, sizeof(ag_digest));
    kfree(hdr);
    mnt->ag_macs = mac_cache;
    return 0;
}

void v3_rollback_uncommitted(struct capyfs_v3_mount *mnt) {
    if (!mnt || !mnt->dev) return;
    buffer_cache_discard_wal_pinned(mnt->dev);
    mnt->deferred_free_count = 0u;
    mnt->recent_uncommitted_count = 0u;
    mnt->dirty_meta_ops = 0u;
    if (mnt->ag_macs) {
        kfree(mnt->ag_macs);
        mnt->ag_macs = NULL;
    }
    struct capy_super_v3 disk_sb;
    if (capyfs_v3_probe_super(mnt->dev, &disk_sb) == 0) {
        mnt->super = disk_sb;
        (void)v3_refresh_root_tree_mac(mnt);
    }
}

int v3_commit_super(struct capyfs_v3_mount *mnt, int do_flush) {
    uint8_t blk[CAPYFS_V3_BLOCK_SIZE];
    if (!mnt || !mnt->dev) return -1;

    if (mnt->deferred_free_count == 0u &&
        mnt->dirty_meta_ops == 0u &&
        buffer_cache_wal_pinned_count(mnt->dev) == 0u &&
        buffer_cache_dirty_count(mnt->dev) == 0u) {
        if (do_flush && block_device_supports_flush(mnt->dev) &&
            block_device_flush(mnt->dev) != 0) {
            return -1;
        }
        return 0;
    }

    /* Phase A: flush unpinned CoW metadata (e.g. B+Tree nodes).
     * When the intent WAL is active, journal_commit() issues a hardware
     * flush after writing the WAL header/data and before writing the
     * commit block, so Phase A needs no separate flush here. */
    if (buffer_cache_sync_unpinned(mnt->dev) != 0) {
        v3_rollback_uncommitted(mnt);
        return -1;
    }
    if (!mnt->intent_ready && do_flush &&
        block_device_supports_flush(mnt->dev) &&
        block_device_flush(mnt->dev) != 0) {
        v3_rollback_uncommitted(mnt);
        return -1;
    }
    block_device_yield();

    /* Phase B: materialize deferred extent frees and txg+1 superblock in RAM
     * using only WAL-pinned buffers (zero home-block disk writes so far). */
    uint32_t pending = mnt->deferred_free_count;
    for (uint32_t i = 0; i < pending; ++i) {
        if (v3_free_extent(mnt, mnt->deferred_frees[i].phys_block,
                           mnt->deferred_frees[i].block_count) != 0) {
            v3_rollback_uncommitted(mnt);
            return -1;
        }
    }
    mnt->deferred_free_count = 0u;
    mnt->recent_uncommitted_count = 0u;
    mnt->dirty_meta_ops = 0u;

    mnt->super.txg++;
    if (v3_refresh_root_tree_mac(mnt) != 0) {
        v3_rollback_uncommitted(mnt);
        return -1;
    }
    super_seal(mnt->k_meta, &mnt->super);

    v3_memzero(blk, sizeof(blk));
    v3_memcpy(blk, &mnt->super, sizeof(mnt->super));

    uint32_t primary_slot = (uint32_t)(mnt->super.txg & 1ULL);
    uint32_t tail_slot = (uint32_t)(mnt->super.block_count - 1ULL);

    /* Phase C: atomically commit all pinned metadata blocks + new superblock(s)
     * into the HMAC-authenticated intent WAL before writing any home address. */
    if (mnt->intent_ready) {
        struct buffer_head *pinned[JOURNAL_ENTRY_MAX_BLOCKS];
        uint32_t pinned_count = buffer_cache_collect_wal_pinned(
            mnt->dev, pinned, JOURNAL_ENTRY_MAX_BLOCKS);
        uint32_t j_used = 0u, j_free = 0u;
        journal_stats(&mnt->intent_jrnl, &j_used, &j_free);
        uint32_t max_refs = JOURNAL_ENTRY_MAX_BLOCKS;
        if (j_free < max_refs + 2u) {
            max_refs = j_free >= 2u ? j_free - 2u : 0u;
        }
        if (pinned_count + 1u > max_refs) {
            v3_rollback_uncommitted(mnt);
            return -1;
        }

        struct journal_transaction txn;
        if (journal_begin(&mnt->intent_jrnl, &txn) != 0) {
            v3_rollback_uncommitted(mnt);
            return -1;
        }
        for (uint32_t i = 0; i < pinned_count; ++i) {
            if (journal_log_block(&txn, pinned[i]->block_no, pinned[i]->data,
                                  0u, CAPYFS_V3_BLOCK_SIZE) != 0) {
                journal_abort(&txn);
                v3_rollback_uncommitted(mnt);
                return -1;
            }
        }
        if (journal_log_block(&txn, primary_slot, blk, 0u,
                              CAPYFS_V3_BLOCK_SIZE) != 0) {
            journal_abort(&txn);
            v3_rollback_uncommitted(mnt);
            return -1;
        }
        if (tail_slot != primary_slot &&
            txn.ref_count < max_refs) {
            if (journal_log_block(&txn, tail_slot, blk, 0u,
                                  CAPYFS_V3_BLOCK_SIZE) != 0) {
                journal_abort(&txn);
                v3_rollback_uncommitted(mnt);
                return -1;
            }
        }
        if (journal_commit(&txn) != 0) {
            journal_abort(&txn);
            v3_rollback_uncommitted(mnt);
            return -1;
        }
    }

    /* Phase D: WAL is now committed; write home metadata and ping-pong
     * superblocks. Leave WAL uncheckpointed if any home write or flush fails
     * so cold remount replays the complete txg+1 epoch. */
    int sync_rc = buffer_cache_sync(mnt->dev);
    buffer_cache_invalidate_range(mnt->dev, primary_slot, 1u);
    int primary_rc = block_device_write(mnt->dev, primary_slot, blk);
    buffer_cache_invalidate_range(mnt->dev, tail_slot, 1u);
    int tail_rc = block_device_write(mnt->dev, tail_slot, blk);

    int flush_rc = 0;
    int did_flush = 0;
    if ((do_flush || mnt->intent_ready) &&
        block_device_supports_flush(mnt->dev)) {
        flush_rc = block_device_flush(mnt->dev);
        did_flush = 1;
    }
    if (sync_rc != 0 || primary_rc != 0 || tail_rc != 0 || flush_rc != 0) {
        return -1;
    }
    block_device_yield();

    /* Phase E: home locations & superblocks are durable on disk; unpin and
     * checkpoint the intent log (reuse Phase D flush barrier when issued). */
    buffer_cache_unpin_wal_device(mnt->dev);
    if (mnt->intent_ready && journal_needs_replay(&mnt->intent_jrnl)) {
        int cp_rc = did_flush
                        ? journal_checkpoint_flushed(&mnt->intent_jrnl)
                        : journal_checkpoint(&mnt->intent_jrnl);
        if (cp_rc != 0) {
            return -1;
        }
    }
    block_device_yield();
    return 0;
}

int capyfs_v3_format(struct block_device *dev, uint64_t block_count,
                     capyfs_progress_cb progress_cb) {
    struct capyfs_v3_mount *mnt = NULL;
    uint8_t *blk = NULL;
    if (!dev || dev->block_size != CAPYFS_V3_BLOCK_SIZE) return -10;
    if (block_count == 0ULL || block_count > (uint64_t)dev->block_count) {
        block_count = (uint64_t)dev->block_count;
    }
    uint32_t intent_blocks = CAPYFS_V3_INTENT_BLOCKS_DEFAULT;
    if (block_count < 36ULL) {
        intent_blocks = CAPYFS_V3_INTENT_BLOCKS_TINY;
    } else if (block_count < 256ULL) {
        intent_blocks = 16u;
    }
    uint64_t ag_start = (uint64_t)CAPYFS_V3_INTENT_START + intent_blocks;
    if (block_count <= ag_start + CAPYFS_V3_AG_META_BLOCKS + CAPYFS_V3_INODE_CHUNK_BLOCKS + 4ULL) {
        return -11;
    }

    mnt = (struct capyfs_v3_mount *)kalloc(sizeof(*mnt));
    blk = (uint8_t *)kalloc(CAPYFS_V3_BLOCK_SIZE);
    uint8_t *fmt_scratch =
        (uint8_t *)kalloc(CAPYFS_V3_INODE_CHUNK_BLOCKS * CAPYFS_V3_BLOCK_SIZE);
    if (!mnt || !blk || !fmt_scratch) {
        if (fmt_scratch) kfree(fmt_scratch);
        if (mnt) kfree(mnt);
        if (blk) kfree(blk);
        return -12;
    }
    v3_memzero(mnt, sizeof(*mnt));
    mnt->dev = dev;

    if (progress_cb) progress_cb("Preparando CapyFS v3", 0);
    buffer_cache_invalidate(dev);

    uint64_t t_seed = v3_now_ns() ^ (block_count * 0x9E3779B97F4A7C15ULL);
    for (int i = 0; i < 8; ++i) {
        mnt->super.volume_uuid[i] = (uint8_t)((t_seed >> (i * 8)) & 0xFFu);
        mnt->super.volume_uuid[8 + i] = (uint8_t)(((t_seed * 0xBF58476D1CE4E5B9ULL) >> (i * 8)) & 0xFFu);
    }
    v3_derive_keys(mnt->super.volume_uuid, mnt->k_meta, mnt->k_data,
                   mnt->k_dir, &mnt->auth_keyed);

    uint64_t data_span = (block_count - 1ULL) - ag_start;
    uint32_t ag_count = (uint32_t)((data_span + CAPYFS_V3_AG_BLOCKS - 1ULL) / CAPYFS_V3_AG_BLOCKS);

    mnt->super.magic = CAPYFS_V3_MAGIC;
    mnt->super.version = CAPYFS_V3_VERSION;
    mnt->super.block_size = CAPYFS_V3_BLOCK_SIZE;
    mnt->super.flags = mnt->auth_keyed ? CAPYFS_V3_SUPER_FLAG_AUTH_MAC : 0u;
    mnt->super.txg = 1ULL;
    mnt->super.block_count = block_count;
    mnt->super.ag_start = ag_start;
    mnt->super.ag_blocks = CAPYFS_V3_AG_BLOCKS;
    mnt->super.ag_count = ag_count;
    mnt->super.intent_start = CAPYFS_V3_INTENT_START;
    mnt->super.intent_blocks = intent_blocks;
    mnt->super.root_ino = CAPYFS_V3_ROOT_INO;
    mnt->super.inode_capacity = CAPYFS_V3_INODES_PER_CHUNK;
    mnt->super.inodes_used = 1ULL;
    mnt->super.blocks_used = ag_start + 1ULL + (uint64_t)ag_count * CAPYFS_V3_AG_META_BLOCKS +
                             CAPYFS_V3_INODE_CHUNK_BLOCKS;

    for (uint32_t ag = 0; ag < ag_count; ++ag) {
        uint64_t base = v3_ag_base_block(&mnt->super, ag);
        uint32_t span = v3_ag_span_blocks(&mnt->super, ag);
        struct capy_ag_header_v3 *agh = (struct capy_ag_header_v3 *)blk;
        uint8_t *bmap = fmt_scratch;
        struct capy_reflink_block_v3 *refb =
            (struct capy_reflink_block_v3 *)(fmt_scratch + CAPYFS_V3_BLOCK_SIZE);

        v3_memzero(bmap, CAPYFS_V3_BLOCK_SIZE);
        uint32_t meta_used = CAPYFS_V3_AG_META_BLOCKS + (ag == 0u ? CAPYFS_V3_INODE_CHUNK_BLOCKS : 0u);
        if (meta_used > span) meta_used = span;
        for (uint32_t b = 0; b < meta_used; ++b) {
            bmap[b / 8u] |= (uint8_t)(1u << (b % 8u));
        }
        for (uint32_t b = span; b < CAPYFS_V3_AG_BLOCKS; ++b) {
            bmap[b / 8u] |= (uint8_t)(1u << (b % 8u));
        }

        v3_memzero(refb, CAPYFS_V3_BLOCK_SIZE);
        refb->magic = CAPYFS_V3_REFLINK_MAGIC;
        refb->birth_txg = 1ULL;
        refb->crc32c = v3_crc32c(refb, CAPYFS_V3_BLOCK_SIZE);
        v3_compute_meta_mac16(mnt, V3_DOM_REFCNT, ag, refb, 32u, refb->block_mac);
        refb->crc32c = 0u;
        refb->crc32c = v3_crc32c(refb, CAPYFS_V3_BLOCK_SIZE);

        v3_memzero(agh, CAPYFS_V3_BLOCK_SIZE);
        agh->magic = CAPYFS_V3_AG_MAGIC;
        agh->ag_id = ag;
        agh->birth_txg = 1ULL;
        agh->span_blocks = span;
        agh->free_blocks = span - meta_used;
        if (ag == 0u) {
            agh->inode_chunk_count = 1u;
            agh->inode_chunk_blocks[0] = CAPYFS_V3_AG_META_BLOCKS;
            agh->inode_alloc_bmap[0] = 1ULL; /* root_ino = 1 (slot 0) */
            agh->free_inodes = CAPYFS_V3_INODES_PER_CHUNK - 1u;
        }
        const uint64_t *bwords = (const uint64_t *)bmap;
        for (uint32_t w = 0; w < 512u; ++w) {
            if (~bwords[w] != 0ULL) {
                agh->summary_l1[w / 64u] |= (1ULL << (w % 64u));
            }
        }
        v3_compute_meta_mac16(mnt, V3_DOM_BMAP, ag, bmap, CAPYFS_V3_BLOCK_SIZE, agh->bmap_mac);
        v3_compute_meta_mac16(mnt, V3_DOM_REFCNT, ag, refb, CAPYFS_V3_BLOCK_SIZE, agh->refcnt_mac);

        if (block_device_write(dev, (uint32_t)(base + 1ULL), bmap) != 0 ||
            block_device_write(dev, (uint32_t)(base + 2ULL), refb) != 0) {
            kfree(fmt_scratch);
            kfree(blk);
            kfree(mnt);
            return -13;
        }
        if (ag == 0u) {
            v3_memzero(fmt_scratch, CAPYFS_V3_INODE_CHUNK_BLOCKS * CAPYFS_V3_BLOCK_SIZE);
            if (block_device_write_run(dev, (uint32_t)(base + CAPYFS_V3_AG_META_BLOCKS),
                                       CAPYFS_V3_INODE_CHUNK_BLOCKS, fmt_scratch) != 0) {
                kfree(fmt_scratch);
                kfree(blk);
                kfree(mnt);
                return -14;
            }
        }
        if (v3_ag_write_header(mnt, ag, agh) != 0) {
            kfree(fmt_scratch);
            kfree(blk);
            kfree(mnt);
            return -15;
        }
        if (progress_cb && ag_count > 0u) {
            progress_cb("Inicializando AGs", 10u + ((ag + 1u) * 65u) / ag_count);
        }
    }
    kfree(fmt_scratch);

    struct capy_inode_v3 root_ino;
    v3_memzero(&root_ino, sizeof(root_ino));
    root_ino.mode = VFS_MODE_DIR;
    root_ino.perm = 0755u;
    root_ino.links = 2u;
    root_ino.uid = 0u;
    root_ino.gid = 0u;
    root_ino.btime_ns = v3_now_ns();
    root_ino.mtime_ns = root_ino.btime_ns;
    root_ino.ctime_ns = root_ino.btime_ns;
    root_ino.fork_type = CAPYFS_V3_FORK_EXTENTS;
    if (v3_write_inode(mnt, CAPYFS_V3_ROOT_INO, &root_ino) != 0 ||
        v3_intent_open_or_format(mnt, 1) != 0 ||
        buffer_cache_sync(dev) != 0) {
        buffer_cache_invalidate(dev);
        if (mnt->intent_jrnl.buffer) kfree(mnt->intent_jrnl.buffer);
        kfree(blk);
        kfree(mnt);
        return -16;
    }

    if (v3_refresh_root_tree_mac(mnt) != 0 ||
        buffer_cache_sync(dev) != 0) {
        buffer_cache_invalidate(dev);
        if (mnt->intent_jrnl.buffer) kfree(mnt->intent_jrnl.buffer);
        kfree(blk);
        kfree(mnt);
        return -17;
    }
    buffer_cache_unpin_wal_device(dev);
    super_seal(mnt->k_meta, &mnt->super);
    v3_memzero(blk, CAPYFS_V3_BLOCK_SIZE);
    v3_memcpy(blk, &mnt->super, sizeof(mnt->super));
    int format_rc = 0;
    if (block_device_write(dev, 0u, blk) != 0 ||
        block_device_write(dev, 1u, blk) != 0 ||
        block_device_write(dev, (uint32_t)(block_count - 1ULL), blk) != 0 ||
        (block_device_supports_flush(dev) && block_device_flush(dev) != 0)) {
        format_rc = -18;
    }
    buffer_cache_invalidate(dev);
    v3_extent_cache_invalidate_mount(mnt);
    if (mnt->intent_jrnl.buffer) kfree(mnt->intent_jrnl.buffer);
    if (mnt->ag_macs) kfree(mnt->ag_macs);
    v3_memzero(mnt, sizeof(*mnt));
    kfree(blk);
    kfree(mnt);
    if (format_rc == 0 && progress_cb) progress_cb("Concluido", 100u);
    return format_rc;
}

int capyfs_v3_check_quick(struct block_device *dev, struct capyfs_check_report *out) {
    struct capyfs_check_report rep;
    struct capy_super_v3 sb3;
    v3_memzero(&rep, sizeof(rep));
    rep.result = CAPYFS_CHECK_BAD_DEVICE;
    if (!dev || !out || dev->block_size != CAPYFS_V3_BLOCK_SIZE || dev->block_count < 16u) {
        if (out) *out = rep;
        return -1;
    }
    (void)buffer_cache_sync(dev);
    if (capyfs_v3_probe_super(dev, &sb3) != 0) {
        rep.result = CAPYFS_CHECK_BAD_SUPER;
        *out = rep;
        return 0;
    }
    rep.super.magic = sb3.magic;
    rep.super.version = sb3.version;
    rep.super.block_size = sb3.block_size;
    rep.super.block_count = (uint32_t)(sb3.block_count > 0xFFFFFFFFULL ? 0xFFFFFFFFu : sb3.block_count);
    rep.super.inode_count = (uint32_t)(sb3.inode_capacity > 0xFFFFFFFFULL ? 0xFFFFFFFFu : sb3.inode_capacity);
    rep.super.data_start = (uint32_t)sb3.ag_start;
    rep.reserved_blocks_expected = (uint32_t)sb3.ag_start;

    struct fsck_result fres;
    if (fsck_v3_check(dev, &fres) != 0 || !fres.clean) {
        rep.result = CAPYFS_CHECK_BAD_BITMAP;
        rep.detail_primary = fres.error_count ? fres.errors[0].block : 0u;
        *out = rep;
        return 0;
    }
    rep.result = CAPYFS_CHECK_OK;
    *out = rep;
    return 0;
}
