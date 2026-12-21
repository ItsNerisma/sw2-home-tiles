#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Layout of a console ticket file as stored in the ticket system save: a
 * 32-bit signature type selects the signature area (0x240, 0x140 or 0x80
 * bytes), followed by a 0x180-byte body. The body carries the title key
 * encrypted with the titlekek of the ticket's key generation. */
#define TICKET_RIGHTS_ID_BYTES 16u
#define TICKET_TITLE_KEY_BYTES 16u

typedef struct {
    uint8_t rights_id[TICKET_RIGHTS_ID_BYTES];
    uint8_t title_key[TICKET_TITLE_KEY_BYTES];
    uint8_t key_generation;
    bool common;
} TicketInfo;

/* Parses a ticket file; false when the signature type is unknown or the
 * buffer is shorter than signature plus body. */
bool ticketParse(const uint8_t* data, size_t size, TicketInfo* out);

/* True when the ticket's rights id starts with `program_id` written as a
 * big-endian title id, the layout NCA rights ids and title keys use. */
bool ticketMatchesProgram(const TicketInfo* ticket, uint64_t program_id);
