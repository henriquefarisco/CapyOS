#include <stdio.h>
#include <string.h>

#include "drivers/net/rndis.h"

static void rndis_test_wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

int run_rndis_tests(void) {
    int fails = 0;
    uint8_t buffer[128];

    memset(buffer, 0, sizeof(buffer));
    {
        size_t len = rndis_build_initialize_request(buffer, sizeof(buffer), 7u, 1u, 0u, 4096u);
        const uint32_t *words = (const uint32_t *)buffer;
        if (len != 24u || words[0] != RNDIS_MSG_INITIALIZE || words[1] != 24u ||
            words[2] != 7u || words[3] != 1u || words[4] != 0u || words[5] != 4096u) {
            printf("[rndis] initialize request builder produced invalid frame\n");
            fails++;
        }
    }

    memset(buffer, 0, sizeof(buffer));
    {
        uint32_t query_payload = 0x11223344u;
        size_t len = rndis_build_query_request(buffer, sizeof(buffer), 9u, 0x01020304u,
                                               &query_payload, sizeof(query_payload));
        const uint32_t *words = (const uint32_t *)buffer;
        if (len != 32u || words[0] != RNDIS_MSG_QUERY || words[1] != 32u ||
            words[2] != 9u || words[3] != 0x01020304u || words[4] != 4u ||
            words[5] != 20u || words[7] != 0x11223344u) {
            printf("[rndis] query request builder produced invalid frame\n");
            fails++;
        }
    }

    memset(buffer, 0, sizeof(buffer));
    {
        size_t len = rndis_build_query_request(buffer, sizeof(buffer), 11u, 0x01010102u,
                                               NULL, 0u);
        const uint32_t *words = (const uint32_t *)buffer;
        if (len != 28u || words[0] != RNDIS_MSG_QUERY || words[1] != 28u ||
            words[2] != 11u || words[3] != 0x01010102u || words[4] != 0u ||
            words[5] != 20u) {
            printf("[rndis] empty query request must still use info_offset=20\n");
            fails++;
        }
    }

    memset(buffer, 0, sizeof(buffer));
    {
        uint32_t filter = 0x0000000Bu;
        size_t len = rndis_build_set_request(buffer, sizeof(buffer), 13u, 0x0101010Eu,
                                             &filter, sizeof(filter));
        const uint32_t *words = (const uint32_t *)buffer;
        if (len != 32u || words[0] != RNDIS_MSG_SET || words[2] != 13u ||
            words[3] != 0x0101010Eu || words[4] != 4u || words[5] != 20u ||
            words[7] != filter) {
            printf("[rndis] set request builder produced invalid frame\n");
            fails++;
        }
    }

    {
        uint8_t init_complete[] = {
            0x02, 0x00, 0x00, 0x80, 0x34, 0x00, 0x00, 0x00,
            0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x20, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00
        };
        struct rndis_initialize_complete out;
        memset(&out, 0, sizeof(out));
        if (rndis_parse_initialize_complete(init_complete, sizeof(init_complete), &out) != 0 ||
            out.request_id != 7u || out.status != RNDIS_STATUS_SUCCESS ||
            out.max_packets_per_transfer != 32u || out.max_transfer_size != 4096u) {
            printf("[rndis] initialize complete parser rejected a valid reply\n");
            fails++;
        }
    }

    {
        uint8_t query_complete[] = {
            0x04, 0x00, 0x00, 0x80, 0x1c, 0x00, 0x00, 0x00,
            0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x04, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
            0x78, 0x56, 0x34, 0x12
        };
        uint32_t value = 0;
        if (rndis_parse_query_complete_u32(query_complete, sizeof(query_complete), 9u, &value) != 0 ||
            value != 0x12345678u) {
            printf("[rndis] query complete parser rejected a valid u32 payload\n");
            fails++;
        }
    }

    {
        uint8_t bad_query_complete[] = {
            0x04, 0x00, 0x00, 0x80, 0x18, 0x00, 0x00, 0x00,
            0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x08, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00
        };
        const uint8_t *payload = NULL;
        size_t payload_len = 0;
        if (rndis_parse_query_complete(bad_query_complete, sizeof(bad_query_complete), 9u,
                                       &payload, &payload_len) == 0) {
            printf("[rndis] malformed query complete should have failed\n");
            fails++;
        }
    }

    {
        uint8_t set_complete[] = {
            0x05, 0x00, 0x00, 0x80, 0x10, 0x00, 0x00, 0x00,
            0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        struct rndis_set_complete out;
        memset(&out, 0, sizeof(out));
        if (rndis_parse_set_complete(set_complete, sizeof(set_complete), 13u, &out) != 0 ||
            out.status != RNDIS_STATUS_SUCCESS) {
            printf("[rndis] set complete parser rejected a valid reply\n");
            fails++;
        }
    }

    /* Fail-closed: *_FAILED flags must keep wire checksum untouched (never forge valid sum). */
    {
        uint8_t pkt[140];
        uint8_t frame[54];
        uint8_t out[64];
        size_t out_len = 0u;
        size_t msg_len = 0u;
        uint32_t bad_flags = RNDIS_RX_CSUM_IP_FAILED | RNDIS_RX_CSUM_IP_SUCCEEDED |
                             RNDIS_RX_CSUM_TCP_FAILED | RNDIS_RX_CSUM_TCP_SUCCEEDED;
        memset(frame, 0, sizeof(frame));
        frame[12] = 0x08u; frame[13] = 0x00u;
        frame[14] = 0x45u; frame[17] = 40u; frame[22] = 64u; frame[23] = 6u;
        frame[24] = 0xDEu; frame[25] = 0xADu;
        frame[46] = 0x50u; frame[50] = 0xBEu; frame[51] = 0xEFu;

        memset(pkt, 0, sizeof(pkt));
        rndis_test_wr_le32(pkt + 0u, RNDIS_MSG_PACKET);
        rndis_test_wr_le32(pkt + 4u, 60u + sizeof(frame));
        rndis_test_wr_le32(pkt + 8u, 52u);
        rndis_test_wr_le32(pkt + 12u, sizeof(frame));
        rndis_test_wr_le32(pkt + 28u, 36u);
        rndis_test_wr_le32(pkt + 32u, 16u);
        rndis_test_wr_le32(pkt + 44u, 16u);
        rndis_test_wr_le32(pkt + 48u, RNDIS_PPI_TCPIP_CHKSUM);
        rndis_test_wr_le32(pkt + 52u, 12u);
        rndis_test_wr_le32(pkt + 56u, bad_flags);
        memcpy(pkt + 60u, frame, sizeof(frame));

        if (rndis_extract_normalized_frame(pkt, 60u + sizeof(frame), out, sizeof(out),
                                           &out_len, &msg_len) != 0 ||
            out_len != sizeof(frame) || out[24] != 0xDEu || out[25] != 0xADu ||
            out[50] != 0xBEu || out[51] != 0xEFu) {
            printf("[rndis] failed checksum flag did not stay fail-closed\n");
            fails++;
        }
    }

    /* Non-zero VLAN ID must be preserved, and UDP PPI checksum must repair cleanly. */
    {
        uint8_t pkt[140];
        uint8_t vlan_frame[46];
        uint8_t udp_frame[46];
        uint8_t out[64];
        size_t out_len = 0u;

        memset(vlan_frame, 0, sizeof(vlan_frame));
        vlan_frame[12] = 0x81u; vlan_frame[13] = 0x00u;
        vlan_frame[14] = 0x00u; vlan_frame[15] = 0x07u; /* VLAN 7 */
        vlan_frame[16] = 0x08u; vlan_frame[17] = 0x00u;
        if (rndis_build_data_packet(pkt, sizeof(pkt), vlan_frame, sizeof(vlan_frame)) == 0u ||
            rndis_extract_normalized_frame(pkt, sizeof(pkt), out, sizeof(out), &out_len, NULL) != 0 ||
            out_len != sizeof(vlan_frame) || out[12] != 0x81u || out[15] != 0x07u) {
            printf("[rndis] non-zero VLAN tag was unexpectedly stripped\n");
            fails++;
        }

        memset(udp_frame, 0, sizeof(udp_frame));
        udp_frame[12] = 0x08u; udp_frame[13] = 0x00u;
        udp_frame[14] = 0x45u; udp_frame[17] = 32u; udp_frame[22] = 64u; udp_frame[23] = 17u;
        udp_frame[26] = 172u; udp_frame[27] = 24u; udp_frame[28] = 80u; udp_frame[29] = 1u;
        udp_frame[30] = 172u; udp_frame[31] = 24u; udp_frame[32] = 80u; udp_frame[33] = 42u;
        udp_frame[34] = 0x00u; udp_frame[35] = 0x35u; /* UDP sport 53 */
        udp_frame[36] = 0xC0u; udp_frame[37] = 0x02u; /* UDP dport 49154 */
        udp_frame[38] = 0x00u; udp_frame[39] = 12u;   /* UDP len 12 */
        udp_frame[40] = 0xBAu; udp_frame[41] = 0xADu; /* unfinalized UDP checksum */

        memset(pkt, 0, sizeof(pkt));
        rndis_test_wr_le32(pkt + 0u, RNDIS_MSG_PACKET);
        rndis_test_wr_le32(pkt + 4u, 60u + sizeof(udp_frame));
        rndis_test_wr_le32(pkt + 8u, 52u);
        rndis_test_wr_le32(pkt + 12u, sizeof(udp_frame));
        rndis_test_wr_le32(pkt + 28u, 36u);
        rndis_test_wr_le32(pkt + 32u, 16u);
        rndis_test_wr_le32(pkt + 44u, 16u);
        rndis_test_wr_le32(pkt + 48u, RNDIS_PPI_TCPIP_CHKSUM);
        rndis_test_wr_le32(pkt + 52u, 12u);
        rndis_test_wr_le32(pkt + 56u, RNDIS_RX_CSUM_IP_SUCCEEDED | RNDIS_RX_CSUM_UDP_SUCCEEDED);
        memcpy(pkt + 60u, udp_frame, sizeof(udp_frame));

        if (rndis_extract_normalized_frame(pkt, 60u + sizeof(udp_frame), out, sizeof(out),
                                           &out_len, NULL) != 0 ||
            out_len != sizeof(udp_frame) ||
            (out[40] == 0xBAu && out[41] == 0xADu)) {
            printf("[rndis] UDP PPI checksum repair failed\n");
            fails++;
        } else {
            uint32_t udp_sum = 0u;
            for (size_t i = 0; i < 8u; i += 2u) {
                udp_sum += ((uint32_t)out[26u + i] << 8) | out[27u + i];
            }
            udp_sum += 17u + 12u;
            for (size_t i = 0; i < 12u; i += 2u) {
                udp_sum += ((uint32_t)out[34u + i] << 8) | out[35u + i];
            }
            while (udp_sum >> 16) udp_sum = (udp_sum & 0xFFFFu) + (udp_sum >> 16);
            if (udp_sum != 0xFFFFu) {
                printf("[rndis] repaired UDP checksum did not verify\n");
                fails++;
            }
        }
    }

    if (fails == 0) {
        printf("[tests] rndis OK\n");
    }
    return fails;
}
